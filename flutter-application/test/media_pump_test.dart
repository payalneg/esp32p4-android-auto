import 'dart:async';
import 'dart:typed_data';
import 'package:flutter_test/flutter_test.dart';
import 'package:vesc_display_lite/ble/media_pump.dart';
import 'package:vesc_display_lite/bridge/media_bridge.dart';

MediaSnapshot snap(String title, int? byte, {int pos = 1, bool? playing}) =>
    MediaSnapshot(
      title: title,
      artist: '',
      album: '',
      durationMs: 42,
      positionMs: pos,
      isPlaying: playing ?? (title != 'pause'),
      sourceApp: 'app',
      albumArtPng: byte == null ? null : Uint8List.fromList([byte]),
      albumArtUnchanged: byte == null,
    );

void main() {
  test('pause during cover upload sends immediately without waiting for art', () async {
    final gate = Completer<void>();
    final events = <String>[];
    final p = MediaPump(
      (m, h) async {
        events.add('${m.title}:${m.isPlaying ? "play" : "pause"}:${h != 0}');
        return true;
      },
      (h, b, current) async {
        events.add('art${b.first}:start');
        await gate.future;
        if (!current()) return false;
        events.add('art${b.first}:done');
        return true;
      },
      () => true,
    );
    p.link(true);
    p.update(snap('trackA', 1, playing: true));
    await Future<void>.delayed(Duration.zero);
    expect(events, ['trackA:play:false', 'art1:start']);

    // Pause with same art hash must be sent immediately, BEFORE gate completes!
    p.update(snap('trackA', null, playing: false));
    await Future<void>.delayed(Duration.zero);
    expect(events, ['trackA:play:false', 'art1:start', 'trackA:pause:false']);

    // Cover completes and publishes hash without losing paused state.
    gate.complete();
    await Future<void>.delayed(Duration.zero);
    expect(events, [
      'trackA:play:false',
      'art1:start',
      'trackA:pause:false',
      'art1:done',
      'trackA:pause:true',
    ]);
  });

  test('fast skip preempts obsolete art and delivers new track immediately', () async {
    final gate1 = Completer<void>();
    final events = <String>[];
    final p = MediaPump(
      (m, h) async {
        events.add('${m.title}:${h != 0}');
        return true;
      },
      (h, b, current) async {
        events.add('art${b.first}');
        if (b.first == 1) await gate1.future;
        return current();
      },
      () => true,
    );
    p.link(true);
    p.update(snap('a', 1));
    await Future<void>.delayed(Duration.zero);
    expect(events, ['a:false', 'art1']);

    p.update(snap('b', 2));
    await Future<void>.delayed(Duration.zero);
    expect(events, ['a:false', 'art1', 'b:false']);

    gate1.complete();
    await Future<void>.delayed(Duration.zero);
    expect(events, ['a:false', 'art1', 'b:false', 'art2', 'b:true']);
  });

  test('coalesces 1 Hz position-only ticks on slow links', () async {
    final events = <String>[];
    final p = MediaPump(
      (m, h) async {
        events.add('${m.title}@${m.positionMs}:${h != 0}');
        return true;
      },
      (h, b, current) async => true,
      () => true,
    );
    p.link(true);
    p.update(snap('song', 1, pos: 1000, playing: true));
    await Future<void>.delayed(Duration.zero);
    p.update(snap('song', null, pos: 2000, playing: true));
    p.update(snap('song', null, pos: 3000, playing: true));
    await Future<void>.delayed(Duration.zero);
    // Initial preview (hash=0) + final after art (hash!=0); position ticks skipped.
    expect(events, ['song@1000:false', 'song@1000:true']);
  });

  test('retries transient sendText failure so final pause is not lost', () async {
    var attempts = 0;
    final sent = <bool>[];
    final p = MediaPump(
      (m, h) async {
        attempts++;
        if (attempts == 1) return false;
        sent.add(m.isPlaying);
        return true;
      },
      (h, b, current) async => true,
      () => true,
      retryDelay: const Duration(milliseconds: 10),
    );
    p.link(true);
    p.update(snap('pause', null, playing: false));
    await Future<void>.delayed(const Duration(milliseconds: 40));
    expect(attempts, 2);
    expect(sent, [false]);
  });

  test('replay after reconnect; do not cache failed upload', () async {
    var artCount = 0;
    final seen = <bool>[];
    final p = MediaPump(
      (m, h) async {
        seen.add(h != 0);
        return true;
      },
      (h, b, current) async {
        if (++artCount == 1) return false;
        return true;
      },
      () => true,
    );
    p.update(snap('a', 3));
    p.link(true);
    await Future<void>.delayed(Duration.zero);
    p.update(snap('a', null));
    await Future<void>.delayed(Duration.zero);
    p.link(false);
    p.link(true);
    await Future<void>.delayed(Duration.zero);
    expect(artCount, 3);
    expect(seen, [false, true, false, true]);
  });

  test('fast reconnect during in-flight sendText replays paused track', () async {
    final firstWrite = Completer<bool>();
    final sent = <String>[];
    var calls = 0;
    final p = MediaPump(
      (m, h) async {
        calls++;
        if (calls == 1) return firstWrite.future;
        sent.add('${m.title}:${m.isPlaying}');
        return true;
      },
      (h, b, current) async => true,
      () => true,
    );
    p.link(true);
    p.update(snap('pausedSong', null, playing: false));
    await Future<void>.delayed(Duration.zero);
    // Reconnect while first sendText is still awaiting.
    p.link(false);
    p.link(true);
    firstWrite.complete(false);
    await Future<void>.delayed(Duration.zero);
    expect(sent, ['pausedSong:false']);
  });
}
