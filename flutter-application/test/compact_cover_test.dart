import 'dart:typed_data';
import 'package:flutter_test/flutter_test.dart';
import 'package:image/image.dart' as img;
import 'package:vesc_display_lite/ble/compact_cover.dart';

void main() {
  test('keeps full 344x136 resolution and gently re-encodes oversized JPEG', () {
    final src = img.Image(width: 344, height: 136);
    for (final p in src) {
      final v = (p.x * 17 + p.y * 37 + p.x * p.y) & 255;
      p.setRgb(v, 255 - v, (v * 53) & 255);
    }
    final original = img.encodeJpg(src, quality: 90);
    expect(original.length, greaterThan(4500));
    final small = compactCover(original);
    final image = img.decodeJpg(small)!;
    expect(small.length, lessThan(original.length));
    expect([image.width, image.height], [344, 136]);
  });
  test('passes through covers already within budget unchanged', () {
    final src = img.Image(width: 344, height: 136);
    for (final p in src) {
      p.setRgb(p.x ~/ 2, p.y, 128);
    }
    final original = img.encodeJpg(src, quality: 85);
    expect(original.length, lessThanOrEqualTo(4500));
    expect(compactCover(original), same(original));
  });
  test('no expansion and safe fallback', () {
    for (final n in [900, 5000]) {
      final b = Uint8List(n);
      expect(compactCover(b), same(b));
    }
  });
}
