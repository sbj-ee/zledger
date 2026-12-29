#!/usr/bin/env python3
"""Regenerate committed raster icons from the SVG artwork (requires rsvg-convert).

Building zledger does not need these tools: the generated PNGs and ICNS are
committed. ICNS is a simple big-endian container of PNG images.
"""
from pathlib import Path
import struct
import subprocess

ROOT = Path(__file__).resolve().parent.parent
ICONS = ROOT / "assets" / "icons"
SIZES = [16, 24, 32, 48, 64, 128, 256, 512]


def source(size):
    return ICONS / {16: "zledger-small.svg", 24: "zledger-24.svg",
                    32: "zledger-32.svg"}.get(size, "zledger.svg")


def render(size):
    return subprocess.check_output([
        "rsvg-convert", "-w", str(size), "-h", str(size), str(source(size))
    ])


def main():
    pngs = {}
    for size in SIZES:
        pngs[size] = render(size)
        (ICONS / f"zledger-{size}.png").write_bytes(pngs[size])
    pngs[64] = pngs[64]
    pngs[1024] = render(1024)

    # macOS icon types: 16, 32, 128, 256, 512 and their Retina variants.
    entries = [
        (b"icp4", 16), (b"icp5", 32), (b"icp6", 64),
        (b"ic07", 128), (b"ic08", 256), (b"ic09", 512),
        (b"ic10", 1024), (b"ic11", 32), (b"ic12", 64),
        (b"ic13", 256), (b"ic14", 512),
    ]
    chunks = b"".join(kind + struct.pack(">I", len(pngs[size]) + 8) + pngs[size]
                      for kind, size in entries)
    (ICONS / "zledger.icns").write_bytes(
        b"icns" + struct.pack(">I", len(chunks) + 8) + chunks)


if __name__ == "__main__":
    main()
