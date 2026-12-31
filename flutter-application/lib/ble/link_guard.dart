// Count actual physical links, not Android's initial disconnected event.
class LinkGuard {
  // A failed acknowledged cover must not trigger the same burst on reconnect.
  bool _compactOnly = false;
  int coverPayload(int mtu) {
    if (_compactOnly || mtu < 23) return payload;
    return (mtu - 3 - 8).clamp(payload, 236);
  }

  void coverWriteFailed() => _compactOnly = true;

  static const payload = 24 - 4 - 3 - 8; // ACL - L2CAP - ATT - Bridge
  final Stopwatch _age = Stopwatch();
  int _drops = 0;
  bool linux = false;
  bool paused = false;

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
    _compactOnly = false;
    linux = false;
    paused = false;
    _drops = 0;
  }
}
