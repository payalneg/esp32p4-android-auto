import 'dart:async';
import 'dart:typed_data';
import '../bridge/media_bridge.dart';
import '../cache/icon_hash.dart';

/// Decouples urgent media text/state (title, artist, play/pause) from slow
/// artwork uploads so pause/skip never waits behind a cover transfer.
/// Also coalesces 1 Hz position-only ticks on slow links and retries transient
/// text write failures so a final pause is never lost.
class MediaPump {
  MediaPump(
    this.sendText,
    this.sendArt,
    this.fast, {
    this.retryDelay = const Duration(milliseconds: 300),
  });

  final Future<bool> Function(MediaSnapshot, int) sendText;
  final Future<bool> Function(int, Uint8List, bool Function()) sendArt;
  final bool Function() fast;
  final Duration retryDelay;

  MediaSnapshot? _latest;
  MediaSnapshot? _lastSentSnap;
  int _lastSentHash = -1;
  Uint8List? _bytes;
  int _hash = 0, _sent = 0, _epoch = 0;
  bool _online = false;
  bool _textBusy = false, _textPending = false;
  bool _artBusy = false, _artPending = false;
  int _textRetries = 0;
  int _artRetries = 0;
  Timer? _retryTimer;

  static bool _sameVisible(MediaSnapshot? a, MediaSnapshot b) =>
      a != null &&
      a.title == b.title &&
      a.artist == b.artist &&
      a.album == b.album &&
      a.isPlaying == b.isPlaying &&
      a.sourceApp == b.sourceApp;

  void link(bool online) {
    if (online == _online) return;
    _online = online;
    _epoch++;
    _sent = 0;
    _lastSentSnap = null;
    _lastSentHash = -1;
    _textRetries = 0;
    _artRetries = 0;
    _retryTimer?.cancel();
    _retryTimer = null;
    if (online && _latest != null) {
      _drainText();
      if (_hash != 0) _drainArt();
    }
  }

  void update(MediaSnapshot m) {
    if (!m.albumArtUnchanged || _latest?.sourceApp != m.sourceApp) {
      final prevHash = _hash;
      _bytes = m.albumArtPng;
      _hash = (_bytes?.isNotEmpty ?? false) ? fnv1a32(_bytes!) : 0;
      if (_hash != prevHash) _artRetries = 0;
    }
    _latest = m;
    if (!_online) return;

    final desiredHash = _sent == _hash ? _hash : 0;
    final needText =
        !fast() || !_sameVisible(_lastSentSnap, m) || _lastSentHash != desiredHash;
    if (needText) {
      _textRetries = 0;
      _retryTimer?.cancel();
      _retryTimer = null;
      _drainText();
    }
    if (_hash != 0 && _sent != _hash && _artRetries < 3) {
      _drainArt();
    }
  }

  void request(int hash) {
    if (_hash == 0 || (hash != 0 && hash != _hash)) return;
    _artRetries = 0;
    if (_sent == _hash) {
      _sent = 0;
      if (_online) _drainArt();
    }
  }

  Future<void> _drainText() async {
    _textPending = true;
    if (_textBusy) return;
    _textBusy = true;
    try {
      while (_online && _textPending) {
        _textPending = false;
        final epoch = _epoch;
        final m = _latest;
        if (m == null) break;
        final artHash = _sent == _hash ? _hash : 0;
        var ok = false;
        try {
          ok = await sendText(m, artHash);
        } catch (_) {
          ok = false;
        }
        if (!_online) break;
        if (epoch != _epoch) continue;
        if (ok) {
          _lastSentSnap = m;
          _lastSentHash = artHash;
          _textRetries = 0;
          _retryTimer?.cancel();
          _retryTimer = null;
        } else if (!_textPending && _textRetries < 3) {
          _textRetries++;
          _retryTimer?.cancel();
          _retryTimer = Timer(retryDelay, () {
            if (_online && epoch == _epoch) _drainText();
          });
        }
      }
    } finally {
      _textBusy = false;
    }
  }

  Future<void> _drainArt() async {
    _artPending = true;
    if (_artBusy) return;
    _artBusy = true;
    try {
      while (_online && _artPending) {
        _artPending = false;
        final epoch = _epoch, hash = _hash, bytes = _bytes;
        if (hash == 0 || bytes == null || bytes.isEmpty || _sent == hash) {
          continue;
        }
        bool current() => _online && epoch == _epoch && _hash == hash;
        var ok = false;
        try {
          ok = await sendArt(hash, bytes, current);
        } catch (_) {
          ok = false;
        }
        if (!current()) continue;
        if (ok) {
          _sent = hash;
          _artRetries = 0;
          _drainText();
        } else {
          _artRetries++;
        }
      }
    } finally {
      _artBusy = false;
    }
  }
}
