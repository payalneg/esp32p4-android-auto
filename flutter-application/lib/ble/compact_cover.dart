import 'dart:typed_data';
import 'package:image/image.dart' as img;

// Linux uses the source hash as an opaque cache key. Keep it unchanged.
Uint8List compactCover(Uint8List jpeg) {
  // Keep full native 344x136 resolution (no downscaling) so the head unit
  // renders the full-bleed card crisp 1:1 like main. Media text/controls
  // preempt artwork on a higher-priority lane, so only re-encode gently at
  // Q70/Q60 when an 85-quality cover exceeds ~4.5 KB.
  const budget = 4500;
  if (jpeg.length <= budget) return jpeg;
  try {
    final src = img.decodeJpg(jpeg);
    if (src == null) return jpeg;
    var best = jpeg;
    for (final quality in [70, 60]) {
      final out = img.encodeJpg(
        src,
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
