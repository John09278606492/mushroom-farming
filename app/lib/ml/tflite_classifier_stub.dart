import 'harvest_classifier.dart';

/// The web build has no TensorFlow Lite; the phone app checks the photos.
HarvestClassifier? createHarvestClassifier() => null;
