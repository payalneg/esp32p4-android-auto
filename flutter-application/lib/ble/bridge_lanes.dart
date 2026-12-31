import 'dart:async';

/// The Linux receiver has separate reassembly slots for notification text
/// and bulk PDUs. Text can take over between two acknowledged GATT writes.
class BridgeLanes {
  Future<void> _bulk = Future.value();
  Future<void> _urgent = Future.value();
  int _pending = 0;

  bool get waiting => _pending > 0;
  Future<void> yieldToText() async {
    while (waiting) { await _urgent; }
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
