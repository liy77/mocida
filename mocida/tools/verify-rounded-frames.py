"""Read-only pixel check for test_rounded_frame_bench's 800×500 PNG.

Requires Pillow. Inspect the exact rendered PNG without resizing it. The circle
mask reference uses 16×16 subpixel samples. Metrics describe measured corners,
not a visual quality score for a whole application.
"""
import argparse
from dataclasses import dataclass
import json
import math
from pathlib import Path
from statistics import mean

from PIL import Image


@dataclass(frozen=True)
class Shape:
    x: float
    y: float
    w: int
    h: int
    radii: tuple
    interior: tuple


FOREGROUNDS = {
    "uniform": Shape(28.25, 30.50, 172, 112, (30, 30, 30, 30), (95, 65)),
    "mixed": Shape(226.25, 30.50, 196, 112, (36, 6, 26, 16), (305, 65)),
    "large": Shape(28.25, 172.50, 744, 120, (52, 6, 36, 14), (400, 218)),
    "clipped_child": Shape(460.25, 30.50, 312, 112, (28, 28, 28, 28), (590, 50)),
}
MATERIALS = {
    "glass": (28.25, 326.50, 352, 118),
    "metal": (420.25, 326.50, 352, 118),
}
STEPS = [(i + 0.5) / 16.0 for i in range(16)]


def load(path):
    with Image.open(path) as image:
        if image.format != "PNG" or image.size != (800, 500):
            raise ValueError(f"{path}: expected original 800×500 fixture PNG")
        return image.convert("RGB")


def corners(shape):
    x, y, w, h = shape.x, shape.y, shape.w, shape.h
    yield 0, x, y, 1, 1
    yield 1, x + w, y, -1, 1
    yield 2, x + w, y + h, -1, -1
    yield 3, x, y + h, 1, -1


def bounds(coord, direction, radius):
    one, two = sorted((coord, coord + radius * direction))
    return range(math.floor(one) - 2, math.ceil(two) + 2)


def coverage(x, y, corner_x, corner_y, x_dir, y_dir, radius):
    count = 0
    for dy in STEPS:
        v = (y + dy - corner_y) * y_dir
        if v < 0:
            continue
        for dx in STEPS:
            u = (x + dx - corner_x) * x_dir
            if u >= 0 and max(0.0, radius - u)**2 + max(0.0, radius - v)**2 <= radius**2:
                count += 1
    return count / len(STEPS)**2


def shape_metrics(image, bg, shape):
    fill = image.getpixel(shape.interior)
    axis = tuple(f - b for f, b in zip(fill, bg))
    denominator = sum(v * v for v in axis)
    if denominator < 500:
        raise ValueError(f"drawing did not have enough contrast: {shape}")
    out = []
    for idx, cx, cy, xd, yd in corners(shape):
        r = shape.radii[idx]
        errors = []
        band = []
        alpha_pixels = 0
        for y in bounds(cy, yd, r):
            for x in bounds(cx, xd, r):
                ideal = coverage(x, y, cx, cy, xd, yd, r)
                pixel = image.getpixel((x, y))
                observed = sum((p - b) * d for p, b, d in zip(pixel, bg, axis)) / denominator
                observed = max(0.0, min(1.0, observed))
                err = abs(ideal - observed)
                errors.append(err)
                if 0 < ideal < 1:
                    band.append(err)
                    alpha_pixels += 0.025 < observed < 0.975
        out.append({"roi_mae": round(mean(errors), 4), "edge_mae": round(mean(band), 4),
                    "partial_coverage_pixels": alpha_pixels})
    return out


def check(path):
    image = load(path)
    bg = image.getpixel((0, 0))
    if bg != (15, 23, 35):
        raise ValueError(f"{path}: wrong fixture background {bg}")
    shapes = {key: shape_metrics(image, bg, shape) for key, shape in FOREGROUNDS.items()}
    materials = {}
    for name, (x, y, width, height) in MATERIALS.items():
        samples = [(int(x + 2), int(y + 2)), (int(x + width - 2), int(y + 2)),
                   (int(x + width - 2), int(y + height - 2)), (int(x + 2), int(y + height - 2))]
        materials[name] = {"outside_corner_background": sum(image.getpixel(p) == bg for p in samples),
                           "distinct_interior_colors": len({image.getpixel((i, int(y + height / 2)))
                                                           for i in range(int(x + 30), int(x + width - 30))})}
    return {"path": str(path), "shapes": shapes, "materials": materials}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path, nargs="?")
    opts = parser.parse_args()
    before = check(opts.before)
    result = [before]
    if opts.after:
        after = check(opts.after)
        result.append(after)
        wide = "large"
        before_error = mean(row["roi_mae"] for row in before["shapes"][wide])
        after_error = mean(row["roi_mae"] for row in after["shapes"][wide])
        if after_error >= before_error:
            raise ValueError(f"wide mixed corner mask did not improve: {before_error:.4f} → {after_error:.4f}")
        for name, corners in after["shapes"].items():
            if any(row["partial_coverage_pixels"] < 1 for row in corners):
                raise ValueError(f"{name}: a corner has no measured antialiasing")
        for name, material in after["materials"].items():
            if material["outside_corner_background"] != 4 or material["distinct_interior_colors"] < 4:
                raise ValueError(f"{name}: background leaked or the material disappeared")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
