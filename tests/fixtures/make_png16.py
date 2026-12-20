#!/usr/bin/env python3
"""Generate tests/fixtures/png16.png: a 2x2 16-bit RGB PNG with known samples.

Used to check that 16-bit PNGs are reduced to 8 bits without implicit gamma
conversion (libpng's simplified 8-bit read path sRGB-encodes 16-bit input).
"""

import struct
import zlib
from pathlib import Path

OUT = Path(__file__).resolve().parent / "png16.png"

PIXELS = [
    [(0x1234, 0x5678, 0x9ABC), (0xFFFF, 0x8000, 0x0102)],
    [(0x00FF, 0xFF00, 0x8001), (0x1111, 0x2222, 0x3333)],
]


def chunk(tag: bytes, data: bytes) -> bytes:
    return (
        struct.pack(">I", len(data))
        + tag
        + data
        + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    )


def main() -> None:
    h = len(PIXELS)
    w = len(PIXELS[0])
    raw = b"".join(
        b"\x00" + b"".join(struct.pack(">HHH", *p) for p in row) for row in PIXELS
    )
    ihdr = struct.pack(">IIBBBBB", w, h, 16, 2, 0, 0, 0)
    data = (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", ihdr)
        + chunk(b"IDAT", zlib.compress(raw))
        + chunk(b"IEND", b"")
    )
    OUT.write_bytes(data)
    print(f"wrote {OUT} ({len(data)} bytes)")


if __name__ == "__main__":
    main()
