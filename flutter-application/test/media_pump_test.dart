import 'dart:async';
import 'dart:typed_data';
import 'package:flutter_test/flutter_test.dart';
import 'package:vesc_display_lite/ble/media_pump.dart';
import 'package:vesc_display_lite/bridge/media_bridge.dart';

MediaSnapshot snap(String title, int? byte) => MediaSnapshot(
  title: title,
  artist: '',
  album: '',
  durationMs: 42,
  positionMs: 1,
  isPlaying: title != 'pause',
  sourceApp: 'app',
  albumArtPng: byte == null ? null : Uint8List.fromList([byte]),
  albumArtUnchanged: byte == null,
);

void main() {
  for (final swap in [true, false]) {
    test('busy: keep latest pause and artwork swap=$swap', () async {
      final gate = Completer<void>();
      final events = <String>[];
      final p = MediaPump(
        (m, h) async {
          events.add('${m.title}:${h != 0}');
        },
        (h, b, current, latest) async {
          events.add('art${b.first}');
          await gate.future;
          if (!current()) return false;
          events.add('${latest().title}:true');
          return true;
        },
        () => true,
      );
      p.link(true);
      p.update(snap('a', 1));
      await Future<void>.delayed(Duration.zero);
      expect(events, ['a:false', 'art1']);
      if (swap) p.update(snap('b', 2));
      p.update(snap('pause', null));
      gate.complete();
      await Future<void>.delayed(Duration.zero);
      expect(events, [
        'a:false',
        'art1',
        if (swap) ...['pause:false', 'art2'],
        'pause:true',
      ]);
    });
  }
  test('replay after reconnect; do not cache failed upload', () async {
    int count = 0;
    final seen = <bool>[];
    final p = MediaPump(
      (m, h) async {
        seen.add(h != 0);
      },
      (h, b, current, latest) async {
        if (++count == 1) return false;
        latest();
        seen.add(true);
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
    expect(count, 3);
    expect(seen, [false, false, true, false, true]);
  });
}
