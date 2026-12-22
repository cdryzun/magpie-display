#!/usr/bin/env python3
"""Convert preview PPM frames (and sheet.ppm) in a directory to PNG in-place."""

from __future__ import annotations

import argparse
from pathlib import Path
import sys


def parse_args(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Convert *.ppm preview frames in a directory to *.png in-place."
    )
    parser.add_argument(
        "frame_dir",
        type=Path,
        help="Directory containing rendered .ppm files",
    )
    return parser.parse_args(argv)


def convert_directory(frame_dir: Path) -> int:
    try:
        from PIL import Image
    except ImportError as exc:
        sys.stderr.write(
            f"Pillow is required to convert PPM frames to PNG ({exc}).\n"
            "Install it with: python3 -m pip install Pillow\n"
        )
        return 2

    if not frame_dir.is_dir():
        sys.stderr.write(f"error: directory does not exist: {frame_dir}\n")
        return 1

    ppm_files = sorted(p for p in frame_dir.glob("*.ppm") if p.is_file())
    if not ppm_files:
        sys.stderr.write(f"error: no .ppm files found in {frame_dir}\n")
        return 1

    for ppm_path in ppm_files:
        png_path = ppm_path.with_suffix(".png")
        tmp_path = ppm_path.with_suffix(".png.tmp")
        with Image.open(ppm_path) as image:
            image.load()
            image.save(tmp_path, format="PNG", optimize=True)
        tmp_path.replace(png_path)
        ppm_path.unlink()

    print(f"converted {len(ppm_files)} PPM frame(s) in {frame_dir}")
    return 0


def main(argv: list[str] | None = None) -> int:
    args = parse_args(sys.argv[1:] if argv is None else argv)
    return convert_directory(args.frame_dir)


if __name__ == "__main__":
    raise SystemExit(main())
