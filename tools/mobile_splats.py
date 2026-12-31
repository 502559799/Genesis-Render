"""Prepare nested SPZ prefixes in a private mobile export, without re-quantizing attributes."""
import gzip
import posixpath
import struct
import zlib


_HEADER = struct.Struct("<4sIIBBBB")
_MAX_POINTS = 4_000_000


def collect_splats(scene, path, references):
    for i, node in enumerate(scene.get("entities", [])):
        comps = node.get("components") if isinstance(node, dict) else None
        if not isinstance(comps, dict):
            continue
        cloud = comps.get("gaussian_splat", comps.get("gaussian"))
        if not isinstance(cloud, dict):
            continue
        name = cloud.get("path", cloud.get("source_path"))
        if not isinstance(name, str) or not name.lower().endswith(".spz"):
            continue
        name = posixpath.normpath(name.removeprefix("res://"))
        if cloud.get("sort", True) is not True:
            raise ValueError(f"{path}: entities[{i}] draws {name} in file order, cannot reorder for LOD")
        references.add(name)


def _progressive_order(np, xyz, alpha, scales):
    # Contract distant scenery before building the octree. A sky shell or a
    # single far outlier should not set the voxel size for the entire subject.
    delta = xyz - np.median(xyz, axis=0)
    dist2 = np.einsum("ij,ij->i", delta, delta)
    radius2 = np.median(dist2)
    if radius2 == 0:
        radius2 = np.median(dist2[dist2 > 0]) if dist2.any() else 1.0
    depth2 = dist2 + radius2
    grid = np.clip((delta / np.sqrt(depth2[:, None]) + 1) * 512, 0, 1023).astype(np.uint32)
    del delta, dist2
    # Approximate the largest projected ellipse by the product of its two
    # major scales. SPZ stores log scales in steps of 1/16. Use log space.
    axes = scales.astype(np.int32)
    log_area = (axes.sum(axis=1) - axes.min(axis=1)) / 16.0
    score = np.log(alpha.astype(np.float64)) + log_area - np.log(depth2)
    best = np.argsort(-score, kind="stable")

    # Visit children in Morton order. Each parent inherits its strongest
    # child so every coarser level is a strict subset of the finer levels.
    keys = np.zeros(len(xyz), dtype=np.uint32)
    for bit in range(10):
        for axis in range(3):
            keys |= ((grid[:, axis] >> bit) & 1) << (3 * bit + axis)
    rank = np.argsort(keys[best], kind="stable")
    keys = keys[best[rank]]
    levels = np.full(len(best), 11, dtype=np.uint8)
    for level in range(10, -1, -1):
        starts = np.r_[0, np.flatnonzero(keys[1:] != keys[:-1]) + 1]
        rank = np.minimum.reduceat(rank, starts)
        levels[rank] = level
        keys = keys[starts] >> 3
    return best[np.argsort(levels, kind="stable")]


def progressive_spz(data, limit):
    """Return a capped SPZ and input/output counts, preserving all SH and rotation bytes."""
    if type(limit) is not int or not 1 <= limit <= 0xffffffff:
        raise ValueError("--splat-lod expects a positive 32-bit point limit")
    try:
        import numpy as np
    except ImportError as exc:
        raise ValueError("Install NumPy to use --splat-lod") from exc
    compressed = data.startswith(b"\x1f\x8b")
    if compressed:
        decoder = zlib.decompressobj(16 + zlib.MAX_WBITS)
        try:
            data = decoder.decompress(data, _HEADER.size + 65 * _MAX_POINTS + 1)
        except zlib.error as exc:
            raise ValueError("Invalid SPZ gzip stream") from exc
        if not decoder.eof or decoder.unused_data:
            raise ValueError("Incomplete, oversized or concatenated SPZ gzip stream")
    if len(data) < _HEADER.size:
        raise ValueError("Truncated SPZ header")
    magic, version, n, degree, bits, flags, reserved = _HEADER.unpack_from(data)
    if (magic != b"NGSP" or version not in (1, 2, 3) or degree > 3 or bits > 24
            or flags & ~1 or reserved or not 1 <= n <= _MAX_POINTS):
        raise ValueError(f"Expected SPZ v1–3, SH0–3 and 1..{_MAX_POINTS} points without extensions")
    strides = (6 if version == 1 else 9, 1, 3, 3, 4 if version == 3 else 3, 3 * degree * (degree + 2))
    if len(data) != _HEADER.size + n * sum(strides):
        raise ValueError("SPZ payload size does not match header")
    arrays = []
    offset = _HEADER.size
    for stride in strides:
        arrays.append(np.frombuffer(data, np.uint8, n * stride, offset).reshape(n, stride))
        offset += n * stride
    if version == 1:
        xyz = arrays[0].view("<f2").astype(np.float64)
    else:
        # The order is scale invariant, so leave all axes in fixed-point units.
        xyz = arrays[0].reshape(n, 3, 3).astype(np.int32) @ np.array([1, 256, 65536], np.int32)
        xyz = ((xyz ^ 0x800000) - 0x800000).astype(np.float64)
    alpha = arrays[1][:, 0]
    valid = np.flatnonzero((alpha > 0) & np.isfinite(xyz).all(axis=1))
    if not len(valid):
        raise ValueError("SPZ contains no usable splats")
    order = _progressive_order(np, xyz[valid], alpha[valid], arrays[3][valid])
    ids = valid[order[:limit]]
    out = bytearray(data[:_HEADER.size])
    struct.pack_into("<I", out, 8, len(ids))
    for attr in arrays:
        out.extend(attr[ids].tobytes())
    return (gzip.compress(bytes(out), compresslevel=6, mtime=0) if compressed else bytes(out)), n, len(ids)


def adapt_splats(index, read, references, updated, changes, limit):
    if not references:
        raise ValueError("--splat-lod requires a scene referencing an SPZ cloud")
    for name in sorted(references):
        if name not in index:
            raise ValueError(f"Missing packaged SPZ cloud: {name}")
        try:
            updated[name], before, after = progressive_spz(read(name), limit)
        except ValueError as exc:
            raise ValueError(f"{name}: {exc}") from exc
        changes.append(f"{name}: progressive SPZ LOD, {before} -> {after} points")
