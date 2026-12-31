import 'dart:async';

/// The Linux receiver has separate reassembly slots for notification/media text
/// and bulk PDUs. Text can take over between two GATT writes, while [write]
/// serializes individual GATT write operations so urgent and bulk writes never
/// collide on Android's single-op BluetoothGatt stack.
class BridgeLanes {
  Future<void> _bulk = Future.value();
  Future<void> _urgent = Future.value();
  Future<void> _io = Future.value();
  int _pending = 0;

  bool get waiting => _pending > 0;
  Future<void> yieldToText() async {
    while (waiting) { await _urgent; }
  }

  Future<void> write(Future<void> Function() op) {
    final job = _io.then((_) => op());
    _io = job.catchError((Object _) {});
    return job;
  }

  Future<void> add(bool text, Future<void> Function() work) {
    if (text) _pending++;
    final job = (text ? _urgent : _bulk).then((_) => work()).whenComplete(() {
      if (text) _pending--;
    });
    final next = job.catchError((Object _) {});
    if (text) {
      _urgent = next;
    } else {
      _bulk = next;
    }
    return job;
  }
}
