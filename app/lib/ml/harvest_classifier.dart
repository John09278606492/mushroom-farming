import 'dart:typed_data';

import '../models/farm_models.dart';

export 'tflite_classifier_stub.dart' if (dart.library.ffi) 'tflite_classifier.dart'
    show createHarvestClassifier;

/// A result counts as "sure" from this confidence (docs/harvest-detection-plan.md).
const harvestSureAt = 0.8;

class HarvestPrediction {
  const HarvestPrediction(this.label, this.confidence);
  final HarvestLabel label;
  final double confidence;
}

/// Runs the harvest-readiness model on a photo.
abstract class HarvestClassifier {
  /// Null when the photo cannot be read.
  Future<HarvestPrediction?> classify(Uint8List jpeg);

  void dispose() {}
}

/// Picks the most likely label from the model's [probs] (in [labels] order).
/// Labels the app does not know are skipped.
HarvestPrediction? pickBest(List<String> labels, List<double> probs) {
  HarvestPrediction? best;
  for (var i = 0; i < labels.length && i < probs.length; i++) {
    final label = parseHarvestLabel(labels[i]);
    if (label == null) continue;
    if (best == null || probs[i] > best.confidence) best = HarvestPrediction(label, probs[i]);
  }
  return best;
}

/// How many photos in a row gave the same sure answer, counting this one.
int nextStreak(HarvestResult? previous, HarvestPrediction p) {
  if (p.confidence < harvestSureAt) return 0;
  if (previous != null && previous.label == p.label && previous.confidence >= harvestSureAt) {
    return previous.streak + 1;
  }
  return 1;
}
