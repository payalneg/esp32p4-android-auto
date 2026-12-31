/* One-shot, peer-restricted, token-authenticated RAM file receiver. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int wait_read(int fd, int timeout) {
    struct pollfd p = {fd, POLLIN, 0};
    int r;
    do r = poll(&p, 1, timeout); while (r < 0 && errno == EINTR);
    return r > 0 && (p.revents & POLLIN) ? 0 : -1;
}

static int read_exact(int fd, void *b, size_t n) {
    size_t off = 0;
    while (off < n) {
        if (wait_read(fd, 10000)) return -1;
        ssize_t got = recv(fd, (char *)b + off, n - off, 0);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return -1;
        off += (size_t)got;
    }
    return 0;
}

static int write_all(int fd, const void *b, size_t n) {
    size_t off = 0;
    while(off < n) {
        ssize_t w = write(fd, (const char *)b + off, n - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        off += (size_t)w;
    }
    return 0;
}

static int valid_file(const char *p) {
    const char prefix[] = "/tmp/tf811-net-";
    if (strncmp(p, prefix, sizeof(prefix)-1)) return 0;
    p += sizeof(prefix)-1;
    if (!*p) return 0;
    for (; *p; ++p) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '-' || *p == '_' || *p == '.'))
            return 0;
    }
    return 1;
}

int main(int argc, char **argv) {
    /* local IP / port / allowed peer IP / random 32-char token / count / path */
    if (argc != 7 || strlen(argv[4]) != 32 || !valid_file(argv[6])) return 2;
    char *end;
    unsigned long port = strtoul(argv[2], &end, 10);
    if (*end || port < 1024 || port > 65535) return 2;
    unsigned long count = strtoul(argv[5], &end, 10);
    if (*end || !count || count > 20UL*1024*1024) return 2;
    struct sockaddr_in local = {0}, peer = {0};
    struct in_addr expected;
    local.sin_family = AF_INET;
    local.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, argv[1], &local.sin_addr) != 1 ||
        inet_pton(AF_INET, argv[3], &expected) != 1) return 2;
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return 3;
    int one = 1;
    if (setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) ||
        bind(srv, (struct sockaddr *)&local, sizeof(local)) || listen(srv, 1)) {
        perror("listen"); close(srv); return 3;
    }
    if (wait_read(srv, 20000)) { close(srv); return 4; }
    socklen_t slen = sizeof(peer);
    int con = accept(srv, (struct sockaddr *)&peer, &slen);
    close(srv);
    if (con < 0) return 4;
    char token[32];
    if (peer.sin_addr.s_addr != expected.s_addr ||
        read_exact(con, token, sizeof(token)) ||
        memcmp(token, argv[4], sizeof(token))) {
        close(con); return 5;
    }
    int fd = open(argv[6], O_CREAT|O_EXCL|O_WRONLY|O_NOFOLLOW, 0600);
    if (fd < 0) { perror("open"); close(con); return 6; }
    unsigned char buf[16384];
    int ok = 1;
    unsigned long remaining = count;
    while (remaining) {
        size_t n = remaining > sizeof(buf) ? sizeof(buf) : remaining;
        if (read_exact(con, buf, n) || write_all(fd, buf, n)) { ok = 0; break; }
        remaining -= n;
    }
    if (close(fd)) ok = 0;
    if (!ok) {
        unlink(argv[6]); close(con); return 7;
    }
    (void)send(con, "OK\n", 3, MSG_NOSIGNAL);
    close(con);
    printf("Received %lu bytes\n", count);
    return 0;
}
