# Shared Linux CarPlay receiver (experimental; disabled by default)

This code is used by both Linux targets (ARM32/ARM64). No licensed SDK, OEM
binary, certificates, activation data or user credentials are committed here.
Set VESC_CARPLAY_SOCKET to a local authorised provider's Unix stream socket
only when that provider has been tested. The receiver checks the peer UID,
bounded protocol framing and explicit READY state before presenting Annex-B
video. It will not claim the shared projection surface while Android Auto
owns it. Queue/decoder state drains and resets at release.

CarPlay provider contract: CP01 little-endian 12-byte header; SESSION (8 bytes)
for state telemetry, VIDEO (Annex-B encoded H.264), STATUS (text), READY (one
byte; 1 only after authenticated phone projection established, 0 when ended).
The provider retains its normal authentication/activation and must not send
READY for a mock/unconfigured session. The current CarPlay receiver does not
forward touch/audio; those must be implemented against verified SDK APIs.
An ARM32 OEM runtime may be tested only on its licensed TF811 device; a
different target needs the appropriately licensed SDK/runtime. The OEM gocsdk
owns ttyS2 directly, so do not start alongside our BlueZ controller.
The receiver remains off by default and the currently deployed AA firmware
is unchanged. An upcoming SD test needs an actual iPhone plus a compatible
provider with video session config, touch/audio, Bluetooth and network
integration. No production NOR deployment until these are verified.
