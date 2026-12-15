"""Normalize separated sprite poses without assuming a model's output canvas."""

import numpy as np
from PIL import Image


def _outside(mask):
    """Flood from a common border, visiting horizontal spans rather than individual pixels."""
    remaining = np.pad(mask, 1, constant_values=True)
    remaining = np.pad(remaining, 1, constant_values=False)
    pending = [(1, 1)]
    while pending:
        y, x = pending.pop()
        line = remaining[y]
        if not line[x]:
            continue
        left = x + 1 - line[x::-1].argmin()
        right = x + line[x:].argmin()
        line[left:right] = False
        for neighbor in (y - 1, y + 1):
            row = remaining[neighbor, left:right]
            if row[0]:
                pending.append((neighbor, left))
            pending.extend((neighbor, left + 1 + i) for i in np.flatnonzero(row[1:] & ~row[:-1]))
    return mask & ~remaining[2:-2, 2:-2]


def _unmatte(image):
    """Preserve native alpha and enclosed highlights, including on a light checker matte."""
    alpha = image.getchannel("A")
    if alpha.getextrema()[0] < 255:
        return image
    rgb = np.asarray(image)[:, :, :3]
    edge = np.concatenate((rgb[0], rgb[-1], rgb[:, 0], rgb[:, -1]))
    lo, hi = np.percentile(edge, [2, 98], axis=0)
    # A textured scene is not a reliable matte. Allow mild colour variation,
    # including a transparency checkerboard baked into the RGB pixels.
    if (hi - lo).max() > 48:
        raise ValueError("Nonuniform sheet background")
    center = ((lo + hi) / 2).astype(np.int16)
    tolerance = max(20, int((hi - lo).max() / 2) + 10)
    matte = np.ones(rgb.shape[:2], dtype=bool)
    for channel, value in enumerate(center):
        matte &= np.abs(rgb[:, :, channel].astype(np.int16) - value) <= tolerance
    # Do not turn noisy texture into millions of Python flood-fill spans.
    if np.count_nonzero(matte[:, 1:] != matte[:, :-1]) > 128 * max(image.size):
        raise ValueError("Too many disconnected background spans")
    result = image.copy()
    result.putalpha(Image.fromarray((~_outside(matte)).astype(np.uint8) * 255))
    return result


def _runs(occupied):
    """Exclusive bounds of each group separated by an empty gutter."""
    boundaries = np.flatnonzero(np.diff(np.pad(occupied, 1)))
    return boundaries.reshape(-1, 2).tolist()


def repack(image, size, frames):
    """Accept only unambiguous rows or rectangular grids, read left-to-right, top-to-bottom."""
    width, height = size
    cell = width // frames
    if width % frames or min(cell, height) < 8 or image.width < cell or image.height < height:
        raise ValueError("Invalid target cells")
    sheet = _unmatte(image)
    visible = np.asarray(sheet.getchannel("A")) >= 16
    rows = _runs(visible.any(axis=1))
    if not rows or frames % len(rows):
        raise ValueError("Ambiguous row count")
    columns = frames // len(rows)
    if image.width < columns * cell or image.height < len(rows) * height:
        raise ValueError("Insufficient source resolution")
    boxes = []
    for top, bottom in rows:
        spans = _runs(visible[top:bottom].any(axis=0))
        if len(spans) != columns or top == 0 or bottom == image.height:
            raise ValueError("Missing, touching or clipped poses")
        for left, right in spans:
            if left == 0 or right == image.width or right - left < 4 or bottom - top < 4:
                raise ValueError("Clipped or empty pose")
            boxes.append((left, top, right, bottom))

    # One scale for the entire animation. Shared row bounds preserve jumps
    # and the ground line; isolated crops prevent colour bleed between poses.
    padding = max(2, min(cell, height) // 16)
    scale = min((cell - 2 * padding) / max(r - l for l, _, r, _ in boxes),
                (height - 2 * padding) / max(b - t for _, t, _, b in boxes))
    output = Image.new("RGBA", size)
    for index, box in enumerate(boxes):
        crop = sheet.crop(box)
        w, h = max(1, round(crop.width * scale)), max(1, round(crop.height * scale))
        frame = crop.resize((w, h), Image.Resampling.LANCZOS)
        output.paste(frame, (index * cell + (cell - w) // 2, (height - h) // 2))
    return output
