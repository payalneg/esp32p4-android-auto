set -eu
export PATH=$HOME/tf811-work/f800-buildroot/output-tf811/host/bin:$PATH
cd /mnt/d/work/esp32p4-android-auto/tf811/experimental/stock49
p=../../../components/pal/linux/carplay
o=/mnt/d/work/podofo/carplay/sd49/cptest3
d=$(mktemp -d)
sed 's@#include "../carplay/tf811_zlink.c"@#include "bridge.c"@' probe49.c >"$d/main.c"
sed '/^ rc=input_loop/i\ usleep(650000);void(*focus)(int)=(void*)cp_dlsym(lib,"libzlink_video_focus"); if(focus && streaming && phone_type==5){fprintf(stderr,"PROBE requesting focus\\n");focus(1);usleep(50000);focus(0);}
 /^static void on_cp(.*{/a fprintf(stderr,"PROBE cp mode\\n");
 /^static void on_video(.*{/a static unsigned seen; if(!seen++)fprintf(stderr,"PROBE video length %d\\n",n);
' ../carplay/tf811_zlink.c >"$d/bridge.c"
arm-linux-gcc -Os -Wall -Werror -s -I$p "$d/main.c" "$p/cp_receiver.c" -pthread -ldl -o "$o"
comm -23 <(readelf -Ws "$o"|awk '$7=="UND" && $5=="GLOBAL"{print $8}'|sort -u) <(readelf -Ws ~/tf811-work/stock-rootfs/lib/libc.so |awk '{print $8}'|sort -u)
ls -l "$o"; grep 'phone.*5\|WIRELESS' ../carplay/tf811_zlink.c || true
