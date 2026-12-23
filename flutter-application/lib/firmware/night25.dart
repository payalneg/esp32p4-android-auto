import 'dart:io';
import 'dart:typed_data';

import 'package:crypto/crypto.dart';
import 'package:flutter/services.dart';
import 'package:path_provider/path_provider.dart';

import 'esp_image.dart';

/// Explicit USB choice only. The S3 chip ID cannot identify the attached LCD.
class Night25 {
  static const model = 'jc3248w535en-night25';
  static const name = 'JC3248W535EN · Night25';
  static const fileName = 'JC3248-VESC-Night25-app.bin';
  static const offset = 0x20000;

  static bool matches(Uint8List bytes) {
    if (bytes.length != 2129216) return false;
    final info = inspectEspImage(bytes);
    return info.isApplication &&
        info.chipId == 9 &&
        sha256.convert(bytes).toString() ==
            'f354d2b588210b5fe48c042eba9c12b8103ab2c1d81e493091868029abc3d2bf';
  }

  static Future<File> _cache() async {
    final dir = await getApplicationSupportDirectory();
    return File('${dir.path}/$fileName');
  }

  static Future<Uint8List?> load() async {
    try {
      final file = await _cache();
      if (await file.exists() && await file.length() == 2129216) {
        final bytes = await file.readAsBytes();
        if (matches(bytes)) return bytes;
      }
    } catch (_) {
      // Storage can be unavailable. Still try the optional packaged asset.
    }
    try {
      final data = await rootBundle.load('assets/firmware/$fileName');
      final bytes = data.buffer.asUint8List(data.offsetInBytes, data.lengthInBytes);
      if (matches(bytes)) return bytes;
    } catch (_) {
      // Standard P4 builds do not stage this asset.
    }
    return null;
  }

  static Future<void> remember(Uint8List bytes) async {
    if (!matches(bytes)) return;
    try {
      await (await _cache()).writeAsBytes(bytes, flush: true);
    } on Exception {
      // A failed cache write must not prevent the current USB operation.
    }
  }
}
