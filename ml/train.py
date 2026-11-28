"""Train the harvest-readiness model (MobileNetV2 transfer learning) and
export it for the phone app as TensorFlow Lite.

Input to the exported model: one RGB photo resized to 224x224, float32
pixel values 0..255 (the model scales them itself). Output: probabilities in
the order of labels.txt.

Usage:
  python -I train.py <prepared dir (train/ and test/)> <output dir>
"""
import json
import os
import sys

import numpy as np
import tensorflow as tf

IMG = 224
BATCH = 16
SEED = 7


def datasets(prepared):
    common = dict(image_size=(IMG, IMG), batch_size=BATCH, label_mode="int", seed=SEED)
    train = tf.keras.utils.image_dataset_from_directory(
        os.path.join(prepared, "train"), validation_split=0.15, subset="training", **common)
    val = tf.keras.utils.image_dataset_from_directory(
        os.path.join(prepared, "train"), validation_split=0.15, subset="validation", **common)
    test = tf.keras.utils.image_dataset_from_directory(
        os.path.join(prepared, "test"), shuffle=False, **common)
    return train, val, test, train.class_names


def build(num_classes):
    augment = tf.keras.Sequential([
        tf.keras.layers.RandomFlip("horizontal"),
        tf.keras.layers.RandomRotation(0.06),
        tf.keras.layers.RandomZoom(0.15),
        tf.keras.layers.RandomTranslation(0.08, 0.08),
        tf.keras.layers.RandomBrightness(0.25),
        tf.keras.layers.RandomContrast(0.25),
    ], name="augment")
    base = tf.keras.applications.MobileNetV2(input_shape=(IMG, IMG, 3), include_top=False, weights="imagenet")
    base.trainable = False
    inp = tf.keras.Input((IMG, IMG, 3))
    x = augment(inp)
    x = tf.keras.layers.Rescaling(1 / 127.5, offset=-1)(x)     # 0..255 -> -1..1, as MobileNetV2 expects
    x = base(x, training=False)
    x = tf.keras.layers.GlobalAveragePooling2D()(x)
    x = tf.keras.layers.Dropout(0.3)(x)
    out = tf.keras.layers.Dense(num_classes, activation="softmax")(x)
    return tf.keras.Model(inp, out), base


def class_weights(train, n):
    counts = np.zeros(n)
    for _, y in train.unbatch():
        counts[int(y)] += 1
    return {i: counts.sum() / (n * counts[i]) for i in range(n)}


def evaluate(model, test, names):
    y_true, y_pred = [], []
    for x, y in test:
        p = model.predict(x, verbose=0)
        y_true += list(y.numpy())
        y_pred += list(p.argmax(1))
    y_true, y_pred = np.array(y_true), np.array(y_pred)
    acc = float((y_true == y_pred).mean())
    per = {names[i]: float((y_pred[y_true == i] == i).mean()) for i in range(len(names))}
    confusion = [[int(((y_true == i) & (y_pred == j)).sum()) for j in range(len(names))] for i in range(len(names))]
    return acc, per, confusion


def main(prepared, out_dir):
    tf.keras.utils.set_random_seed(SEED)
    os.makedirs(out_dir, exist_ok=True)
    train, val, test, names = datasets(prepared)
    print("classes:", names)
    weights = class_weights(train, len(names))
    train = train.prefetch(2)
    model, base = build(len(names))
    ckpt = os.path.join(out_dir, "best.keras")
    callbacks = [
        tf.keras.callbacks.ModelCheckpoint(ckpt, monitor="val_accuracy", save_best_only=True),
        tf.keras.callbacks.EarlyStopping(monitor="val_loss", patience=5, restore_best_weights=True),
    ]

    # 1) train only the new head
    model.compile(optimizer=tf.keras.optimizers.Adam(1e-3), loss="sparse_categorical_crossentropy", metrics=["accuracy"], jit_compile=False)
    model.fit(train, validation_data=val, epochs=15, class_weight=weights, callbacks=callbacks, verbose=2)

    # 2) fine-tune the top of MobileNetV2 gently
    base.trainable = True
    for layer in base.layers[:-30]:
        layer.trainable = False
    model.compile(optimizer=tf.keras.optimizers.Adam(1e-5), loss="sparse_categorical_crossentropy", metrics=["accuracy"], jit_compile=False)
    model.fit(train, validation_data=val, epochs=12, class_weight=weights, callbacks=callbacks, verbose=2)

    acc, per, confusion = evaluate(model, test, names)
    print(f"TEST accuracy {acc:.3f}  per class {per}  confusion (rows=true) {confusion}")

    # Export for the phone: drop the augmentation layers (only active in training anyway).
    infer = tf.keras.Sequential([tf.keras.Input((IMG, IMG, 3))] + [l for l in model.layers[2:]])
    conv = tf.lite.TFLiteConverter.from_keras_model(infer)
    conv.optimizations = [tf.lite.Optimize.DEFAULT]           # smaller file, same answers
    tflite = conv.convert()
    with open(os.path.join(out_dir, "harvest_model.tflite"), "wb") as f:
        f.write(tflite)
    with open(os.path.join(out_dir, "labels.txt"), "w") as f:
        f.write("\n".join(names) + "\n")

    # Check the TFLite file gives the same results as the Keras model.
    interp = tf.lite.Interpreter(model_content=tflite)
    interp.allocate_tensors()
    inp, outp = interp.get_input_details()[0], interp.get_output_details()[0]
    agree = total = 0
    for x, _ in test:
        k = model.predict(x, verbose=0).argmax(1)
        for i in range(x.shape[0]):
            interp.set_tensor(inp["index"], x[i:i + 1].numpy().astype(np.float32))
            interp.invoke()
            agree += int(interp.get_tensor(outp["index"]).argmax() == k[i])
            total += 1
    print(f"TFLite agrees with Keras on {agree}/{total} test photos, size {len(tflite) / 1e6:.1f} MB")

    with open(os.path.join(out_dir, "metrics.json"), "w") as f:
        json.dump({"test_accuracy": acc, "per_class_recall": per, "confusion_rows_true": confusion,
                   "labels": names, "tflite_agrees": f"{agree}/{total}"}, f, indent=2)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(*sys.argv[1:])
