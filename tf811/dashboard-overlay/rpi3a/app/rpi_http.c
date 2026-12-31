#include <sys/select.h>
#include <sys/time.h>
/*
 * rpi_http.c — Lightweight POSIX HTTP server on port 80 for RPi 3A+
 *
 * Routes (compatible with ESP32-P4 ota_http.c + mobile browser):
 *   GET  /            -> Mobile-friendly OTA + Rollback + Files page
 *   GET  /ota         -> Same OTA page
 *   GET  /info        -> JSON {"version","board","platform","has_prev"}
 *   POST /ota         -> Raw binary (ELF or .gz) upload -> rpi_ota_install_buffer()
 *   POST /rollback    -> Swap to /usr/bin/vesc-display.prev -> restart
 *   GET  /files       -> Simple directory browser (?dir=/vescfs)
 *   GET  /files/get   -> Download file (?path=...)
 */
#define _DEFAULT_SOURCE
#include "rpi_http.h"
#include "rpi_ota.h"
#include "nav_tile_store.h"
#include "nav_tiles.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef RPI_APP_VERSION
#define RPI_APP_VERSION "1.4.4-rpi3a"
#endif

#define HTTP_PORT     80
#define MAX_OTA_BODY  (16U * 1024U * 1024U)

static volatile bool s_running = false;
static pthread_t     s_tid;
static bool          s_started = false;
static int           s_listen_fd = -1;

static void send_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        ssize_t w = send(fd, p, len, MSG_NOSIGNAL);
        if (w <= 0) break;
        p += (size_t)w;
        len -= (size_t)w;
    }
}

static void send_resp(int fd, int code, const char *status, const char *ctype,
                      const void *body, size_t len)
{
    char hdr[384];
    int n = snprintf(hdr, sizeof hdr,
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Connection: close\r\n"
        "Cache-Control: no-store\r\n"
        "\r\n",
        code, status, ctype, len);
    send_all(fd, hdr, (size_t)n);
    if (body && len > 0) send_all(fd, body, len);
}

static void url_decode(const char *src, char *dst, size_t dst_sz)
{
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < dst_sz; i++) {
        if (src[i] == '%' && isxdigit((unsigned char)src[i + 1]) &&
            isxdigit((unsigned char)src[i + 2])) {
            char hex[3] = { src[i + 1], src[i + 2], 0 };
            dst[j++] = (char)strtol(hex, NULL, 16);
            i += 2;
        } else if (src[i] == '+') {
            dst[j++] = ' ';
        } else {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
}

static bool parse_hex_sha256(const char *hex, uint8_t out[32])
{
    if (!hex || strlen(hex) < 64) return false;
    for (int i = 0; i < 32; i++) {
        char b[3] = { hex[i * 2], hex[i * 2 + 1], 0 };
        if (!isxdigit((unsigned char)b[0]) || !isxdigit((unsigned char)b[1])) return false;
        out[i] = (uint8_t)strtol(b, NULL, 16);
    }
    return true;
}

static void handle_index(int fd)
{
    static const char html_fmt[] =
        "<!DOCTYPE html><html><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>VESC Display OTA (%s)</title>"
        "<style>"
        "body{background:#08090c;color:#e8edf2;font-family:system-ui,sans-serif;max-width:520px;margin:24px auto;padding:0 16px}"
        "h1{font-size:20px;letter-spacing:1px;color:#fff;margin-bottom:4px}"
        ".card{background:#12161d;border:1px solid #26303d;border-radius:10px;padding:16px;margin:14px 0}"
        ".meta{color:#8fa1b3;font-size:13px;line-height:1.6}"
        "input[type=file]{width:100%%;margin:12px 0;color:#cfd8e3}"
        "button{background:#00b8ff;color:#051018;border:0;border-radius:8px;padding:12px 18px;font-weight:700;font-size:15px;width:100%%;cursor:pointer}"
        "button.sec{background:#232c38;color:#e8edf2;margin-top:8px}"
        "progress{width:100%%;height:14px;margin-top:12px}"
        "#st{margin-top:10px;font-size:14px;min-height:20px}"
        "a{color:#00b8ff}"
        "</style></head><body>"
        "<h1>SUPER VESC DISPLAY — %s</h1>"
        "<div class='card'><div class='meta'>"
        "Version: <b>%s</b><br>Platform: <b>%s (AArch64)</b><br>"
        "Backup (.prev): <b>%s</b>"
        "</div></div>"
        "<div class='card'>"
        "<div><b>Firmware Update (vesc-display / .gz)</b></div>"
        "<input id='f' type='file'>"
        "<button onclick='up()'>Upload &amp; Install</button>"
        "<progress id='p' value='0' max='100'></progress>"
        "<div id='st'></div>"
        "</div>"
        "<div class='card'>"
        "<button class='sec' onclick='rb()'>Rollback to Previous Firmware</button>"
        "<div style='margin-top:12px;text-align:center'><a href='/files?dir=/vescfs'>Browse /vescfs Files</a></div>"
        "</div>"
        "<script>"
        "function up(){var f=document.getElementById('f').files[0];if(!f){alert('Pick vesc-display binary');return;}"
        "var x=new XMLHttpRequest();x.open('POST','/ota',true);"
        "x.upload.onprogress=function(e){if(e.lengthComputable){var p=Math.round(e.loaded*100/e.total);"
        "document.getElementById('p').value=p;document.getElementById('st').textContent='Uploading '+p+'%%...';}};"
        "x.onload=function(){document.getElementById('st').textContent=(x.status==200)?'Updated! Restarting...':('Error: '+x.responseText);};"
        "x.onerror=function(){document.getElementById('st').textContent='Network error';};"
        "document.getElementById('st').textContent='Starting upload...';x.send(f);}"
        "function rb(){if(!confirm('Rollback to previous firmware?'))return;"
        "fetch('/rollback',{method:'POST'}).then(r=>r.text()).then(t=>{document.getElementById('st').textContent=t;});}"
        "</script></body></html>";

    extern const char *rpi_get_board_model(void);
    const char *model = rpi_get_board_model();
    char page[4096];
    int n = snprintf(page, sizeof page, html_fmt,
                     model, model,
                     RPI_APP_VERSION, model,
                     rpi_ota_has_previous() ? "available" : "none");
    send_resp(fd, 200, "OK", "text/html; charset=utf-8", page, (size_t)n);
}

static void handle_info(int fd)
{
    char json[256];
    int n = snprintf(json, sizeof json,
        "{\"version\":\"%s\",\"board\":\"rpi3a\",\"platform\":\"linux-aarch64\",\"has_prev\":%s}\n",
        RPI_APP_VERSION, rpi_ota_has_previous() ? "true" : "false");
    send_resp(fd, 200, "OK", "application/json", json, (size_t)n);
}

static void handle_files_list(int fd, const char *query)
{
    char dir[256] = "/vescfs";
    if (query) {
        const char *p = strstr(query, "dir=");
        if (p) {
            url_decode(p + 4, dir, sizeof dir);
            char *amp = strchr(dir, '&');
            if (amp) *amp = '\0';
        }
    }
    if (dir[0] != '/') snprintf(dir, sizeof dir, "/vescfs");

    DIR *d = opendir(dir);
    if (!d) {
        send_resp(fd, 404, "Not Found", "text/plain", "Cannot open directory\n", 22);
        return;
    }

    size_t cap = 16384;
    char *html = (char *)malloc(cap);
    if (!html) { closedir(d); return; }
    size_t len = (size_t)snprintf(html, cap,
        "<!DOCTYPE html><html><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>Files: %s</title>"
        "<style>body{background:#08090c;color:#e8edf2;font-family:system-ui,sans-serif;max-width:640px;margin:20px auto;padding:0 16px}"
        "a{color:#00b8ff;text-decoration:none}li{padding:6px 0;border-bottom:1px solid #1e2630}</style></head><body>"
        "<h3>%s</h3><p><a href='/'>&larr; OTA Home</a></p><ul>", dir, dir);

    struct dirent *de;
    while ((de = readdir(d)) != NULL && len + 512 < cap) {
        if (strcmp(de->d_name, ".") == 0) continue;
        char full[512];
        if (strcmp(dir, "/") == 0) snprintf(full, sizeof full, "/%s", de->d_name);
        else snprintf(full, sizeof full, "%s/%s", dir, de->d_name);
        struct stat st;
        bool is_dir = (stat(full, &st) == 0 && S_ISDIR(st.st_mode));
        if (is_dir) {
            len += (size_t)snprintf(html + len, cap - len,
                "<li>[DIR] <a href='/files?dir=%s'>%s/</a></li>", full, de->d_name);
        } else {
            len += (size_t)snprintf(html + len, cap - len,
                "<li><a href='/files/get?path=%s'>%s</a> (%lld B)</li>",
                full, de->d_name, (long long)st.st_size);
        }
    }
    closedir(d);
    len += (size_t)snprintf(html + len, cap - len, "</ul></body></html>");
    send_resp(fd, 200, "OK", "text/html; charset=utf-8", html, len);
    free(html);
}

static void handle_files_get(int fd, const char *query)
{
    char path[256] = "";
    if (query) {
        const char *p = strstr(query, "path=");
        if (p) {
            url_decode(p + 5, path, sizeof path);
            char *amp = strchr(path, '&');
            if (amp) *amp = '\0';
        }
    }
    if (path[0] != '/') {
        send_resp(fd, 400, "Bad Request", "text/plain", "Bad path\n", 9);
        return;
    }
    int f = open(path, O_RDONLY);
    if (f < 0) {
        send_resp(fd, 404, "Not Found", "text/plain", "Not found\n", 10);
        return;
    }
    struct stat st;
    if (fstat(f, &st) != 0 || S_ISDIR(st.st_mode)) {
        close(f);
        send_resp(fd, 400, "Bad Request", "text/plain", "Not a file\n", 11);
        return;
    }
    char hdr[384];
    int n = snprintf(hdr, sizeof hdr,
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: application/octet-stream\r\n"
        "Content-Length: %lld\r\n"
        "Connection: close\r\n\r\n",
        (long long)st.st_size);
    send_all(fd, hdr, (size_t)n);
    uint8_t buf[8192];
    ssize_t r;
    while ((r = read(f, buf, sizeof buf)) > 0) {
        send_all(fd, buf, (size_t)r);
    }
    close(f);
}

static bool query_param_u32(const char *query, const char *key, uint32_t *out)
{
    if (!query || !key || !out) return false;
    size_t klen = strlen(key);
    const char *p = query;
    while (*p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            char *end = NULL;
            unsigned long v = strtoul(p + klen + 1, &end, 10);
            if (end && end != p + klen + 1) {
                *out = (uint32_t)v;
                return true;
            }
            return false;
        }
        p = strchr(p, '&');
        if (!p) break;
        p++;
    }
    return false;
}

static void handle_navtiles_stats(int fd)
{
    nav_tile_store_stats_t ss;
    nav_tiles_stats_t ts;
    nav_tile_store_get_stats(&ss);
    nav_tiles_get_stats(&ts);
    char body[320];
    int n = snprintf(body, sizeof body,
        "{\"ready\":%s,\"vector\":%s,\"saved\":%u,\"loaded\":%u,\"missing\":%u,"
        "\"ram_stored\":%u,\"ram_capacity\":%u,\"from_sd\":%u}\n",
        ss.ready ? "true" : "false",
        ss.vector ? "true" : "false",
        (unsigned)ss.saved, (unsigned)ss.loaded, (unsigned)ss.missing,
        (unsigned)ts.stored, (unsigned)ts.capacity, (unsigned)ts.from_sd);
    send_resp(fd, 200, "OK", "application/json", body, (size_t)n);
}

static void handle_navtiles_has(int fd, const char *query)
{
    uint32_t z = 0, x = 0, y = 0;
    if (!query_param_u32(query, "z", &z) || !query_param_u32(query, "x", &x) ||
        !query_param_u32(query, "y", &y) || z > 22) {
        send_resp(fd, 400, "Bad Request", "application/json", "{\"error\":\"bad z/x/y\"}\n", 22);
        return;
    }
    bool has = nav_tiles_have((uint8_t)z, x, y) || nav_tile_store_has((uint8_t)z, x, y);
    const char *body = has ? "{\"has\":true}\n" : "{\"has\":false}\n";
    send_resp(fd, 200, "OK", "application/json", body, strlen(body));
}

static void handle_client(int cfd)
{
    struct timeval tv = { .tv_sec = 15, .tv_usec = 0 };
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    char hdr[4096];
    size_t hlen = 0;
    char *body_start = NULL;

    while (hlen + 1 < sizeof hdr) {
        ssize_t r = recv(cfd, hdr + hlen, sizeof(hdr) - 1 - hlen, 0);
        if (r <= 0) return;
        hlen += (size_t)r;
        hdr[hlen] = '\0';
        body_start = strstr(hdr, "\r\n\r\n");
        if (body_start) {
            body_start += 4;
            break;
        }
    }
    if (!body_start) {
        send_resp(cfd, 400, "Bad Request", "text/plain", "Malformed HTTP\n", 15);
        return;
    }

    char method[16] = "", uri[384] = "";
    if (sscanf(hdr, "%15s %383s", method, uri) != 2) return;

    char *query = strchr(uri, '?');
    if (query) *query++ = '\0';

    if (strcmp(method, "GET") == 0) {
        if (strcmp(uri, "/") == 0 || strcmp(uri, "/ota") == 0) {
            handle_index(cfd);
        } else if (strcmp(uri, "/info") == 0) {
            handle_info(cfd);
        } else if (strcmp(uri, "/files") == 0) {
            handle_files_list(cfd, query);
        } else if (strcmp(uri, "/files/get") == 0) {
            handle_files_get(cfd, query);
        } else if (strcmp(uri, "/navtiles/stats") == 0) {
            handle_navtiles_stats(cfd);
        } else if (strcmp(uri, "/navtiles/has") == 0) {
            handle_navtiles_has(cfd, query);
        } else {
            send_resp(cfd, 404, "Not Found", "text/plain", "Not Found\n", 10);
        }
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(uri, "/rollback") == 0) {
        char emsg[96] = "";
        int rc = rpi_ota_rollback(emsg, sizeof emsg);
        if (rc == 0) {
            send_resp(cfd, 200, "OK", "text/plain", "Rolling back and restarting...\n", 31);
        } else {
            send_resp(cfd, 400, "Bad Request", "text/plain", emsg, strlen(emsg));
        }
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(uri, "/navtiles/put") == 0) {
        uint32_t z = 0, x = 0, y = 0;
        if (!query_param_u32(query, "z", &z) || !query_param_u32(query, "x", &x) ||
            !query_param_u32(query, "y", &y) || z > 22) {
            send_resp(cfd, 400, "Bad Request", "application/json", "{\"error\":\"bad z/x/y\"}\n", 22);
            return;
        }
        size_t content_len = 0;
        char *line = strstr(hdr, "\r\n");
        while (line && line < body_start - 2) {
            line += 2;
            if (strncasecmp(line, "Content-Length:", 15) == 0) {
                content_len = (size_t)strtoull(line + 15, NULL, 10);
            }
            line = strstr(line, "\r\n");
        }
        if (content_len == 0 || content_len > NAV_TILE_STORE_MAX_BYTES) {
            send_resp(cfd, 400, "Bad Request", "application/json", "{\"error\":\"bad length\"}\n", 23);
            return;
        }
        uint8_t *buf = (uint8_t *)malloc(content_len);
        if (!buf) {
            send_resp(cfd, 500, "Internal Server Error", "application/json", "{\"error\":\"oom\"}\n", 16);
            return;
        }
        size_t have = hlen - (size_t)(body_start - hdr);
        if (have > content_len) have = content_len;
        if (have > 0) memcpy(buf, body_start, have);
        while (have < content_len) {
            ssize_t r = recv(cfd, buf + have, content_len - have, 0);
            if (r <= 0) break;
            have += (size_t)r;
        }
        bool ok = (have == content_len) &&
                  nav_tile_store_save((uint8_t)z, x, y, NAV_TILE_FMT_VECTOR, buf, content_len);
        free(buf);
        if (ok) {
            send_resp(cfd, 200, "OK", "application/json", "{\"ok\":true}\n", 12);
        } else {
            send_resp(cfd, 500, "Internal Server Error", "application/json", "{\"ok\":false}\n", 13);
        }
        return;
    }

    if (strcmp(method, "POST") == 0 && strcmp(uri, "/ota") == 0) {
        size_t content_len = 0;
        uint8_t sha_expect[32];
        bool has_sha = false;

        /* Parse headers */
        char *line = strstr(hdr, "\r\n");
        while (line && line < body_start - 2) {
            line += 2;
            if (strncasecmp(line, "Content-Length:", 15) == 0) {
                content_len = (size_t)strtoull(line + 15, NULL, 10);
            } else if (strncasecmp(line, "X-SHA256:", 9) == 0) {
                const char *v = line + 9;
                while (*v == ' ' || *v == '\t') v++;
                has_sha = parse_hex_sha256(v, sha_expect);
            }
            line = strstr(line, "\r\n");
        }

        if (content_len < 64 || content_len > MAX_OTA_BODY) {
            send_resp(cfd, 400, "Bad Request", "text/plain", "Invalid Content-Length\n", 23);
            return;
        }

        uint8_t *buf = (uint8_t *)malloc(content_len);
        if (!buf) {
            send_resp(cfd, 500, "Internal Server Error", "text/plain", "Out of memory\n", 14);
            return;
        }

        size_t have = hlen - (size_t)(body_start - hdr);
        if (have > content_len) have = content_len;
        if (have > 0) memcpy(buf, body_start, have);

        while (have < content_len) {
            ssize_t r = recv(cfd, buf + have, content_len - have, 0);
            if (r <= 0) {
                free(buf);
                send_resp(cfd, 400, "Bad Request", "text/plain", "Truncated upload\n", 17);
                return;
            }
            have += (size_t)r;
        }

        char emsg[96] = "";
        int rc = rpi_ota_install_buffer(buf, content_len, has_sha ? sha_expect : NULL,
                                        emsg, sizeof emsg);
        free(buf);
        if (rc == 0) {
            const char *ok = "{\"ok\":true,\"restarting\":true}\n";
            send_resp(cfd, 200, "OK", "application/json", ok, strlen(ok));
        } else {
            send_resp(cfd, 400, "Bad Request", "text/plain", emsg, strlen(emsg));
        }
        return;
    }

    send_resp(cfd, 405, "Method Not Allowed", "text/plain", "Method Not Allowed\n", 19);
}

static void *http_thread(void *arg)
{
    (void)arg;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return NULL;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    sa.sin_port = htons(HTTP_PORT);

    if (bind(fd, (struct sockaddr *)&sa, sizeof sa) != 0 || listen(fd, 4) != 0) {
        fprintf(stderr, "rpi_http: bind/listen :%d failed: %s\n", HTTP_PORT, strerror(errno));
        close(fd);
        return NULL;
    }
    s_listen_fd = fd;
    fprintf(stderr, "rpi_http: OTA & Files HTTP server listening on :%d\n", HTTP_PORT);

    while (s_running) {
        struct timeval tv = { .tv_sec = 0, .tv_usec = 300000 };
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        int sr = select(fd + 1, &rfds, NULL, NULL, &tv);
        if (sr <= 0) continue;
        int cfd = accept(fd, NULL, NULL);
        if (cfd < 0) continue;
        handle_client(cfd);
        close(cfd);
    }

    close(fd);
    s_listen_fd = -1;
    return NULL;
}

void rpi_http_start(void)
{
    if (s_running) return;
    s_running = true;
    if (pthread_create(&s_tid, NULL, http_thread, NULL) == 0) {
        s_started = true;
    }
}

void rpi_http_stop(void)
{
    if (!s_running) return;
    s_running = false;
    if (s_listen_fd >= 0) shutdown(s_listen_fd, SHUT_RDWR);
    if (s_started) {
        pthread_join(s_tid, NULL);
        s_started = false;
    }
}
