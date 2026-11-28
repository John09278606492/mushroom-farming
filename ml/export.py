"""Test the trained model on the held-out days and export it to TFLite.

Kept apart from train.py: TF 2.16's from_keras_model() crashes on Keras 3
models on Windows, so this goes through a SavedModel instead.

Usage:
  python -I export.py <prepared dir> <output dir containing best.keras>
"""
import json
import os
import sys

import numpy as np
import tensorflow as tf

IMG = 224


def main(prepared, out_dir):
    model = tf.keras.models.load_model(os.path.join(out_dir, "best.keras"))
    test = tf.keras.utils.image_dataset_from_directory(
        os.path.join(prepared, "test"), image_size=(IMG, IMG), batch_size=16, shuffle=False)
    names = test.class_names

    # Inference model: same layers without the augmentation step.
    inp = tf.keras.Input((IMG, IMG, 3))
    x = inp
    for layer in model.layers[2:]:
        x = layer(x, training=False)
    infer = tf.keras.Model(inp, x)

    y_true, y_pred = [], []
    for xb, yb in test:
        y_true += list(yb.numpy())
        y_pred += list(infer(xb, training=False).numpy().argmax(1))
    y_true, y_pred = np.array(y_true), np.array(y_pred)
    acc = float((y_true == y_pred).mean())
    per = {names[i]: float((y_pred[y_true == i] == i).mean()) for i in range(len(names))}
    confusion = [[int(((y_true == i) & (y_pred == j)).sum()) for j in range(len(names))] for i in range(len(names))]
    print(f"TEST accuracy {acc:.3f} per class {per} confusion(rows=true) {confusion}", flush=True)

    saved = os.path.join(out_dir, "saved_model")
    infer.export(saved)
    conv = tf.lite.TFLiteConverter.from_saved_model(saved)
    conv.optimizations = [tf.lite.Optimize.DEFAULT]
    tflite = conv.convert()
    with open(os.path.join(out_dir, "harvest_model.tflite"), "wb") as f:
        f.write(tflite)
    with open(os.path.join(out_dir, "labels.txt"), "w") as f:
        f.write("\n".join(names) + "\n")

    interp = tf.lite.Interpreter(model_content=tflite)
    interp.allocate_tensors()
    i_d, o_d = interp.get_input_details()[0], interp.get_output_details()[0]
    agree = total = 0
    for xb, _ in test:
        k = infer(xb, training=False).numpy().argmax(1)
        for i in range(xb.shape[0]):
            interp.resize_tensor_input(i_d["index"], [1, IMG, IMG, 3]) if i == 0 and total == 0 else None
            interp.allocate_tensors() if i == 0 and total == 0 else None
            interp.set_tensor(i_d["index"], xb[i:i + 1].numpy().astype(np.float32))
            interp.invoke()
            agree += int(interp.get_tensor(o_d["index"]).argmax() == k[i])
            total += 1
    print(f"TFLite agrees with Keras on {agree}/{total} test photos, size {len(tflite) / 1e6:.1f} MB", flush=True)

    with open(os.path.join(out_dir, "metrics.json"), "w") as f:
        json.dump({"test_accuracy": acc, "per_class_recall": per, "confusion_rows_true": confusion,
                   "labels": names, "tflite_agrees": f"{agree}/{total}",
                   "input": "1x224x224x3 float32 RGB 0..255, photo squashed to 224x224"}, f, indent=2)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(*sys.argv[1:])
