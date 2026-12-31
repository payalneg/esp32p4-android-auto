import 'dart:typed_data';
import 'package:flutter_test/flutter_test.dart';
import 'package:vesc_display_lite/ble/link_guard.dart';
import 'package:vesc_display_lite/ble/protocol.dart';

void main() {
  test('TF811 acknowledged covers fit the MTU and fall back after failure', () {
    final g = LinkGuard();
    for (final mtu in [23, 64, 185, 247, 512]) {
      final chunks = ChunkedEncoder().encode(PduType.albumArt, Uint8List(7892),
          payloadLimit: g.coverPayload(mtu));
      expect(chunks.every((c) => c.length + 3 <= mtu), isTrue);
      if (mtu >= 247) expect(chunks.length, 34);
    }
    g.coverWriteFailed();
    g.up();
    expect(g.coverPayload(512), LinkGuard.payload);
    g.reset();
    expect(g.coverPayload(512), kMaxChunkPayload);
  });
  test('TF811 single ACL chunks round-trip with the normal decoder', () {
    for (final n in [0, 1, 9, 10, 187, 236, 8193, 90000]) {
      final data = Uint8List.fromList(List.generate(n, (i) => i & 255));
      final chunks = ChunkedEncoder().encode(
        PduType.albumArt,
        data,
        payloadLimit: LinkGuard.payload,
      );
      final decoder = ChunkedDecoder();
      for (final chunk in chunks) {
        expect(chunk.length + 7, lessThanOrEqualTo(24));
        final pdu = decoder.feed(chunk);
        if (chunk == chunks.last) {
          expect(pdu?.body, data);
        } else {
          expect(pdu, isNull);
        }
      }
    }
  });
  test('pause after three short Linux links; restart clears it', () {
    final g = LinkGuard()..linux = true;
    for (var i = 0; i < 3; i++) {
      expect(g.down(), isFalse);
      g.up();
      expect(g.down(age: const Duration(seconds: 31)), i == 2);
    }
    expect(g.paused, isTrue);
    g.reset();
    expect(g.paused, isFalse);
    for (var i = 0; i < 5; i++) {
      g.up();
      expect(g.down(), isFalse);
    }
  });
  test('healthy session clears strike count', () {
    final g = LinkGuard()..linux = true;
    for (final n in [25, 31, 90, 30, 30]) {
      g.up();
      expect(g.down(age: Duration(seconds: n)), isFalse);
    }
  });
}
