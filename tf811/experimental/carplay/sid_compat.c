/* TF811 Linux 4.9 sunxi_get_serial compatibility for the local BT service.
 * Same board only. No user supplied IDs, no access to the rest of OTP. */
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include <stdint.h>
#include <sys/stat.h>
int main(void) {
    uint32_t sid[4];
    int fd=open("/sys/bus/nvmem/devices/sunxi-sid0/nvmem",O_RDONLY);
    if(fd<0 || read(fd,sid,sizeof sid)!=sizeof sid)return 1;
    close(fd);
    if(!(sid[3]|sid[2]) || (sid[3]&sid[2])==UINT32_MAX)return 2;
    fd=open("/tmp/cplink/sys/class/sunxi_info/sys_info",O_CREAT|O_EXCL|O_WRONLY|O_NOFOLLOW,0400);
    if(fd<0)return 3;
    int n=dprintf(fd,"sunxi_serial      : %08x%08x%08x%08x\n",sid[3],sid[2],sid[1]>>16,0u);
    if(n!=53 || fchown(fd,0,65534) || fchmod(fd,0440))return 4;
    return close(fd)!=0;
}
