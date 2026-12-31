/* TF811 only: control the stock daemon through its PTY, never the H5 UART.
 * Caller must run in disposable chroot with its own devpts. No identity,
 * authentication, persistent config or automatic phone connection changes. */
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <sys/sysmacros.h>
#include <termios.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int rf_write(int fd, const char *s)
{
    size_t n = strlen(s);
    while (n) {
        ssize_t r = write(fd, s, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        s += r; n -= r;
    }
    return 0;
}
static int rf_init_fd(int fd)
{
    struct termios t;
#ifdef TF811_STOCK_LIBC
    /* Old musl lacks __fstat_time64. Check kernel dev_t via tty ioctl. */
    unsigned int dev=0;
    if (ioctl(fd,TIOCGDEV,&dev)<0 || major(dev)!=136 || tcgetattr(fd,&t))return -1;
#else
    struct stat st;
    if (fstat(fd, &st) || !S_ISCHR(st.st_mode) ||
        major(st.st_rdev) != 136 || tcgetattr(fd, &t)) return -1;
#endif
    cfmakeraw(&t);
    t.c_cflag |= CLOCAL | CREAD;
    if (cfsetispeed(&t, B115200) || cfsetospeed(&t, B115200) ||
        tcsetattr(fd, TCSANOW, &t)) return -1;
    /* sdvcam 0x2742c, 0x2744c, 0x25b28 and 0x25b44. */
    if (rf_write(fd, "AT#MMAAHU-6D51\r\n")) return -1;
    usleep(100000);
    if (rf_write(fd, "AT#QL\r\n")) return -1;
    usleep(150000);
    if (rf_write(fd, "AT#P1\r\n") || rf_write(fd, "AT#VB\r\n")) return -1;
    return 0;
}
#ifndef RF_PTY_TEST
static int rf_start(void)
{
    int fd=-1;
    for (int i=0; i<40; ++i) {
        fd = open("/dev/rf_serial", O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) break;
        usleep(50000);
    }
    if (fd<0) { perror("rf_serial"); return -1; }
    if (rf_init_fd(fd)) {
        fprintf(stderr, "rf_serial: invalid PTY or command write failure\n");
        close(fd); return -1;
    }
    fprintf(stderr,"rf_serial: sent MM, QL, P1, VB (not pairing proof)\n");
    return fd;
}
#else
#include <pty.h>
#include <assert.h>
#include <poll.h>
int main(void)
{
    int master, slave;
    assert(openpty(&master,&slave,NULL,NULL,NULL)==0);
    assert(rf_init_fd(slave)==0);
    const char expected[]="AT#MMAAHU-6D51\r\nAT#QL\r\nAT#P1\r\nAT#VB\r\n";
    char buf[128]; size_t got=0;
    while(got<sizeof(expected)-1) {
        struct pollfd p={.fd=master,.events=POLLIN};
        assert(poll(&p,1,1000)==1);
        ssize_t n=read(master,buf+got,sizeof(buf)-got);
        assert(n>0); got+=n;
    }
    assert(got==sizeof(expected)-1 && !memcmp(buf,expected,got));
    assert(rf_init_fd(master)!=0);
    close(slave);close(master);
    puts("PTY byte stream and endpoint checks PASS");
}
#endif

