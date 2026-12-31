/// Wires native event streams + filter + icon cache → BleService.
///
/// Singleton: one instance for the app lifetime. Maintains the set of icon
/// hashes already pushed to the head unit so we never re-send identical
/// PNG bytes. Honors P4-side icon requests by re-fetching from PackageManager.
library;

import 'dart:async';
import 'dart:typed_data';

import 'ble/ble_service.dart';
import 'ble/messages.dart';
import 'ble/media_pump.dart';
import 'bridge/media_bridge.dart';
import 'bridge/notification_bridge.dart';
import 'cache/icon_hash.dart';
import 'settings/app_filter.dart';

class Coordinator {
  Coordinator._();
  static final Coordinator instance = Coordinator._();

  final _ble = BleService.instance;
  final _notifBridge = NotificationBridge();
  final _mediaBridge = MediaBridge();

  AppFilter? _filter;
  StreamSubscription? _notifSub;
  StreamSubscription? _mediaSub;
  StreamSubscription? _cmdSub;

  final Map<String, int> _packageToIconHash = {};
  final Set<int> _pushedHashes = {};
  final Set<int> _inFlightIcons = {};
  // Recently-sent per-notification icons (navigation arrows etc.) keyed
  // by content hash, so a head-unit re-request after a power-cycle can be
  // honoured without the originating notification still being around.
  // Bounded — oldest evicted past _notifIconCap.
  final Map<int, Uint8List> _notifIconByHash = {};
  static const int _notifIconCap = 24;
  MediaMsg _track(MediaSnapshot m, int hash) => MediaMsg(
      title: m.title, artist: m.artist, album: m.album,
      durationMs: m.durationMs, positionMs: m.positionMs,
      isPlaying: m.isPlaying, albumArtHash: hash, sourceApp: m.sourceApp,
    );

  late final _music = MediaPump(
    (m, hash) => _ble.sendMedia(_track(m, hash)),
    (hash, bytes, current) => _ble.transferArt(
      IconMsg(hash: hash, png: bytes), current),
    () => _ble.priorityText,
  );

  StreamSubscription? _stateSub;

  Future<void> start() async {
    _filter = await AppFilter.load();
    _notifSub = _notifBridge.events.listen(_onNotification);
    _mediaSub = _mediaBridge.events.listen(_music.update);
    _music.link(_ble.isConnected);
    _cmdSub = _ble.commands.listen(_onCommand);
    // Re-arm the resend caches on every reconnect — the head unit boots
    // with an empty icon LRU after a power-cycle / reflash, so the phone
    // mustn't think anything is still "already pushed".
    _stateSub = _ble.state.listen((s) {
      _music.link(s == BleConnState.connected);
      if (s == BleConnState.connected) {
        _pushedHashes.clear();
        _inFlightIcons.clear();
      }
    });
  }

  Future<void> stop() async {
    _music.link(false);
    await _notifSub?.cancel();
    await _mediaSub?.cancel();
    await _cmdSub?.cancel();
    await _stateSub?.cancel();
    _notifSub = null;
    _mediaSub = null;
    _cmdSub = null;
    _stateSub = null;
  }

  AppFilter? get filter => _filter;

  /// Re-read the per-app notification filter from prefs. The filter UI lives in
  /// the app (UI) isolate and writes the prefs directly; this lets the running
  /// pump (in the background isolate) pick up the change without a restart.
  Future<void> reloadFilter() async {
    _filter = await AppFilter.load();
  }

  // The head unit's LVGL toast font (aabridge_fonts) covers ASCII +
  // Cyrillic but not the exotic Unicode spaces Google Maps slips between
  // a distance and its unit (e.g. "40 м" / U+202F narrow no-break
  // space) nor the U+2026 ellipsis — those render as a tofu box. Fold
  // them to plain ASCII before they go over the wire.
  static final RegExp _exoticSpace =
      RegExp('[\u00A0\u1680\u2000-\u200B\u202F\u205F\u3000\u2060\uFEFF]');
  static String _sanitizeText(String s) =>
      s.replaceAll('…', '...').replaceAll(_exoticSpace, ' ');

  Future<void> _onNotification(IncomingNotification n) async {
    if (!_ble.isConnected) return;
    if (_filter?.allows(n.package) == false) return;
    // Navigation notifications carry their own maneuver-arrow glyph,
    // rendered natively. Prefer it over the launcher icon so the head
    // unit shows the actual turn arrow; fall back to the app icon
    // otherwise.
    final png = n.iconPng;
    final hasIcon = png != null && png.isNotEmpty;
    final fast = _ble.priorityText;
    final cached = hasIcon ? fnv1a32(png) : _packageToIconHash[n.package];
    final iconHash = fast
        ? (cached != null && _pushedHashes.contains(cached) ? cached : 0)
        : hasIcon ? await _ensureNotifIcon(png) : await _ensureIcon(n.package);
    await _ble.sendNotification(NotificationMsg(
      id: n.id,
      package: n.package,
      appName: n.appName,
      title: _sanitizeText(n.title),
      text: _sanitizeText(n.text),
      postedAtMs: n.postedAtMs,
      iconHash: iconHash,
      removed: n.removed,
      category: n.category,
    ));
    // Never hold the toast behind its first icon or behind an album cover.
    if (fast && iconHash == 0 && !n.removed && _ble.isConnected) {
      if (hasIcon) {
        unawaited(_ensureNotifIcon(png));
      } else {
        unawaited(_ensureIcon(n.package));
      }
    }
  }

  Future<void> _pushIconOnce(int hash, Uint8List png) async {
    if (_pushedHashes.contains(hash) || _inFlightIcons.contains(hash)) return;
    _inFlightIcons.add(hash);
    try {
      final ok = await _ble.sendIcon(IconMsg(hash: hash, png: png));
      if (ok) _pushedHashes.add(hash);
    } finally {
      _inFlightIcons.remove(hash);
    }
  }

  Future<int> _ensureIcon(String package) async {
    // Fast path: we have a recent hash AND we already pushed the PNG
    // bytes to the head unit (since the last reconnect cleared the
    // pushed-set). Skip the PackageManager round-trip.
    final cached = _packageToIconHash[package];
    if (cached != null &&
        (_pushedHashes.contains(cached) || _inFlightIcons.contains(cached))) {
      return cached;
    }

    // Either first time, or the head unit was reset and lost the LRU.
    // Re-fetch the PNG and re-send so the toast resolves the hash on
    // the firmware side; otherwise the head unit would render the
    // first-letter fallback ("T" instead of the Telegram glyph).
    final png = await _notifBridge.getAppIconPng(package);
    if (png == null || png.isEmpty) return 0;
    final hash = fnv1a32(png);
    _packageToIconHash[package] = hash;
    await _pushIconOnce(hash, png);
    return hash;
  }

  Future<int> _ensureNotifIcon(Uint8List png) async {
    final hash = fnv1a32(png);
    // Remember the bytes for a possible head-unit re-request, evicting
    // the oldest once we exceed the cap.
    if (!_notifIconByHash.containsKey(hash)) {
      if (_notifIconByHash.length >= _notifIconCap) {
        _notifIconByHash.remove(_notifIconByHash.keys.first);
      }
      _notifIconByHash[hash] = png;
    }
    await _pushIconOnce(hash, png);
    return hash;
  }

  void _onCommand(InboundCommand cmd) {
    switch (cmd.op) {
      case OutboundOp.play:
        _mediaBridge.sendControl(MediaCommand.play);
        break;
      case OutboundOp.pause:
        _mediaBridge.sendControl(MediaCommand.pause);
        break;
      case OutboundOp.next:
        _mediaBridge.sendControl(MediaCommand.next);
        break;
      case OutboundOp.prev:
        _mediaBridge.sendControl(MediaCommand.prev);
        break;
      case OutboundOp.requestIcon:
        _resendIconByHash(cmd.argU32 ?? 0);
        break;
      case OutboundOp.requestAlbumArt:
        _music.request(cmd.argU32 ?? 0);
        break;
    }
  }

  Future<void> _resendIconByHash(int hash) async {
    _pushedHashes.remove(hash);
    // Per-notification icons (nav arrows) are kept by content hash —
    // resend straight from that cache before falling back to the
    // package-keyed launcher icons.
    final notifPng = _notifIconByHash[hash];
    if (notifPng != null) {
      await _pushIconOnce(hash, notifPng);
      return;
    }
    String? matchedPkg;
    _packageToIconHash.forEach((pkg, h) {
      if (h == hash) matchedPkg = pkg;
    });
    if (matchedPkg == null) return;
    final png = await _notifBridge.getAppIconPng(matchedPkg!);
    if (png == null) return;
    await _pushIconOnce(hash, png);
  }
}
