#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#define _DEFAULT_SOURCE
#include "rpi_aa_server.h"
#include "rpi_aa_bt.h"
#include "aa_frame.h"
#include "aa_proto.h"
#include "rpi_fbdev.h"
#include "rpi_video_planes.h"
#include "touch_input.h"
#include "projection_owner.h"
#include "rpi_h264_session.h"
#include "rpi_wifi_sta.h"
#include <stdatomic.h>

#ifdef RPI_HAVE_MBEDTLS
#include "aa_handshake.h"
#include "aa_service.h"
#include "aa_tls.h"
#include "h264_pipe.h"
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#define AA_TCP_PORT 5288

static volatile bool s_running = false;
static volatile bool s_session_active = false;
static _Atomic bool  s_teardown_ap = false;
static pthread_t     s_tid;
static bool          s_started = false;
static char          s_status[160] = "Initializing TCP :5288...";

static void set_status(const char *msg)
{
    snprintf(s_status, sizeof(s_status), "%s", msg);
    fprintf(stderr, "rpi_aa: %s\n", s_status);
}

bool rpi_aa_server_is_connected(void)
{
    return s_session_active;
}

static void handle_client(int cfd)
{
    int one = 1;
    setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

#ifdef RPI_HAVE_MBEDTLS
    if (!projection_try_acquire(PROJECTION_ANDROID_AUTO)) {
        close(cfd);
        return;
    }
    set_status("Phone connected on :5288 — running AAP/TLS handshake...");
    aa_tls_t tls;
    esp_err_t err = aa_handshake_run(cfd, &tls);
    if (err != ESP_OK) {
        projection_release(PROJECTION_ANDROID_AUTO);
        set_status("AAP/TLS handshake failed — listening on :5288");
        close(cfd);
        return;
    }

    set_status("Android Auto session active (TLS + H.264)");
    s_session_active = true;
    atomic_store(&s_teardown_ap, false);
    rpi_aa_manual_done();
    rpi_video_begin_session();
    rpi_fbdev_set_video_active(true);
    touch_input_set_mode(TOUCH_MODE_AA);

    aa_service_run(cfd, &tls);

    bool teardown_ap = atomic_exchange(&s_teardown_ap, false);
    if (aa_service_peer_requested_shutdown()) {
        rpi_aa_manual_done();
        teardown_ap = true;
    }
    s_session_active = false;
    touch_input_set_mode(TOUCH_MODE_LVGL);
    rpi_fbdev_set_video_active(false);
    rpi_h264_reset_session();
    projection_release(PROJECTION_ANDROID_AUTO);
    aa_tls_deinit(&tls);
    close(cfd);
#ifdef TF811_PORT
    if (teardown_ap && !rpi_wifi_sta_is_enabled()) {
        fprintf(stderr, "rpi_aa: tearing down AA Wi-Fi AP after disconnect\n");
        rpi_wifi_sta_apply(true, NULL, NULL);
    }
#endif
    set_status("Session ended — listening on TCP :5288");
#else
    uint8_t payload[2048];
    aa_channel_id_t ch = AA_CHANNEL_CONTROL;
    uint8_t flags = 0;
    size_t len = 0;

    esp_err_t err = aa_frame_recv(cfd, &ch, &flags, payload, sizeof(payload), &len);
    if (err == ESP_OK && len >= 6) {
        uint16_t msg_id = (uint16_t)((payload[0] << 8) | payload[1]);
        uint16_t major  = (uint16_t)((payload[2] << 8) | payload[3]);
        uint16_t minor  = (uint16_t)((payload[4] << 8) | payload[5]);
        char buf[160];
        snprintf(buf, sizeof(buf), "AAP client v%u.%u (msg=0x%04x) — rebuild with full Buildroot for TLS/H.264",
                 major, minor, msg_id);
        set_status(buf);

        if (msg_id == AA_MSG_VERSION_REQUEST) {
            uint8_t resp[6] = { 0x00, 0x01, 0x00, 0x07, 0x00, 0x00 };
            aa_frame_send_plain(cfd, AA_CHANNEL_CONTROL, AA_MSG_VERSION_RESPONSE, resp, sizeof(resp));
        }
    }
    close(cfd);
#endif
}

static void *aa_listen_thread(void *arg)
{
    (void)arg;
#ifdef RPI_HAVE_MBEDTLS
    h264_pipe_init();
#endif

    int lfd = -1;
    while (s_running && lfd < 0) {
        int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (s < 0) {
            set_status("TCP :5288 socket() failed, retrying...");
            usleep(1000000);
            continue;
        }

        int opt = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family      = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port        = htons(AA_TCP_PORT);

        if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(s, 2) < 0) {
            close(s);
            set_status("TCP :5288 bind/listen busy, retrying...");
            usleep(1000000);
            continue;
        }
        lfd = s;
    }
    if (lfd < 0) return NULL;

#if defined(RPI_HAVE_MBEDTLS) && defined(RPI_HAVE_FFMPEG)
    set_status("Ready on TCP :5288 (AAP + mbedTLS + FFmpeg H.264)");
#elif defined(RPI_HAVE_MBEDTLS)
    set_status("Ready on TCP :5288 (AAP + mbedTLS; no H.264 decoder)");
#else
    set_status("Listening on TCP :5288 (AAP framing ready; TLS/H.264 via full Buildroot)");
#endif

    while (s_running) {
        struct timeval tv = { .tv_sec = 0, .tv_usec = 250000 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(lfd, &rfds);
        int r = select(lfd + 1, &rfds, NULL, NULL, &tv);
        if (r <= 0) continue;

        int cfd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
        if (cfd >= 0) {
            if (rpi_aa_manual_window()) handle_client(cfd);
            else close(cfd);
        }
    }

    close(lfd);
    return NULL;
}

void rpi_aa_server_start(void)
{
    if (s_running) return;
    s_running = true;
    if (pthread_create(&s_tid, NULL, aa_listen_thread, NULL) == 0) {
        s_started = true;
    }
}

void rpi_aa_server_stop(void)
{
    if (!s_running) return;
    s_running = false;
#ifdef RPI_HAVE_MBEDTLS
    // Wake aa_service_run before joining the listener during a live OTA.
    if (s_session_active) aa_service_request_disconnect();
#endif
    if (s_started) {
        pthread_join(s_tid, NULL);
        s_started = false;
    }
}

void rpi_aa_server_disconnect(void)
{
    rpi_aa_manual_done();
    atomic_store(&s_teardown_ap, true);
#ifdef RPI_HAVE_MBEDTLS
    aa_service_request_disconnect();
#endif
#ifdef TF811_PORT
    if (!s_session_active && !rpi_wifi_sta_is_enabled()) {
        atomic_store(&s_teardown_ap, false);
        fprintf(stderr, "rpi_aa: tearing down idle AA Wi-Fi AP\n");
        rpi_wifi_sta_apply(true, NULL, NULL);
    }
#endif
}

const char *rpi_aa_server_status(void)
{
    return s_status;
}
