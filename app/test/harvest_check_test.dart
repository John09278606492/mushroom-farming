import 'dart:async';
import 'dart:typed_data';

import 'package:flutter_test/flutter_test.dart';
import 'package:image/image.dart' as img;
import 'package:mushroom_farm/data/demo_farm_repository.dart';
import 'package:mushroom_farm/logic/alerts.dart';
import 'package:mushroom_farm/logic/notices.dart';
import 'package:mushroom_farm/ml/harvest_classifier.dart';
import 'package:mushroom_farm/ml/harvest_input.dart';
import 'package:mushroom_farm/models/farm_models.dart';
import 'package:mushroom_farm/state/farm_state.dart';

/// The demo farm, but with a camera and harvest store the test controls.
class _CameraRepo extends DemoFarmRepository {
  _CameraRepo() : super(autoTick: false, commandDelay: Duration.zero);

  final camera = StreamController<CameraShot?>.broadcast();
  final harvest = StreamController<HarvestResult?>.broadcast();
  final saved = <HarvestResult>[];

  @override
  Stream<CameraShot?> watchCamera() => camera.stream;

  @override
  Stream<HarvestResult?> watchHarvest() => harvest.stream;

  @override
  Future<void> saveHarvest(HarvestResult result) async {
    saved.add(result);
    harvest.add(result);
  }
}

class _FakeClassifier extends HarvestClassifier {
  _FakeClassifier(this.answers);
  final List<HarvestPrediction?> answers;
  int calls = 0;

  @override
  Future<HarvestPrediction?> classify(Uint8List jpeg) async => answers[calls++ % answers.length];
}

Uint8List _jpeg(int w, int h, {int r = 200, int g = 120, int b = 40}) {
  final im = img.Image(width: w, height: h);
  img.fill(im, color: img.ColorRgb8(r, g, b));
  return img.encodeJpg(im, quality: 95);
}

void main() {
  group('harvestInput', () {
    test('squashes any photo to 224x224 RGB 0..255', () {
      final x = harvestInput(_jpeg(640, 480))!;
      expect(x.length, 224 * 224 * 3);
      // JPEG is lossy: a flat colour comes back within a few levels.
      expect(x[0], closeTo(200, 4));
      expect(x[1], closeTo(120, 4));
      expect(x[2], closeTo(40, 4));
      expect(x.reduce((a, b) => a > b ? a : b), lessThanOrEqualTo(255));
    });

    test('bilinear resize uses half-pixel centres like TensorFlow', () {
      // 4x4 image whose red channel is the column number.
      final src = Float32List(4 * 4 * 3);
      for (var i = 0; i < 16; i++) {
        src[i * 3] = (i % 4).toDouble();
      }
      final out = bilinearResize(src, 4, 2);
      // Output columns sample source x = 0.5 and 2.5.
      expect([out[0], out[3]], [0.5, 2.5]);
    });

    test('rejects bytes that are not an image', () {
      expect(harvestInput(Uint8List.fromList([1, 2, 3, 4])), isNull);
    });
  });

  test('pickBest maps model labels and takes the top score', () {
    final p = pickBest(['not_ready', 'ready'], [0.13, 0.87])!;
    expect(p.label, HarvestLabel.ready);
    expect(p.confidence, closeTo(0.87, 1e-9));
    expect(pickBest(['mystery'], [1.0]), isNull);
  });

  test('nextStreak counts sure answers in a row', () {
    const ready = HarvestPrediction(HarvestLabel.ready, 0.9);
    expect(nextStreak(null, ready), 1);
    final once = HarvestResult(ts: DateTime(2026), label: HarvestLabel.ready, confidence: 0.9, streak: 1);
    expect(nextStreak(once, ready), 2);
    expect(nextStreak(once, const HarvestPrediction(HarvestLabel.ready, 0.6)), 0);
    expect(nextStreak(once, const HarvestPrediction(HarvestLabel.notReady, 0.95)), 1);
  });

  test('ready is announced only after two sure photos', () {
    final now = DateTime(2026, 11, 28, 12);
    HarvestResult r(int streak) =>
        HarvestResult(ts: now, label: HarvestLabel.ready, confidence: 0.9, streak: streak);
    expect(harvestNotice(r(1), now), isNull);
    final n = harvestNotice(r(2), now)!;
    expect(n.title, 'Mushrooms ready to harvest');
    expect(n.severity, Severity.warning);
    expect(
        harvestNotice(HarvestResult(ts: now, label: HarvestLabel.notReady, confidence: 0.99, streak: 5), now),
        isNull);
  });

  test('result survives a database round trip', () {
    final r = HarvestResult(
        ts: DateTime.fromMillisecondsSinceEpoch(1764300000000),
        label: HarvestLabel.notReady,
        confidence: 0.8234,
        streak: 3,
        model: 'v1');
    final back = HarvestResult.fromMap(r.toMap())!;
    expect(r.toMap()['label'], 'not_ready');
    expect(back.label, HarvestLabel.notReady);
    expect(back.confidence, closeTo(0.823, 1e-9));
    expect(back.streak, 3);
    expect(back.model, 'v1');
    expect(back.ts, r.ts);
  });

  group('FarmState harvest check', () {
    late _CameraRepo repo;
    final now = DateTime(2026, 11, 28, 12);

    setUp(() => repo = _CameraRepo());
    tearDown(() => repo.dispose());

    test('checks each new photo once and announces two ready photos', () async {
      final model = _FakeClassifier([const HarvestPrediction(HarvestLabel.ready, 0.9)]);
      final state = FarmState(repo, clock: () => now, tickEverySecond: false, classifier: model);
      final notices = <Notice>[];
      state.notices.listen(notices.add);
      await pumpEventQueue();

      repo.harvest.add(null);
      final shot1 = CameraShot(ts: now.subtract(const Duration(hours: 2)), jpeg: _jpeg(8, 8));
      repo.camera.add(shot1);
      await pumpEventQueue();
      expect(repo.saved.single.ts, shot1.ts);
      expect(repo.saved.single.streak, 1);
      expect(repo.saved.single.model, harvestModelVersion);
      expect(notices, isEmpty);

      repo.camera.add(shot1); // same photo again: no second check
      await pumpEventQueue();
      expect(model.calls, 1);

      repo.camera.add(CameraShot(ts: now.subtract(const Duration(hours: 1)), jpeg: _jpeg(8, 8)));
      await pumpEventQueue();
      expect(repo.saved.last.streak, 2);
      expect(notices.single.title, 'Mushrooms ready to harvest');
      expect(state.inbox.first.title, 'Mushrooms ready to harvest');
      state.dispose();
    });

    test('does not re-check a photo another phone already checked', () async {
      final model = _FakeClassifier([const HarvestPrediction(HarvestLabel.ready, 0.9)]);
      final state = FarmState(repo, clock: () => now, tickEverySecond: false, classifier: model);
      await pumpEventQueue();
      final ts = now.subtract(const Duration(minutes: 30));
      repo.camera.add(CameraShot(ts: ts, jpeg: _jpeg(8, 8)));
      await pumpEventQueue();
      expect(model.calls, 0, reason: 'waits for the stored result first');
      repo.harvest.add(HarvestResult(ts: ts, label: HarvestLabel.notReady, confidence: 0.9, streak: 1));
      await pumpEventQueue();
      expect(model.calls, 0);
      expect(state.harvest!.label, HarvestLabel.notReady);
      state.dispose();
    });

    test('an unreadable photo is reported and not retried', () async {
      final model = _FakeClassifier([null]);
      final state = FarmState(repo, clock: () => now, tickEverySecond: false, classifier: model);
      await pumpEventQueue();
      repo.harvest.add(null);
      repo.camera.add(CameraShot(ts: now, jpeg: Uint8List(4)));
      await pumpEventQueue();
      expect(state.harvestCheckError, isNotNull);
      expect(repo.saved, isEmpty);
      repo.camera.add(CameraShot(ts: now, jpeg: Uint8List(4)));
      await pumpEventQueue();
      expect(model.calls, 1);
      state.dispose();
    });

    test('without a model (web) nothing is written', () async {
      final state = FarmState(repo, clock: () => now, tickEverySecond: false);
      await pumpEventQueue();
      repo.harvest.add(null);
      repo.camera.add(CameraShot(ts: now, jpeg: _jpeg(8, 8)));
      await pumpEventQueue();
      expect(repo.saved, isEmpty);
      expect(state.harvestChecking, isFalse);
      state.dispose();
    });
  });
}
