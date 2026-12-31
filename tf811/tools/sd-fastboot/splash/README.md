TF811 SD splash, 31 Dec 2026
Run build.sh in the existing TF811 WSL build workspace. It checks baseline relink and rebuilds fbdev in a private build directory, preserving the framebuffer when /run/tf811-splash.ready exists. Use that binary in the gzip SquashFS runtime. Do not mix with stage-live.py (older XZ runtime). Check p3 digest against both init scripts when repacking.

Generate /etc/tf811-{boot,flip}.fb.gz from the project's original 800x480 Raspberry Pi framebuffer using a host C compiler:
cc -O2 rotate.c -o rotate
for mode in boot flip; do gzip -dc /path/to/splash.fb.gz | ./rotate $mode | gzip -n -9 > tf811-$mode.fb.gz; done
Install S00splash as executable in /etc/init.d on TF811 only. Output is 480x854 XRGB8888, with 27 black rows at either physical end. No splash timer. SPL and kernel unchanged.
