#!/usr/bin/env python3
"""Encode a 2D LDR material texture offline with the Basis Universal CLI."""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--encoder", default="basisu", help="Path to basisu (tested with v1_60)")
    parser.add_argument("--codec", choices=("etc1s", "uastc"), default="uastc")
    parser.add_argument("--linear", action="store_true", help="Linear data map instead of sRGB color")
    args = parser.parse_args()
    encoder = shutil.which(args.encoder)
    if not encoder:
        parser.error("Install basisu or pass --encoder /path/to/basisu")
    if not args.input.is_file() or args.input.suffix.lower() not in (".png", ".jpg", ".jpeg", ".tga"):
        parser.error("Expected a PNG, JPEG or TGA source")
    if args.output.suffix.lower() != ".ktx2":
        parser.error("Output must end in .ktx2")
    flags = ["-q", "255"] if args.codec == "etc1s" else ["-uastc", "-uastc_level", "2"]
    if args.linear:
        flags += ["-linear"]
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp:
        dest = Path(tmp) / "texture.ktx2"
        subprocess.run([encoder, "-file", str(args.input.resolve()), "-ktx2", "-mipmap",
                        *flags, "-output_file", str(dest.resolve())], check=True)
        dest.replace(args.output)


if __name__ == "__main__":
    main()
