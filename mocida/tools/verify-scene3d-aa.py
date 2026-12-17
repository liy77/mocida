#!/usr/bin/env python3
"""Inspect matching single-sample and multisample 3D fixture captures.

Supply captures from the same backend, scene, camera and target size. This
checks that visible changes are concentrated around raster edges; it does not
measure geometric ground truth, performance, or quality across graphics APIs.
Requires Pillow (pip install Pillow).
"""

import argparse
import json
from pathlib import Path

from PIL import Image, ImageChops, ImageFilter


def strongest(image):
    r, g, b = image.split()
    return ImageChops.lighter(ImageChops.lighter(r, g), b)


def load_rgb(path):
    with Image.open(path) as source:
        source.load()
        return source.convert("RGB")


def compare(before, after):
    if before.size != after.size:
        raise ValueError("capture dimensions differ")
    # An edge is a local change in any channel. Use the original 1x image to
    # identify the 3x3 neighborhood of each hard edge, not the AA image itself.
    spread = ImageChops.difference(
        before.filter(ImageFilter.MaxFilter(3)),
        before.filter(ImageFilter.MinFilter(3)),
    )
    edges = strongest(spread).point(lambda c: 255 if c >= 8 else 0)
    changed = strongest(ImageChops.difference(before, after)).point(
        lambda c: 255 if c > 2 else 0
    )
    edge_changes = ImageChops.multiply(changed, edges).histogram()[255]
    interior_changes = changed.histogram()[255] - edge_changes
    return {
        "width": before.width,
        "height": before.height,
        "edge_pixels_changed": edge_changes,
        "interior_pixels_changed": interior_changes,
        "interior_change_fraction_of_frame": interior_changes / (before.width * before.height),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("single", type=Path, help="actual 1x capture")
    parser.add_argument("multisample", type=Path, help="matched actual 2x or 4x capture")
    parser.add_argument(
        "--output-prefix",
        type=Path,
        help="write unchanged RGB captures to PREFIX-1x.png and PREFIX-msaa.png",
    )
    args = parser.parse_args()
    try:
        before, after = load_rgb(args.single), load_rgb(args.multisample)
        result = compare(before, after)
        print(json.dumps(result, indent=2))
        if result["edge_pixels_changed"] == 0:
            raise ValueError("no observable edge changes")
        if result["interior_change_fraction_of_frame"] > 0.0005:
            raise ValueError("over 0.05% of the frame changed away from original edges")
        if args.output_prefix:
            paths = [
                args.output_prefix.with_name(args.output_prefix.name + suffix)
                for suffix in ("-1x.png", "-msaa.png")
            ]
            # Don't overwrite captures, images or other existing output.
            if any(path.exists() for path in paths):
                raise ValueError("PNG output already exists; choose a new prefix")
            for path, image in zip(paths, (before, after)):
                with path.open("xb") as destination:
                    image.save(destination, format="PNG", optimize=True)
    except (OSError, ValueError) as error:
        parser.exit(1, f"verify-scene3d-aa: {error}\n")


if __name__ == "__main__":
    main()
