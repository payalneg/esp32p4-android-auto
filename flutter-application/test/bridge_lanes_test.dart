import 'dart:async';
import 'package:flutter_test/flutter_test.dart';
import 'package:vesc_display_lite/ble/bridge_lanes.dart';

void main() {
  test(
    'notification overtakes a cover, retains order and resumes the cover',
    () async {
      final q = BridgeLanes();
      final order = <String>[];
      final first = Completer<void>();
      final resume = Completer<void>();
      final bulk = q.add(false, () async {
        order.add('start');
        first.complete();
        await resume.future;
        await q.yieldToText();
        order.add('end');
      });
      await first.future;
      final other = q.add(false, () async {
        order.add('next');
      });
      final a = q.add(true, () async {
        order.add('a');
      });
      final b = q.add(true, () async {
        order.add('b');
      });
      resume.complete();
      await Future.wait([bulk, other, a, b]);
      expect(order, ['start', 'a', 'b', 'end', 'next']);
      expect(q.waiting, isFalse);
    },
  );
  test('failed text does not block later PDUs', () async {
    final q = BridgeLanes();
    await expectLater(
      q.add(true, () async => throw StateError('link')),
      throwsStateError,
    );
    await q.yieldToText();
    await q.add(true, () async {});
    expect(q.waiting, isFalse);
  });
}
