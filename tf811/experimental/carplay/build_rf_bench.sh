#!/bin/sh
# Usage: CC=arm-linux-gcc ./build_rf_bench.sh /path/to/cpbench_rf
# Builds the isolated hardware bench only; no transfer, firmware or radio access.
set -eu
out=${1:?output path required}
case "$out" in /*) ;; *) out="$PWD/$out";; esac
cd "$(dirname "$0")"
p=../../../components/pal/linux/carplay
tmp=$(mktemp -d)
trap 'rm -f "$tmp/cp_rf_test"; rmdir "$tmp"' EXIT
grep -q 'pid_t bt=spawn' isolated_link_test.c
gcc -Wall -Werror -x c -DRF_PTY_TEST rf_control_bench.h -lutil -o "$tmp/cp_rf_test"
"$tmp/cp_rf_test"
sed '/^#include <unistd.h>/a #include "rf_control_bench.h"
 /pid_t bt=spawn/a\ int rf=rf_start();
 /int sock=-1;/a\ if(rf>=0) { char tmp[256]; ssize_t n=read(rf,tmp,sizeof tmp);fprintf(stderr,"rf_serial reply bytes=%d\\n",(int)n); }
 /return !(idle/i\ if(rf>=0) close(rf);
' isolated_link_test.c | "${CC:-arm-linux-gcc}" -Os -Wall -Werror -s -I"$p" -I. -DTF811_ISOLATED_BENCH -DTF811_BT_BENCH -x c - "$p/cp_receiver.c" -o "$out"
sha256sum "$out"

