# Harvest-readiness model

Tells from a grow-room photo whether the oyster mushrooms are **ready** to harvest or **not_ready**.
The phone app runs it on each photo from the ESP32-CAM (see `docs/harvest-detection-plan.md`).

## Version 1 (2026-11-28)

| | Correct | Accuracy |
|---|---|---|
| ready | 26 / 28 | 92.9% |
| not_ready | 49 / 56 | 87.5% |
| **all** | **75 / 84** | **89.3%** |

Tested on 84 photos from days the model never saw in training (every 5th day was held out).
The exported TFLite file gives the same answer as the Keras model on all 84.

- Model: MobileNetV2 (ImageNet weights) + a small head, transfer learning, TensorFlow 2.16.2.
- Input: one RGB photo **squashed to 224×224**, float32 pixel values **0..255** (the model scales them itself).
- Output: probabilities in the order of `labels.txt` (`not_ready`, `ready`).
- File: `harvest_model.tflite`, 2.5 MB (dynamic-range quantized).

### Labels

Each training photo has a box per mushroom marked Mature or Immature. A photo is
**ready** when at least 50% of its mushrooms are mature, **not_ready** when at most 30% are.
Photos in between (115) were left out as unclear.

### Limits

- Trained on one farm in Turkey (different camera, light and bags). Expect lower accuracy on our
  farm until our own photos are added.
- No **empty** (no mushrooms) or **over_mature** photos in this dataset, so v1 cannot output them.
  Add our own photos for these classes (at least 100 each) and retrain.

### In the app

`app/lib/ml/harvest_input.dart` prepares photos the same two-step way as training (shrink to
256×256, then TensorFlow-style bilinear to 224×224). Skipping the 256 step lost about 5 points.
Check, on the 84 test photos shrunk to 640×480 JPEG like the ESP32-CAM:

| Preprocessing | Accuracy |
|---|---|
| Python, training way | 74 / 84 (88.1%) |
| App (Dart), `tool/dump_harvest_inputs.dart` → TFLite | 73 / 84 (86.9%); ready 26 / 28 |
| App, one-step resize to 224 (old) | 70 / 84 (83.3%) |

The model runs on Android (`tflite_flutter`); the web build only shows stored results.

## Re-train

```
python -m venv C:\dev\ml-venv
C:\dev\ml-venv\Scripts\python -m pip install tensorflow==2.16.2 pillow numpy
C:\dev\ml-venv\Scripts\python -I ml\prepare_data.py "<Raw Images>" "<YOLO Format>" C:\dev\mushroom-dataset\prepared
C:\dev\ml-venv\Scripts\python -I ml\train.py C:\dev\mushroom-dataset\prepared ml\out
C:\dev\ml-venv\Scripts\python -I -u ml\export.py C:\dev\mushroom-dataset\prepared ml\out
```

`export.py` is separate because TF 2.16's `from_keras_model()` crashes on Keras 3 models on Windows;
it exports through a SavedModel instead. Set `TF_XLA_FLAGS=--tf_xla_auto_jit=0` if TensorFlow
stops with "LLVM ERROR: Failed to infer result type(s)".

## Dataset and citation (CC BY 4.0)

Duman, Sonay; Elewi, Abdullah; Hajhamed, Abdulsalam; Khankan, Rasheed; Souag, Amina; Ahmed, Asma (2024),
"Annotated Oyster Mushroom Images", Mendeley Data, V1, doi: 10.17632/hf55tkx489.1.
License: CC BY 4.0. The images are not stored in this repository.
