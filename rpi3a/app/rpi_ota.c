/*
 * rpi_ota.c — RPi 3A+ OTA engine (HTTP + BLE) with SHA-256, gzip support,
 * AArch64 ELF validation, and A/B anti-brick rollback.
 */
#define _DEFAULT_SOURCE
#include "rpi_ota.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#ifdef RPI_HAVE_MBEDTLS
#include <mbedtls/sha256.h>
#endif

#define BIN_PATH      "/usr/bin/vesc-display"
#define BIN_NEW_PATH  "/usr/bin/vesc-display.new"
#define BIN_PREV_PATH "/usr/bin/vesc-display.prev"
#define PENDING_FLAG  "/vescfs/.ota_pending"

#define OTA_MAX_SIZE  (16U * 1024U * 1024U)

/* BLE OTA wire protocol (mirrors main/ble_ota.c & flutter ble_ota.dart) */
#define OTA_OP_BEGIN     0x01
#define OTA_OP_END       0x02
#define OTA_OP_ABORT     0x03

#define OTA_ST_READY     0x10
#define OTA_ST_PROGRESS  0x11
#define OTA_ST_DONE      0x12
#define OTA_ST_ERROR     0x1F

#define OTA_ERR_NO_PART  1
#define OTA_ERR_SIZE     2
#define OTA_ERR_ALLOC    3
#define OTA_ERR_SHA      4
#define OTA_ERR_BEGIN    5
#define OTA_ERR_WRITE    6
#define OTA_ERR_END      7
#define OTA_ERR_BOOT     8
#define OTA_ERR_PROTO    9

#define OTA_BEGIN_LEN    (1 + 4 + 32)
#define OTA_PROG_STEP    (64U * 1024U)

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile bool   s_restart_req = false;

/* BLE OTA staging state */
static rpi_ota_ble_notify_cb_t s_notify_cb = NULL;
static uint8_t *s_ble_buf = NULL;
static uint32_t s_ble_total = 0;
static uint32_t s_ble_recv = 0;
static uint32_t s_ble_next_prog = 0;
static uint8_t  s_ble_sha[32];
static bool     s_ble_active = false;

static void set_err(char *out, size_t sz, const char *msg)
{
    if (out && sz > 0) snprintf(out, sz, "%s", msg ? msg : "unknown error");
}

void rpi_ota_confirm_boot(void)
{
    if (access(PENDING_FLAG, F_OK) == 0) {
        unlink(PENDING_FLAG);
        fprintf(stderr, "rpi_ota: boot confirmed (cleared %s)\n", PENDING_FLAG);
    }
}

bool rpi_ota_restart_requested(void)
{
    return s_restart_req;
}

bool rpi_ota_has_previous(void)
{
    return access(BIN_PREV_PATH, X_OK) == 0;
}

static bool is_valid_aarch64_elf(const uint8_t *b, size_t n)
{
    if (!b || n < 64) return false;
    /* \x7fELF, EI_CLASS=2 (64-bit), EI_DATA=1 (LE), e_machine=183 (EM_AARCH64) */
    if (b[0] != 0x7F || b[1] != 'E' || b[2] != 'L' || b[3] != 'F') return false;
    if (b[4] != 2 || b[5] != 1) return false;
    uint16_t mach = (uint16_t)(b[18] | ((uint16_t)b[19] << 8));
    return mach == 183;
}

static int copy_file_atomic(const char *src, const char *dst)
{
    int in = open(src, O_RDONLY);
    if (in < 0) return -1;
    char tmp[128];
    snprintf(tmp, sizeof tmp, "%s.tmp", dst);
    int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (out < 0) { close(in); return -1; }
    uint8_t buf[16384];
    ssize_t r;
    int rc = 0;
    while ((r = read(in, buf, sizeof buf)) > 0) {
        ssize_t off = 0;
        while (off < r) {
            ssize_t w = write(out, buf + off, (size_t)(r - off));
            if (w <= 0) { rc = -1; break; }
            off += w;
        }
        if (rc < 0) break;
    }
    if (r < 0) rc = -1;
    fsync(out);
    close(out);
    close(in);
    if (rc == 0) {
        chmod(tmp, 0755);
        if (rename(tmp, dst) != 0) rc = -1;
    }
    if (rc != 0) unlink(tmp);
    return rc;
}

static uint8_t *maybe_gunzip(const uint8_t *in, size_t in_len, size_t *out_len)
{
    if (in_len < 2 || in[0] != 0x1F || in[1] != 0x8B) {
        return NULL;
    }
    z_stream strm;
    memset(&strm, 0, sizeof strm);
    if (inflateInit2(&strm, 16 + MAX_WBITS) != Z_OK) return NULL;

    size_t cap = in_len * 3;
    if (cap < 256 * 1024) cap = 256 * 1024;
    if (cap > OTA_MAX_SIZE) cap = OTA_MAX_SIZE;
    uint8_t *out = (uint8_t *)malloc(cap);
    if (!out) { inflateEnd(&strm); return NULL; }

    strm.next_in = (Bytef *)in;
    strm.avail_in = (uInt)in_len;
    size_t total = 0;

    int ret = Z_OK;
    while (ret != Z_STREAM_END) {
        if (total == cap) {
            if (cap >= OTA_MAX_SIZE) { ret = Z_MEM_ERROR; break; }
            size_t ncap = cap * 2;
            if (ncap > OTA_MAX_SIZE) ncap = OTA_MAX_SIZE;
            uint8_t *nb = (uint8_t *)realloc(out, ncap);
            if (!nb) { ret = Z_MEM_ERROR; break; }
            out = nb;
            cap = ncap;
        }
        strm.next_out = out + total;
        strm.avail_out = (uInt)(cap - total);
        ret = inflate(&strm, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) break;
        total = cap - strm.avail_out;
    }
    inflateEnd(&strm);
    if (ret != Z_STREAM_END) {
        free(out);
        return NULL;
    }
    *out_len = total;
    return out;
}

int rpi_ota_install_buffer(const uint8_t *buf, size_t len,
                           const uint8_t *expected_sha256,
                           char *err_msg, size_t err_sz)
{
    if (!buf || len < 64 || len > OTA_MAX_SIZE) {
        set_err(err_msg, err_sz, "invalid firmware size");
        return OTA_ERR_SIZE;
    }

#ifdef RPI_HAVE_MBEDTLS
    if (expected_sha256) {
        uint8_t got[32];
        mbedtls_sha256(buf, len, got, 0);
        if (memcmp(got, expected_sha256, 32) != 0) {
            set_err(err_msg, err_sz, "SHA-256 mismatch");
            return OTA_ERR_SHA;
        }
    }
#else
    (void)expected_sha256;
#endif

    size_t elf_len = len;
    const uint8_t *elf_buf = buf;
    uint8_t *unzipped = maybe_gunzip(buf, len, &elf_len);
    if (unzipped) {
        elf_buf = unzipped;
        fprintf(stderr, "rpi_ota: decompressed gzip %zu -> %zu bytes\n", len, elf_len);
    }

    if (!is_valid_aarch64_elf(elf_buf, elf_len)) {
        free(unzipped);
        set_err(err_msg, err_sz, "not a valid AArch64 Linux binary (ELF)");
        return OTA_ERR_END;
    }

    int fd = open(BIN_NEW_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0) {
        free(unzipped);
        set_err(err_msg, err_sz, "cannot write " BIN_NEW_PATH);
        return OTA_ERR_WRITE;
    }
    size_t off = 0;
    while (off < elf_len) {
        ssize_t w = write(fd, elf_buf + off, elf_len - off);
        if (w <= 0) {
            close(fd);
            unlink(BIN_NEW_PATH);
            free(unzipped);
            set_err(err_msg, err_sz, "write error (disk full?)");
            return OTA_ERR_WRITE;
        }
        off += (size_t)w;
    }
    fsync(fd);
    close(fd);
    chmod(BIN_NEW_PATH, 0755);
    free(unzipped);

    /* Backup current binary to .prev for A/B rollback */
    if (access(BIN_PATH, F_OK) == 0) {
        if (copy_file_atomic(BIN_PATH, BIN_PREV_PATH) != 0) {
            fprintf(stderr, "rpi_ota: warning: failed to backup %s -> %s\n", BIN_PATH, BIN_PREV_PATH);
        }
    }

    /* Mark pending OTA so S90vesc-display auto-rolls back if new binary crashes on boot */
    FILE *pf = fopen(PENDING_FLAG, "w");
    if (pf) {
        fprintf(pf, "pending\n");
        fflush(pf);
        fsync(fileno(pf));
        fclose(pf);
    }

    if (rename(BIN_NEW_PATH, BIN_PATH) != 0) {
        unlink(BIN_NEW_PATH);
        unlink(PENDING_FLAG);
        set_err(err_msg, err_sz, "atomic rename failed");
        return OTA_ERR_BOOT;
    }
    sync();

    fprintf(stderr, "rpi_ota: installed new %s (%zu bytes), scheduling restart\n", BIN_PATH, elf_len);
    s_restart_req = true;
    return 0;
}

int rpi_ota_rollback(char *err_msg, size_t err_sz)
{
    if (!rpi_ota_has_previous()) {
        set_err(err_msg, err_sz, "no previous firmware backup");
        return OTA_ERR_NO_PART;
    }
    if (copy_file_atomic(BIN_PREV_PATH, BIN_NEW_PATH) != 0) {
        set_err(err_msg, err_sz, "failed to stage previous firmware");
        return OTA_ERR_WRITE;
    }
    if (rename(BIN_NEW_PATH, BIN_PATH) != 0) {
        unlink(BIN_NEW_PATH);
        set_err(err_msg, err_sz, "failed to swap previous firmware");
        return OTA_ERR_BOOT;
    }
    unlink(PENDING_FLAG);
    sync();
    fprintf(stderr, "rpi_ota: rolled back to %s, scheduling restart\n", BIN_PREV_PATH);
    s_restart_req = true;
    return 0;
}

/* ---------------- BLE OTA wire protocol ---------------- */

static void ble_notify(uint8_t st, uint32_t detail)
{
    rpi_ota_ble_notify_cb_t cb = s_notify_cb;
    if (!cb) return;
    uint8_t f[5] = {
        st,
        (uint8_t)(detail & 0xFF),
        (uint8_t)((detail >> 8) & 0xFF),
        (uint8_t)((detail >> 16) & 0xFF),
        (uint8_t)((detail >> 24) & 0xFF),
    };
    cb(f, sizeof f);
}

static void ble_reset_locked(void)
{
    free(s_ble_buf);
    s_ble_buf = NULL;
    s_ble_total = 0;
    s_ble_recv = 0;
    s_ble_next_prog = 0;
    s_ble_active = false;
}

void rpi_ota_set_ble_notify_cb(rpi_ota_ble_notify_cb_t cb)
{
    s_notify_cb = cb;
}

void rpi_ota_ble_on_disconnect(void)
{
    pthread_mutex_lock(&s_lock);
    if (s_ble_active) {
        fprintf(stderr, "rpi_ota: BLE disconnected mid-transfer (%u/%u)\n", s_ble_recv, s_ble_total);
        ble_reset_locked();
    }
    pthread_mutex_unlock(&s_lock);
}

void rpi_ota_ble_ctrl_write(const uint8_t *data, size_t len)
{
    if (!data || len == 0) return;
    uint8_t op = data[0];

    if (op == OTA_OP_BEGIN) {
        if (len < OTA_BEGIN_LEN) {
            ble_notify(OTA_ST_ERROR, OTA_ERR_PROTO);
            return;
        }
        uint32_t total = (uint32_t)data[1] | ((uint32_t)data[2] << 8) |
                         ((uint32_t)data[3] << 16) | ((uint32_t)data[4] << 24);
        if (total < 64 || total > OTA_MAX_SIZE) {
            ble_notify(OTA_ST_ERROR, OTA_ERR_SIZE);
            return;
        }
        pthread_mutex_lock(&s_lock);
        ble_reset_locked();
        s_ble_buf = (uint8_t *)malloc(total);
        if (!s_ble_buf) {
            pthread_mutex_unlock(&s_lock);
            ble_notify(OTA_ST_ERROR, OTA_ERR_ALLOC);
            return;
        }
        s_ble_total = total;
        s_ble_recv = 0;
        s_ble_next_prog = OTA_PROG_STEP;
        memcpy(s_ble_sha, data + 5, 32);
        s_ble_active = true;
        pthread_mutex_unlock(&s_lock);
        fprintf(stderr, "rpi_ota: BLE BEGIN total=%u bytes\n", total);
        ble_notify(OTA_ST_READY, 0);
    } else if (op == OTA_OP_END) {
        pthread_mutex_lock(&s_lock);
        if (!s_ble_active || !s_ble_buf || s_ble_recv != s_ble_total) {
            fprintf(stderr, "rpi_ota: BLE END mismatch (%u/%u)\n", s_ble_recv, s_ble_total);
            ble_reset_locked();
            pthread_mutex_unlock(&s_lock);
            ble_notify(OTA_ST_ERROR, OTA_ERR_PROTO);
            return;
        }
        uint8_t *buf = s_ble_buf;
        uint32_t total = s_ble_total;
        uint8_t sha[32];
        memcpy(sha, s_ble_sha, 32);
        s_ble_buf = NULL;
        s_ble_active = false;
        s_ble_total = s_ble_recv = 0;
        pthread_mutex_unlock(&s_lock);

        char emsg[96] = "";
        int rc = rpi_ota_install_buffer(buf, total, sha, emsg, sizeof emsg);
        free(buf);
        if (rc == 0) {
            ble_notify(OTA_ST_DONE, total);
        } else {
            fprintf(stderr, "rpi_ota: BLE install failed (%d): %s\n", rc, emsg);
            ble_notify(OTA_ST_ERROR, (uint32_t)rc);
        }
    } else if (op == OTA_OP_ABORT) {
        pthread_mutex_lock(&s_lock);
        ble_reset_locked();
        pthread_mutex_unlock(&s_lock);
        fprintf(stderr, "rpi_ota: BLE ABORT\n");
    }
}

void rpi_ota_ble_data_write(const uint8_t *data, size_t len)
{
    if (!data || len == 0) return;
    bool emit_prog = false;
    uint32_t prog_val = 0;

    pthread_mutex_lock(&s_lock);
    if (!s_ble_active || !s_ble_buf) {
        pthread_mutex_unlock(&s_lock);
        return;
    }
    if (s_ble_recv + len > s_ble_total) {
        ble_reset_locked();
        pthread_mutex_unlock(&s_lock);
        ble_notify(OTA_ST_ERROR, OTA_ERR_PROTO);
        return;
    }
    memcpy(s_ble_buf + s_ble_recv, data, len);
    s_ble_recv += (uint32_t)len;
    if (s_ble_recv >= s_ble_next_prog || s_ble_recv == s_ble_total) {
        emit_prog = true;
        prog_val = s_ble_recv;
        s_ble_next_prog = s_ble_recv + OTA_PROG_STEP;
    }
    pthread_mutex_unlock(&s_lock);

    if (emit_prog) {
        ble_notify(OTA_ST_PROGRESS, prog_val);
    }
}
