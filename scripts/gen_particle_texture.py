#!/usr/bin/env python3
"""Create the deterministic radial RGBA texture used by the particle demo."""
import os
import struct
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PATH = os.path.join(ROOT, "assets", "textures", "particle_soft.png")
SIZE = 64
rows = []
for y in range(SIZE):
    row = bytearray([0])
    for x in range(SIZE):
        nx = (x + 0.5 - SIZE * 0.5) / (SIZE * 0.5)
        ny = (y + 0.5 - SIZE * 0.5) / (SIZE * 0.5)
        radius = (nx * nx + ny * ny) ** 0.5
        alpha = max(0.0, 1.0 - radius)
        alpha = alpha * alpha * (3.0 - 2.0 * alpha)
        core = max(0.0, 1.0 - radius * 3.0)
        row.extend((255, min(255, int(235 + 20 * core)), min(255, int(220 + 35 * core)), int(255 * alpha + 0.5)))
    rows.append(bytes(row))
raw = b"".join(rows)


def chunk(kind, payload):
    return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload) & 0xFFFFFFFF)


png = b"\x89PNG\r\n\x1a\n"
png += chunk(b"IHDR", struct.pack(">IIBBBBB", SIZE, SIZE, 8, 6, 0, 0, 0))
png += chunk(b"IDAT", zlib.compress(raw, 9))
png += chunk(b"IEND", b"")
with open(PATH, "wb") as handle:
    handle.write(png)
print("wrote", PATH)
