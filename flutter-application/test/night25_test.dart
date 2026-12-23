import 'dart:io';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:vesc_display_lite/firmware/firmware_updater.dart';
import 'package:vesc_display_lite/firmware/night25.dart';

void main() {
  test('Night25 is USB only', () {
    expect(FirmwareUpdater.boards, isNot(contains(Night25.model)));
    expect(FirmwareUpdater.canFlash(null, Night25.model), isFalse);
    expect(FirmwareUpdater.canFlash(Night25.model, Night25.model), isFalse);
    expect(Night25.offset, 0x20000);
  });

  test('rejects truncated and unrelated S3 images', () {
    expect(Night25.matches(Uint8List(2)), isFalse);
    final other = Uint8List(2129216)
      ..[0] = 0xe9
      ..[12] = 9;
    expect(Night25.matches(other), isFalse);
  });

  final file = File('assets/firmware/${Night25.fileName}');
  test('accepts staged Night25 and rejects a one-byte change', () {
    final bytes = file.readAsBytesSync();
    expect(Night25.matches(bytes), isTrue);
    bytes[100] ^= 1;
    expect(Night25.matches(bytes), isFalse);
  }, skip: !file.existsSync());
}
