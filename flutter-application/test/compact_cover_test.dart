import 'dart:typed_data';
import 'package:flutter_test/flutter_test.dart';
import 'package:image/image.dart' as img;
import 'package:vesc_display_lite/ble/compact_cover.dart';

void main() {
  test('compact photographic tile with valid aligned JPEG', () {
    final src = img.Image(width: 344, height: 136);
    for (final p in src) {
      p.setRgb(p.x % 256, p.y * 2, (p.x ^ p.y) % 256);
    }
    final original = img.encodeJpg(src, quality: 85);
    final small = compactCover(original);
    final image = img.decodeJpg(small)!;
    expect(small.length, lessThan(original.length));
    expect([image.width, image.height], [144, 56]);
  });
  test('no expansion and safe fallback', () {
    for (final n in [900, 3000]) {
      final b = Uint8List(n);
      expect(compactCover(b), same(b));
    }
  });
}
