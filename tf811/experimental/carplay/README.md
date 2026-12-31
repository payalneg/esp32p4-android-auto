# TF811 original-board ZLink bench (not an iPhone session yet)

Keep the normal Linux/BlueZ profile for AA. Append tf811-oem-bt.dtsi only
to a separate bench DTS: it removes the UART2 serdev child, keeps RTS/CTS
and holds PE7 high. UART0 is the console. Do not start gocsdk with BlueZ
or during Android Auto. Original rf-ctrl sysfs and p2p0 are absent.
Do not substitute activation identifiers or transfer OEM runtime to Pi.

Build from repo root in Linux, using the TF811 ARM musl compiler as CC:
    d=tf811/experimental/carplay
    inc=components/pal/linux/carplay
    gcc -Wall -Werror -I"$inc" "$d/test_zlink.c" -pthread -ldl -o /tmp/test_zlink
    /tmp/test_zlink
    "$CC" -O2 -Wall -Werror -I"$inc" "$d/tf811_zlink.c" -pthread -ldl -o tf811_zlink

stage_oem.py STOCK_ROOT NEW_PRIVATE_DIR stages ELF dependencies for this
unit only. No configuration or licence files copied. Do not redistribute.
preflight.sh DIR reports incompatible runtime state; review before launch.
The provider (--sdk /run/PRIVATE_DIR/cp.sock) expects an existing, configured
OEM session, libzlink.so on its own LD_LIBRARY_PATH and a private socket
directory. Set VESC_CARPLAY_SOCKET to that path for the dashboard only.
It does NOT configure the proprietary init_session_2 structure, Bluetooth,
audio or Wi-Fi. State 4, then CarPlay mode callback and an Annex B packet
are inferred gates, not an activation or pairing test. Validate ordering,
touch polarity, 800x480 scaling and recovery on the original device.

Local OEM session profile (this TF811 only)
--------------------------------------------
    python3 stage_oem.py STOCK_ROOT NEW_PRIVATE_DIR --session
    sh check_session.sh NEW_PRIVATE_DIR --offline

The default 42-ELF probe is unchanged. The optional profile stages 57 ARM
ELFs on the tested image, two Realtek firmware files and the p2p0 DHCP
configuration. Keep this tree private and off Git. It omits target musl
and libgcc, credentials, device identity, licence files and startup scripts.
It is for dependency analysis, NOT a flashable rootfs or a launch recipe.
Do not place it in tmpfs alongside the dashboard on this 64 MiB unit.

S01app starts zlink.sh in parallel with sdvcam. zlink.sh waits for
/tmp/wnd.txt or about 8 s, starts gocsdk and mdnsd, then runs z-link.
sdvcam imports libzlink_init_session_2 and libzlink_request_p2p_start_cb_init;
it is the session owner, not a helper that can run over the PAL dashboard.
The OEM DHCP profile targets p2p0, and libzlink-main queries wpa_cli on
that interface. check_session.sh DIR without --offline reports target
conflicts and expected OEM paths (including legacy display/allocator
nodes referenced by sdvcam). Some paths may only appear after init.
Their presence is not proof of working drivers, pairing or authentication.
Keep this diagnostic separate from the socket-only PAL provider.


### Isolated session test
2026-12-30 TF811: session_bench.h, TF811_ISOLATED_BENCH only (both isolated_link_test.c and tf811_zlink.c). Stock sdvcam 108-byte parameter block; libzlink.so d19519c3a6d2aa5f448010c1e82e7b48a18f919dbfc2daf22bb759646a5dd028, mode inputs 2/16/64/2048, NULL identity/credentials. Two RAM trials on SD Linux with private loopback, nobody, chroot, no hardware or provisioning. Real z-link received 854x480 30 density 140 mode 17 phone audio=1. Send rc 0; state 0 -> 1 phone 0, not OEM 2/12. I/O errors in isolation do not identify cause. No iPhone pairing or video. 
Do not deploy the bench client as a production provider. Compile both bench binaries with -DTF811_ISOLATED_BENCH and run only via the private test harness. Default provider remains attach-only.

### TF811 stock Bluetooth startup prerequisite
The stock gocsdk client-buffer retry uses access(2) at 0x186d4, then
open/read on the zy_data attribute of the sunxi-zy3959 misc driver.
The original TF811 DTS enables allwinner,sunxi-zy3959; the 4.9.191 kernel
includes this interface. The tested 7.2.7 kernel does not expose it.
The dashboard references spk_onoff and rtw_hvt under this group, not
the zy_data path. Adding only a DTS node cannot supply a missing driver.
Verify the original driver in the service namespace before radio testing.
Offline file validation does not test this prerequisite. No emulation
of authorization data. Presence alone does not establish CarPlay readiness.
