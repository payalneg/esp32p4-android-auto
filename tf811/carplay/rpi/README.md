# RPi CarPlay backend prototype

Goal: CarPlay for Linux Raspberry Pi only, not ESP32-P4. The Pi application is AArch64/glibc, and its kernel configuration already has CONFIG_COMPAT=y and CONFIG_COMPAT_BINFMT_ELF=y. OEM ZLink is ARM32/Musl. An isolated ARM32 sidecar can use an appropriately licensed SDK/runtime for the Pi and communicate with the existing 64-bit app over a local Unix socket.

Files: cp_wire.h (fixed LE header), cp_receiver.c/.h (bounded framed stream), zlink_sidecar.c (SDK adapter and mock), cp_video_adapter.c/.h (existing H.264 pipeline integration point), test_cp_receiver.c and test_sidecar.c. No proprietary libraries/certificates included. On Pi, firmware from another product cannot be assumed authorized or compatible; obtain the official Linux ARM32 SDK, headers, demo license and MFi hardware requirements from the vendor. SDK init uses only the callbacks validated in the previous TF811 test. Full session configuration, audio/mic, and touch are intentionally not guessed. Video packets must be verified to be Annex-B before decoding. The mock packet is not a playable H.264 frame.

Tests: native Linux gcc: framing, fragmented header, oversize rejection, sidecar --mock with session/video frames; compiled ARM32 sidecar with Bootlin toolchain; no real phone pairing on Pi, no SDK delivery or activation, no RPi firmware write. AArch64 receiver builds separately; the original checkout remains untouched.

Next: official SDK availability and activation hardware check, then session initialization + decoder, an explicit CarPlay mode in the RPi UI and returning touch events, then phone test. Existing Android Auto pipeline remains unchanged.
