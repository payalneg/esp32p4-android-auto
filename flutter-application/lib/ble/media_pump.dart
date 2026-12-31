import 'dart:typed_data';
import '../bridge/media_bridge.dart';
import '../cache/icon_hash.dart';

/// One current snapshot, not an unbounded queue of position ticks.
/// Android only supplies artwork on change; retain it even while offline.
class MediaPump {
  MediaPump(this.sendText, this.sendArt, this.fast);
  final Future<void> Function(MediaSnapshot, int) sendText;
  final Future<bool> Function(
    int,
    Uint8List,
    bool Function(),
    MediaSnapshot Function(),
  )
  sendArt;
  final bool Function() fast;
  MediaSnapshot? _latest;
  Uint8List? _bytes;
  int _hash = 0, _sent = 0, _epoch = 0;
  bool _online = false, _busy = false, _pending = false;

  void link(bool online) {
    if (online == _online) return;
    _online = online;
    _epoch++;
    _sent = 0;
    if (online && _latest != null) _drain();
  }

  void update(MediaSnapshot m) {
    if (!m.albumArtUnchanged || _latest?.sourceApp != m.sourceApp) {
      _bytes = m.albumArtPng;
      _hash = (_bytes?.isNotEmpty ?? false) ? fnv1a32(_bytes!) : 0;
    }
    _latest = m;
    _drain();
  }

  void request(int hash) {
    if (_hash == 0 || (hash != 0 && hash != _hash)) return;
    if (_sent == _hash) {
      _sent = 0;
      _drain();
    }
  }

  Future<void> _drain() async {
    _pending = true;
    if (_busy) return;
    _busy = true;
    try {
      while (_online && _pending) {
        _pending = false;
        final epoch = _epoch, hash = _hash, m = _latest!;
        bool current() => _online && epoch == _epoch && _hash == hash;
        try {
          if (hash != 0 && _sent != hash) {
            final preview = fast();
            if (preview) await sendText(m, 0);
            if (!current()) continue;
            final ok = await sendArt(hash, _bytes!, current, () {
              _pending = false;
              return _latest!;
            });
            if (!current()) continue;
            if (ok) {
              _sent = hash;
              continue;
            } else {
              if (!preview) await sendText(_latest!, 0);
              continue;
            }
          }
          // Consume ticks accumulated during transfer, including a final pause.
          _pending = false;
          await sendText(_latest!, hash);
        } catch (_) {
          /* A later snapshot or reconnect retries. */
        }
      }
    } finally {
      _busy = false;
    }
  }
}
