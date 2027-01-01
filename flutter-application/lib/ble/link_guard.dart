// Count actual physical links, not Android's initial disconnected event.
class LinkGuard {
  static const payload = 24 - 4 - 3 - 8; // ACL - L2CAP - ATT - Bridge
  // RTL8733BS delivers RX ACL to Linux in 27-byte HCI fragments with le_pkts=7.
  // 160 B payload + 8 B Bridge + 3 B ATT + 4 B L2CAP = 175 B = 7 * 27 B fragments,
  // fitting cleanly inside le_pkts=7 (220+ B = 9+ fragments overflows -> GATT 133).
  static const fastPayload = 160;
  final Stopwatch _age = Stopwatch();
  int _drops = 0;
  bool linux = false;
  bool paused = false;
  bool _compactOnly = false;

  int framePayload(int mtu) {
    if (_compactOnly || mtu < 23) return payload;
    return (mtu - 3 - 8).clamp(payload, fastPayload);
  }

  void largeWriteFailed() => _compactOnly = true;

  void up() {
    _age
      ..reset()
      ..start();
  }

  bool down({Duration? age}) {
    if (!_age.isRunning || paused) return false;
    _age.stop();
    if (!linux || (age ?? _age.elapsed) >= const Duration(seconds: 45)) {
      _drops = 0;
      return false;
    }
    paused = ++_drops >= 3;
    return paused;
  }

  void reset() {
    _age.stop();
    linux = false;
    paused = false;
    _compactOnly = false;
    _drops = 0;
  }
}
