import 'dart:typed_data';
import 'package:image/image.dart' as img;

// Linux uses the source hash as an opaque cache key. Keep it unchanged.
Uint8List compactCover(Uint8List jpeg) {
  if (jpeg.length <= 2000) return jpeg;
  try {
    final src = img.decodeJpg(jpeg);
    if (src == null || src.width < 144) return jpeg;
    final small = img.copyResize(
      src,
      width: 144,
      height:
          ((src.height * 144 / src.width / 8).round() * 8)
              .clamp(8, 144)
              .toInt(),
      interpolation: img.Interpolation.average,
    );
    final out = img.encodeJpg(
      small,
      quality: 48,
      chroma: img.JpegChroma.yuv420,
    );
    if (out.length < jpeg.length) return out;
  } catch (_) {
    /* Preserve the original if this decoder rejects it. */
  }
  return jpeg;
}
