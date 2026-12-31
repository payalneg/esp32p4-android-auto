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
  test('busy artwork shrinks further and keeps its aspect ratio', () {
    final src = img.Image(width: 344, height: 136);
    for (final p in src) {
      final v = (p.x * 17 + p.y * 37 + p.x * p.y) & 255;
      p.setRgb(v, 255 - v, (v * 53) & 255);
    }
    final original = img.encodeJpg(src, quality: 90);
    final small = compactCover(original);
    final image = img.decodeJpg(small)!;
    expect(small.length, lessThan(2000));
    expect(image.width % 8, 0);
    expect(image.height % 8, 0);
    expect(image.width / image.height, closeTo(344 / 136, 0.3));
  });
  test('no expansion and safe fallback', () {
    for (final n in [900, 3000]) {
      final b = Uint8List(n);
      expect(compactCover(b), same(b));
    }
  });
}
