// Turns a camera photo into the input the harvest model expects.
// Pure Dart (no Flutter), so tool/ scripts can check it against Python.

import 'dart:typed_data';

import 'package:image/image.dart' as img;

const harvestModelAsset = 'assets/ml/harvest_model.tflite';
const harvestLabelsAsset = 'assets/ml/labels.txt';

/// Written to `harvest/latest` so old results can be told apart after a retrain.
const harvestModelVersion = 'v1';

/// The model's input is 224x224 RGB (see ml/README.md).
const harvestInputSize = 224;

/// Training photos were first stored at this size (ml/prepare_data.py).
const _storedSize = 256;

/// Decodes [jpeg] and squashes it to 224x224 (no crop) the same two-step way
/// as training: shrink to 256x256, then bilinear to 224x224 like Keras'
/// image loader. Skipping the 256 step cost about 5 points of accuracy on the
/// test photos. Returns float32 RGB 0..255 in row order (the model scales the
/// values itself), or null when the bytes are not a readable image.
Float32List? harvestInput(Uint8List jpeg) {
  final decoded = img.decodeImage(jpeg);
  if (decoded == null) return null;
  final rgb = decoded.numChannels == 3 && decoded.bitsPerChannel == 8
      ? decoded
      : decoded.convert(numChannels: 3, format: img.Format.uint8);
  final stored = img.copyResize(rgb,
      width: _storedSize, height: _storedSize, interpolation: img.Interpolation.average);
  final src = Float32List(_storedSize * _storedSize * 3);
  var i = 0;
  for (final p in stored) {
    src[i++] = p.r.toDouble();
    src[i++] = p.g.toDouble();
    src[i++] = p.b.toDouble();
  }
  return bilinearResize(src, _storedSize, harvestInputSize);
}

/// Square RGB bilinear resize matching TensorFlow's `tf.image.resize`
/// (half-pixel centres, no antialiasing).
Float32List bilinearResize(Float32List src, int from, int to) {
  final out = Float32List(to * to * 3);
  final scale = from / to;
  final lo = Int32List(to), hi = Int32List(to);
  final frac = Float64List(to);
  for (var d = 0; d < to; d++) {
    final s = ((d + 0.5) * scale - 0.5).clamp(0, from - 1).toDouble();
    lo[d] = s.floor();
    hi[d] = lo[d] + 1 < from ? lo[d] + 1 : from - 1;
    frac[d] = s - lo[d];
  }
  var o = 0;
  for (var y = 0; y < to; y++) {
    final r0 = lo[y] * from, r1 = hi[y] * from;
    final fy = frac[y];
    for (var x = 0; x < to; x++) {
      final fx = frac[x];
      final a = (r0 + lo[x]) * 3, b = (r0 + hi[x]) * 3;
      final c = (r1 + lo[x]) * 3, d = (r1 + hi[x]) * 3;
      for (var ch = 0; ch < 3; ch++) {
        final top = src[a + ch] + (src[b + ch] - src[a + ch]) * fx;
        final bottom = src[c + ch] + (src[d + ch] - src[c + ch]) * fx;
        out[o++] = top + (bottom - top) * fy;
      }
    }
  }
  return out;
}
