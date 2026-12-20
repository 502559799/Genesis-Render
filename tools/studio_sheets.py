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


def _soft_matte(image):
    """Estimate coverage for faint RGB art on a nearly constant matte, never native alpha."""
    *channels, alpha = image.getextrema()
    if alpha[0] != 255 or any(hi - lo > 96 for lo, hi in channels):
        return None
    rgb = np.asarray(image)[:, :, :3]
    edge = np.concatenate((rgb[0], rgb[-1], rgb[:, 0], rgb[:, -1]))
    base = np.rint(np.median(edge, axis=0)).astype(np.int16)
    noise = max(1, int(np.ceil(np.percentile(np.abs(edge - base).max(axis=1), 99.9))))
    if noise > 4:
        return None  # A checkerboard or textured background needs the ordinary matte rules.

    # Colour distance also captures pale coloured glows of similar luminance.
    # Keep one byte per pixel rather than a full float RGB working image.
    distance = np.zeros(rgb.shape[:2], dtype=np.uint8)
    for c, value in enumerate(base):
        delta = np.abs(rgb[:, :, c].astype(np.int16) - value)
        np.maximum(distance, delta.astype(np.uint8), out=distance)
    # PIL counts L pixels directly; np.bincount would widen the whole image to intp.
    histogram = np.asarray(Image.fromarray(distance).histogram())
    histogram[:noise + 1] = 0
    if not histogram.any():
        return None
    # Alpha isn't uniquely recoverable from RGB. Use one curve for the whole
    # sheet, not per-pose normalization, so fading particles stay faint.
    p90 = np.searchsorted(histogram.cumsum(), .90 * histogram.sum())
    scale = np.clip((p90 - noise) / 3, 2., 9.)
    coverage = 1 - np.exp(-np.maximum(np.arange(256) - noise, 0) / scale)
    alpha = np.rint(255 * coverage).astype(np.uint8)[distance]
    result = image.copy()
    result.putalpha(Image.fromarray(alpha))
    return result


def _runs(occupied, gap=0):
    """Exclusive bounds of each group separated by an empty gutter."""
    boundaries = np.flatnonzero(np.diff(np.pad(occupied, 1)))
    if gap and boundaries.size:
        # A few empty scanlines inside a translucent plume aren't a new pose.
        keep = np.diff(boundaries)[1::2] > gap
        boundaries = boundaries[np.r_[True, np.repeat(keep, 2), True]]
    return boundaries.reshape(-1, 2).tolist()


def _group_details(spans):
    """Attach small detached marks to a dominant span without using the requested count."""
    if len(spans) < 2:
        return spans
    groups = []
    start, end = spans[0]
    widest = end - start
    largest_join = 0
    smallest_gutter = float("inf")
    for left, right in spans[1:]:
        gap = left - end
        width = right - left
        if 8 * gap <= max(widest, width):
            largest_join = max(largest_join, gap)
            widest = max(widest, width)
        else:
            smallest_gutter = min(smallest_gutter, gap)
            groups.append((start, end, widest))
            start, widest = left, width
        end = right
    groups.append((start, end, widest))
    # Never collapse two substantial subjects, or choose between similar gaps.
    # The crop keeps all pixels, including the detached details and their offsets.
    if (smallest_gutter < 3 * largest_join
            or any(4 * (right - left) > 5 * main for left, right, main in groups)):
        return spans
    return [(left, right) for left, right, _ in groups]


def _pose_boxes(visible, rows, frames, gap):
    if not rows or frames % len(rows):
        return []
    columns = frames // len(rows)
    boxes = []
    for top, bottom in rows:
        spans = _runs(visible[top:bottom].any(axis=0), gap)
        if len(spans) > columns:
            spans = _group_details(spans)
        if len(spans) != columns:
            return []
        boxes.extend((left, top, right, bottom) for left, right in spans)
    return boxes


def repack(image, size, frames, *, aligned=False):
    """Accept only unambiguous rows or rectangular grids, read left-to-right, top-to-bottom."""
    width, height = size
    cell = width // frames
    if width % frames or min(cell, height) < 8 or image.width < cell or image.height < height:
        raise ValueError("Invalid target cells")
    sheet = _soft_matte(image)
    if aligned:
        # The existing cell origins carry motion. Re-centering each pose would
        # erase lateral movement, even when only the matte needed correcting.
        strip = image if sheet is None else sheet
        return strip if strip.size == size else strip.resize(size, Image.Resampling.LANCZOS)
    soft = sheet is not None
    if not soft:
        sheet = _unmatte(image)
    visible = np.asarray(sheet.getchannel("A")) >= 16
    # Join only sub-cell gaps in estimated alpha. Never cut through visible
    # pixels or keep widening the tolerance to force the requested count.
    gap = max(1, min(image.width, image.height) // 96) if soft else 0
    rows = _runs(visible.any(axis=1), gap)
    boxes = _pose_boxes(visible, rows, frames, gap)
    if not boxes:
        grouped = _group_details(rows)
        if grouped != rows:
            rows = grouped
            boxes = _pose_boxes(visible, rows, frames, gap)
    if not boxes:
        raise ValueError("Missing, touching or ambiguous poses")
    columns = frames // len(rows)
    if image.width < columns * cell or image.height < len(rows) * height:
        raise ValueError("Insufficient source resolution")
    for left, top, right, bottom in boxes:
        if (top == 0 or bottom == image.height or left == 0 or right == image.width
                or right - left < 4 or bottom - top < 4):
            raise ValueError("Clipped or empty pose")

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
