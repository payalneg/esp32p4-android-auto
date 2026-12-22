#define _DEFAULT_SOURCE
#include "rpi_aa_server.h"
#include "aa_frame.h"
#include "aa_proto.h"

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

#define AA_TCP_PORT 5277

static volatile bool s_running = false;
static pthread_t     s_tid;
static bool          s_started = false;
static char          s_status[128] = "Initializing TCP :5277...";

static void set_status(const char *msg)
{
    snprintf(s_status, sizeof(s_status), "%s", msg);
    fprintf(stderr, "rpi_aa: %s\n", s_status);
}

static void handle_client(int cfd)
{
    int one = 1;
    setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    uint8_t payload[2048];
    aa_channel_id_t ch = AA_CHANNEL_CONTROL;
    uint8_t flags = 0;
    size_t len = 0;

    /* Receive AAP VersionRequest using the shared ESP32-P4 aa_frame_recv() */
    esp_err_t err = aa_frame_recv(cfd, &ch, &flags, payload, sizeof(payload), &len);
    if (err == ESP_OK && len >= 6) {
        uint16_t msg_id = (uint16_t)((payload[0] << 8) | payload[1]);
        uint16_t major  = (uint16_t)((payload[2] << 8) | payload[3]);
        uint16_t minor  = (uint16_t)((payload[4] << 8) | payload[5]);
        char buf[128];
        snprintf(buf, sizeof(buf), "AAP client v%u.%u (msg=0x%04x) — TLS/H.264 pending full Buildroot",
                 major, minor, msg_id);
        set_status(buf);

        if (msg_id == AA_MSG_VERSION_REQUEST) {
            /* Reply with VersionResponse v1.7 (status=0 MATCH) */
            uint8_t resp[6] = { 0x00, 0x01, 0x00, 0x07, 0x00, 0x00 };
            aa_frame_send_plain(cfd, AA_CHANNEL_CONTROL, AA_MSG_VERSION_RESPONSE, resp, sizeof(resp));
        }
    }
    close(cfd);
}

static void *aa_listen_thread(void *arg)
{
    (void)arg;
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) {
        set_status("TCP :5277 socket() failed");
        return NULL;
    }

    int opt = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(AA_TCP_PORT);

    if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(lfd, 2) < 0) {
        set_status("TCP :5277 bind/listen failed");
        close(lfd);
        return NULL;
    }

    set_status("Listening on TCP :5277 (AAP framing ready; TLS/H.264 via full Buildroot)");

    while (s_running) {
        struct timeval tv = { .tv_sec = 0, .tv_usec = 250000 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(lfd, &rfds);
        int r = select(lfd + 1, &rfds, NULL, NULL, &tv);
        if (r <= 0) continue;

        int cfd = accept(lfd, NULL, NULL);
        if (cfd >= 0) {
            handle_client(cfd);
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
    if (s_started) {
        pthread_join(s_tid, NULL);
        s_started = false;
    }
}

const char *rpi_aa_server_status(void)
{
    return s_status;
}
