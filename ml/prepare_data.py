"""Turn the Mendeley "Annotated Oyster Mushroom Images" dataset into
whole-photo training folders for the harvest-readiness model.

Each raw photo has YOLO boxes, one per mushroom: class 0 = Mature,
class 1 = Immature. A photo is labelled from the share of mature mushrooms:
  ready      share >= READY_AT
  not_ready  share <= NOT_READY_AT
  (in between: unclear, left out of training)

Photos are split by DAY, not at random: photos minutes apart look almost the
same, so a random split would let the test set "cheat". Every 5th day goes to
the test set.

Usage:
  python -I prepare_data.py <raw images dir> <YOLO labels dir> <output dir>
"""
import collections
import datetime
import os
import sys

from PIL import Image

READY_AT = 0.5
NOT_READY_AT = 0.3
SIZE = 256          # stored size; training crops/resizes to 224


def main(raw_dir, yolo_dir, out_dir):
    counts = collections.Counter()
    for name in sorted(os.listdir(raw_dir)):
        if not name.lower().endswith(".jpg"):
            continue
        stem = name[:-4]
        label_file = os.path.join(yolo_dir, stem + ".txt")
        if not os.path.exists(label_file):
            continue
        cls = [line.split()[0] for line in open(label_file) if line.strip()]
        mature, immature = cls.count("0"), cls.count("1")
        if mature + immature == 0:
            continue
        share = mature / (mature + immature)
        if share >= READY_AT:
            label = "ready"
        elif share <= NOT_READY_AT:
            label = "not_ready"
        else:
            counts["skipped (unclear)"] += 1
            continue

        day = datetime.datetime.fromtimestamp(int(stem) / 1000).date().toordinal()
        split = "test" if day % 5 == 0 else "train"

        dest = os.path.join(out_dir, split, label)
        os.makedirs(dest, exist_ok=True)
        img = Image.open(os.path.join(raw_dir, name)).convert("RGB")
        img = img.resize((SIZE, SIZE), Image.BILINEAR)   # the app squashes the photo the same way
        img.save(os.path.join(dest, name), quality=92)
        counts[f"{split}/{label}"] += 1

    for k in sorted(counts):
        print(f"{k:22s} {counts[k]}")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main(*sys.argv[1:])
