import 'dart:io';
import 'dart:convert';
import 'dart:typed_data';
import 'package:flutter_test/flutter_test.dart';
import 'package:vesc_display_lite/firmware/firmware_updater.dart';
import 'package:vesc_display_lite/firmware/ota_info.dart';

void main() {
  test('TF811 accepts legacy and versioned sequences only', () {
    expect(OtaInfo.tfSequence('TF811-13'), 13);
    expect(OtaInfo.tfSequence('1.4.16-tf811-15'), 15);
    expect(OtaInfo.tfSequence('1.4.16-rpi-15'), isNull);
    expect(OtaInfo.tfSequence('1.4.16-tf811-15x'), isNull);
  });
  TestWidgetsFlutterBinding.ensureInitialized();
  test('TF811 package is isolated from Pi and ESP', () async {
    expect(FirmwareUpdater.canFlash('tf811', 'rpi3a'), isFalse);
    expect(FirmwareUpdater.canFlash('rpi3a', 'tf811'), isFalse);
    expect(FirmwareUpdater.canFlash('tf811', 'tf811'), isTrue);
    await expectLater(
      FirmwareUpdater.usbImageFor('tf811'),
      throwsUnsupportedError,
    );
    final image = await FirmwareUpdater.imageFor('tf811');
    expect(FirmwareUpdater.tfBuild(image), greaterThanOrEqualTo(6));
    expect(
      OtaInfo.tfSequence(await FirmwareUpdater.tfVersion()),
      FirmwareUpdater.tfBuild(image),
    );
    expect(() => FirmwareUpdater.tfBuild(Uint8List(20)), throwsFormatException);
    final corrupt = Uint8List.fromList(image)..[0] = 0;
    expect(() => FirmwareUpdater.tfBuild(corrupt), throwsFormatException);
  });

  test(
    'HTTP rejects Pi and stale builds, verifies TF811 after restart',
    () async {
      // Allow the in-process loopback fixture instead of Flutter test HTTP 400.
      final saved = HttpOverrides.current;
      HttpOverrides.global = null;
      addTearDown(() {
        HttpOverrides.global = saved;
      });
      final server = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
      final updater = FirmwareUpdater();
      addTearDown(() async {
        updater.dispose();
        await server.close(force: true);
      });
      final host = '127.0.0.1:${server.port}';
      final image = await FirmwareUpdater.imageFor('tf811');
      final target = FirmwareUpdater.tfBuild(image);
      var build = target;
      var posts = 0;
      var board = 'rpi3a';
      server.listen((req) async {
        if (req.uri.path == '/info') {
          req.response.write(
            jsonEncode({
              'board': board,
              'platform': 'linux-armv7',
              'build': build,
            }),
          );
        } else {
          expect(req.uri.path, '/ota');
          expect(req.method, 'POST');
          final data = await req.fold<List<int>>([], (a, b) => a..addAll(b));
          expect(data, image);
          posts++;
          build = target;
          req.response.write(
            'Signed package accepted. Restarting; check build after startup.',
          );
        }
        await req.response.close();
      });
      expect(await FirmwareUpdater.tfProbe(host), isNull);
      board = 'tf811';
      expect(await updater.run(model: board, host: host), isFalse);
      expect(posts, 0);
      build--;
      expect(await updater.run(model: board, host: host), isTrue);
      expect(posts, 1);
    },
  );
}
