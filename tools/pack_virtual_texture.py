#!/usr/bin/env python3
"""Compile an sRGB base color image into a random-access GVT1 pyramid."""
import argparse
from pathlib import Path
import struct
import zlib
from tempfile import NamedTemporaryFile

from PIL import Image, ImageOps

TILE = 126


def pack(image, output, grid):
    if grid not in (2, 4, 8, 16, 32, 64):
        raise ValueError("grid must be a power of two in [2, 64]")
    image = ImageOps.exif_transpose(image).convert("RGBA")
    count = (4 * grid * grid - 1) // 3
    with output.open("wb") as dst:
        dst.write(struct.pack("<4sII", b"GVT1", grid, count))
        dst.write(bytes(count * 8))
        index = bytearray()
        n = 1
        while n <= grid:
            side = n * TILE
            level = image.resize((side, side), Image.Resampling.LANCZOS)
            # Repeat at the outer boundary. Internal borders come from neighbours.
            border = Image.new("RGBA", (side + 2, side + 2))
            border.paste(level, (1, 1))
            for x in (0, side + 1):
                u = (x - 1) % side
                border.paste(level.crop((u, 0, u + 1, side)), (x, 1))
            for y in (0, side + 1):
                v = 1 + (y - 1) % side
                border.paste(border.crop((0, v, side + 2, v + 1)), (0, y))
            for y in range(0, side, TILE):
                for x in range(0, side, TILE):
                    raw = border.crop((x, y, x + 128, y + 128)).tobytes()
                    data = zlib.compress(raw, 6)
                    index.extend(struct.pack("<II", len(data), zlib.crc32(raw)))
                    dst.write(data)
            n *= 2
        dst.seek(12)
        dst.write(index)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--grid", type=int, default=32, choices=[2, 4, 8, 16, 32, 64],
                        help="tiles per edge, image is resampled to grid * 126 square")
    args = parser.parse_args()
    if args.source.resolve() == args.output.resolve():
        parser.error("choose a separate output file")
    # Publish only a complete file. Existing readers keep the previous index and data.
    with NamedTemporaryFile(dir=args.output.parent, delete=False) as tmp:
        staging = Path(tmp.name)
    try:
        with Image.open(args.source) as source:
            pack(source, staging, args.grid)
        staging.replace(args.output)
    finally:
        staging.unlink(missing_ok=True)
