#!/usr/bin/env python3
"""Headless 3D/4D Gaussian Splatting (.ply folder or single .ply) -> H.264 MP4 wrapper
for Genesis-Render (`genesis_render_gsplat`).

Usage:
    python3 tools/render_gsplat_video.py --input output/camel/gaussians --azimuth -90
"""

import argparse
import os
import struct
import subprocess
import tempfile
import time

import imageio.v2 as imageio
import numpy as np

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_GSPLAT_BIN = os.environ.get(
    "GENESIS_RENDER_GSPLAT_BIN",
    os.path.join(REPO_ROOT, "build", "bin", "genesis_render_gsplat"),
)


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("--input", required=True, help="Folder of frame .ply files or single .ply")
    parser.add_argument(
        "--output", help="Output MP4 path (default: render_genesis.mp4 next to --input)"
    )
    parser.add_argument("--azimuth", type=float, default=0.0, help="Degrees around +Y (0: front +Z)")
    parser.add_argument("--elevation", type=float, default=10.0, help="Degrees above horizon")
    parser.add_argument("--size", type=int, default=512, help="Square output resolution")
    parser.add_argument("--fps", type=float, default=24.0, help="Playback FPS (default: 24)")
    parser.add_argument("--ssaa", type=int, default=1, choices=(1, 2, 4), help="Supersampling factor")
    parser.add_argument("--eps2d", type=float, default=0.3, help="EWA 2D covariance low-pass filter")
    parser.add_argument(
        "--backend",
        choices=("vulkan", "gl", "metal", "webgpu"),
        default=None,
        help="RHI backend override (default: Metal on macOS, Vulkan on Linux)",
    )
    parser.add_argument(
        "--genesis-bin",
        default=DEFAULT_GSPLAT_BIN,
        help="Path to genesis_render_gsplat binary",
    )
    parser.add_argument("--verbose", action="store_true", help="Show full engine logs")
    return parser


def main() -> None:
    args = _parser().parse_args()
    input_path = os.path.abspath(args.input)
    output_path = os.path.abspath(
        args.output or os.path.join(os.path.dirname(input_path), "render_genesis.mp4")
    )
    os.makedirs(os.path.dirname(output_path), exist_ok=True)

    if not os.path.isfile(args.genesis_bin):
        raise FileNotFoundError(f"genesis_render_gsplat binary not found at {args.genesis_bin}")

    t0 = time.perf_counter()
    with tempfile.TemporaryDirectory() as tmpdir:
        raw_path = os.path.join(tmpdir, "frames.rgb")
        cmd = [
            args.genesis_bin,
            "--input", input_path,
            "--raw-out", raw_path,
            "--azimuth", str(args.azimuth),
            "--elevation", str(args.elevation),
            "--size", str(args.size),
            "--fps", str(args.fps),
            "--ssaa", str(args.ssaa),
            "--eps2d", str(args.eps2d),
        ]
        if args.backend is not None:
            cmd.extend(["--backend", args.backend])
        if args.verbose:
            cmd.append("--verbose")

        subprocess.run(cmd, check=True)

        with open(raw_path, "rb") as f:
            header = f.read(16)
            width, height, num_frames, fps = struct.unpack("<IIIf", header)
            frame_bytes = width * height * 3
            writer = imageio.get_writer(
                output_path,
                fps=fps,
                codec="libx264",
                quality=8,
                pixelformat="yuv420p",
                macro_block_size=1,
            )
            try:
                for _ in range(num_frames):
                    buf = f.read(frame_bytes)
                    if len(buf) != frame_bytes:
                        raise RuntimeError("Truncated raw frame stream from genesis_render_gsplat")
                    frame = np.frombuffer(buf, dtype=np.uint8).reshape((height, width, 3))
                    writer.append_data(frame)
            finally:
                writer.close()

    elapsed = time.perf_counter() - t0
    print(f"Wrote {output_path} ({num_frames} frames at {fps:.3g} fps in {elapsed:.2f} s)")


if __name__ == "__main__":
    main()
