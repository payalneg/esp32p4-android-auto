/* Build with aarch64-linux-gcc -O2 check_bt_radio.c -o check_bt_radio.
 * Root on the Pi: ./check_bt_radio [seconds]. Only print radio settings,
 * never ACL payloads, pairing material or advertisement contents. */
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int channel(uint16_t index, uint16_t channel)
{
    struct { sa_family_t family; uint16_t index, channel; } addr =
        { AF_BLUETOOTH, index, channel };
    int fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, 1);
    if (fd < 0 || bind(fd, (struct sockaddr *)&addr, sizeof addr)) {
        perror("HCI socket");
        exit(1);
    }
    return fd;
}

int main(int argc, char **argv)
{
    struct pollfd mon = { channel(0xffff, 2), POLLIN, 0 };
    time_t start = time(NULL), end = start + (argc > 1 ? atoi(argv[1]) : 5);
    int reads = 0;
    setbuf(stdout, NULL);
    for (time_t next = start; time(NULL) < end;) {
        if (time(NULL) >= next) {
            int fd = channel(0, 0);
            const uint8_t read_scan[] = {1, 0x19, 0x0c, 0};
            if (write(fd, read_scan, sizeof read_scan) < 0) perror("Read Scan Enable");
            const uint8_t name[] = {1, 0x14, 0x0c, 0};
            const uint8_t addr[] = {1, 0x09, 0x10, 0};
            if (write(fd, name, sizeof name) < 0 || write(fd, addr, sizeof addr) < 0)
                perror("Read controller identity");
            close(fd);
            next = time(NULL) + 2;
        }
        if (poll(&mon, 1, 200) <= 0) continue;
        uint8_t b[300];
        ssize_t n = recv(mon.fd, b, sizeof b, 0);
        if (n < 10 || b[1] || b[2] || b[3]) continue;
        const uint8_t *p = b + 9;
        long t = (long)(time(NULL) - start);
        if (b[0] == 2) {
            switch (b[6] | b[7] << 8) {
            case 0x0c1a: printf("%lds Write Scan Enable=%02x\n", t, p[0]); break;
            case 0x2005:
                if (n >= 15) printf("%lds LE random=%02X:%02X:%02X:%02X:%02X:%02X\n",
                    t, p[5], p[4], p[3], p[2], p[1], p[0]);
                break;
            case 0x2006: if (n >= 15) printf("%lds LE adv own_addr_type=%02x type=%02x\n", t, p[5], p[4]); break;
            case 0x2008:
            case 0x2009:
                for (int i = 1; i < p[0] && 9 + i + p[i] < n && p[i]; i += p[i] + 1)
                    if (p[i+1] == 8 || p[i+1] == 9)
                        printf("%lds LE name=%.*s\n", t, p[i]-1, p+i+2);
                break;
            case 0x200a: printf("%lds LE advertising=%02x\n", t, p[0]); break;
            }
        } else if (b[0] == 3 && n >= 12 && b[6] == 0x0e) {
            int op = p[0] | p[1] << 8;
            if (op == 0x0c14 && !p[2] && n >= 13)
                printf("%lds Classic name=%.*s\n", t, (int)n-12, p+3);
            if (op == 0x1009 && !p[2] && n >= 18)
                printf("%lds Public=%02X:%02X:%02X:%02X:%02X:%02X\n",
                       t, p[8], p[7], p[6], p[5], p[4], p[3]);
            if (op == 0x0c19 && !p[2] && n >= 13) {
                printf("%lds Read Scan Enable=%02x\n", t, p[3]);
                reads++;
            } else if (p[2] && (op == 0x0c1a || op == 0x2005 || op == 0x2006 || op == 0x200a))
                printf("%lds opcode=%04x error=%02x\n", t, op, p[2]);
        }
    }
    close(mon.fd);
    return !reads;
}
