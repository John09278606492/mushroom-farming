import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:tflite_flutter/tflite_flutter.dart';

import 'harvest_classifier.dart';
import 'harvest_input.dart';

HarvestClassifier? createHarvestClassifier() => TfliteHarvestClassifier();

/// Runs `assets/ml/harvest_model.tflite` on the phone.
class TfliteHarvestClassifier extends HarvestClassifier {
  Interpreter? _interpreter;
  List<String> _labels = const [];
  Future<void>? _loading;

  Future<void> _load() async {
    final text = await rootBundle.loadString(harvestLabelsAsset);
    _labels = [
      for (final l in text.split('\n'))
        if (l.trim().isNotEmpty) l.trim(),
    ];
    _interpreter = await Interpreter.fromAsset(harvestModelAsset);
  }

  @override
  Future<HarvestPrediction?> classify(Uint8List jpeg) async {
    await (_loading ??= _load());
    // Decoding and resizing take a moment; keep them off the UI thread.
    final input = await compute(harvestInput, jpeg);
    if (input == null) return null;
    final output = Float32List(_labels.length);
    _interpreter!.run(input.buffer.asUint8List(), output.buffer);
    return pickBest(_labels, output);
  }

  @override
  void dispose() => _interpreter?.close();
}
