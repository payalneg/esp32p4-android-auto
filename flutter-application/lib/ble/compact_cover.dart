import 'dart:typed_data';
import 'package:image/image.dart' as img;

// Linux uses the source hash as an opaque cache key. Keep it unchanged.
Uint8List compactCover(Uint8List jpeg) {
  // The TF811 radio only reliably accepts single-ACL writes (9 data bytes).
  // Keep detail on simple covers and reduce busy photographs in steps.
  const budget = 1600;
  if (jpeg.length <= budget) return jpeg;
  try {
    final src = img.decodeJpg(jpeg);
    if (src == null) return jpeg;
    var best = jpeg;
    for (final (edge, quality) in [(144, 48), (112, 38), (88, 30)]) {
      final longest = src.width > src.height ? src.width : src.height;
      if (longest < 8) return jpeg;
      final size = longest.clamp(8, edge);
      int aligned(int value) =>
          ((value * size / longest / 8).round() * 8).clamp(8, edge);
      final small = img.copyResize(
        src,
        width: aligned(src.width),
        height: aligned(src.height),
        interpolation: img.Interpolation.average,
      );
      final out = img.encodeJpg(
        small,
        quality: quality,
        chroma: img.JpegChroma.yuv420,
      );
      if (out.length < best.length) best = out;
      if (best.length <= budget) break;
    }
    return best;
  } catch (_) {
    return jpeg;
  }
}
