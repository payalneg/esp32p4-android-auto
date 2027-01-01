import 'dart:typed_data';
import 'package:flutter_test/flutter_test.dart';
import 'package:vesc_display_lite/ble/link_guard.dart';
import 'package:vesc_display_lite/ble/protocol.dart';

void main() {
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
  test('TF811 fastPayload fits within 7x24B RX fragments and falls back on error', () {
    final g = LinkGuard();
    expect(g.framePayload(517), LinkGuard.fastPayload);
    expect(LinkGuard.fastPayload + 8 + 3 + 4, lessThanOrEqualTo(7 * 24));
    expect(g.framePayload(23), 12);
    g.largeWriteFailed();
    expect(g.framePayload(517), LinkGuard.payload);
    g.reset();
    expect(g.framePayload(517), LinkGuard.fastPayload);
  });
}
