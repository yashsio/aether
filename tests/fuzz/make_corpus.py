#!/usr/bin/env python3
"""Generate the seed corpus for the decoder fuzz targets.

The seeds are tiny, valid files for the always-built codecs so libFuzzer
starts from structurally meaningful inputs. Run from anywhere:

    python3 tests/fuzz/make_corpus.py
"""

import struct
import zlib
from pathlib import Path

OUT = Path(__file__).resolve().parent / "corpus"


def png_chunk(tag: bytes, data: bytes) -> bytes:
    return (
        struct.pack(">I", len(data))
        + tag
        + data
        + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    )


def png_2x2() -> bytes:
    w = h = 2
    raw = b"".join(
        b"\x00" + bytes([255, 0, 0, 255, 0, 255, 0, 255]) for _ in range(h)
    )
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    return (
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", ihdr)
        + png_chunk(b"IDAT", zlib.compress(raw))
        + png_chunk(b"IEND", b"")
    )


def apng_2_frames() -> bytes:
    w = h = 1
    raw = b"\x00\xff\x00\x00\xff"

    def fctl(seq: int) -> bytes:
        return struct.pack(">IIIIIHHBB", seq, w, h, 0, 0, 1, 10, 0, 0)

    return (
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
        + png_chunk(b"acTL", struct.pack(">II", 2, 0))
        + png_chunk(b"fcTL", fctl(0))
        + png_chunk(b"IDAT", zlib.compress(raw))
        + png_chunk(b"fcTL", fctl(1))
        + png_chunk(b"fdAT", struct.pack(">I", 2) + zlib.compress(raw))
        + png_chunk(b"IEND", b"")
    )


def gif_2_frames() -> bytes:
    header = b"GIF89a" + struct.pack("<HHBBB", 1, 1, 0xF0, 0, 0)
    gct = bytes([255, 0, 0, 0, 0, 255])
    netscape = (
        b"\x21\xff\x0bNETSCAPE2.0" + b"\x03\x01\x00\x00" + b"\x00"
    )

    def frame(index: int) -> bytes:
        # LZW with min code size 2: clear(4), pixel(index), end(5).
        codes = [4, index, 5]
        bits = 0
        nbits = 0
        out = bytearray()
        for code in codes:
            bits |= code << nbits
            nbits += 3
            while nbits >= 8:
                out.append(bits & 0xFF)
                bits >>= 8
                nbits -= 8
        if nbits:
            out.append(bits & 0xFF)
        lzw = bytes([2, len(out)]) + bytes(out) + b"\x00"
        gce = b"\x21\xf9\x04\x04\x0a\x00\x00\x00"
        desc = b"\x2c\x00\x00\x00\x00\x01\x00\x01\x00\x00"
        return gce + desc + lzw

    return header + gct + netscape + frame(0) + frame(1) + b"\x3b"


def bmp_2x2() -> bytes:
    w = h = 2
    row = bytes([0, 0, 255, 0, 255, 0]) + b"\x00\x00"  # BGR, padded to 4
    pixels = row * h
    file_header = b"BM" + struct.pack("<IHHI", 54 + len(pixels), 0, 0, 54)
    dib = struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, len(pixels), 2835, 2835, 0, 0)
    return file_header + dib + pixels


def tga_2x2() -> bytes:
    header = struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, 2, 2, 32, 0x28)
    pixels = bytes(
        [
            0, 0, 255, 255, 0, 255, 0, 255,
            255, 0, 0, 255, 0, 0, 0, 255,
        ]
    )
    return header + pixels


def svg_simple() -> bytes:
    return (
        b'<svg xmlns="http://www.w3.org/2000/svg" width="8" height="8">'
        b'<rect width="8" height="8" fill="#ff0000"/>'
        b'<circle cx="4" cy="4" r="2" fill="#00ff00"/></svg>'
    )


def main() -> None:
    OUT.mkdir(parents=True, exist_ok=True)
    seeds = {
        "png_2x2.png": png_2x2(),
        "apng_2_frames.png": apng_2_frames(),
        "gif_2_frames.gif": gif_2_frames(),
        "bmp_2x2.bmp": bmp_2x2(),
        "tga_2x2.tga": tga_2x2(),
        "svg_simple.svg": svg_simple(),
    }
    for name, data in seeds.items():
        path = OUT / name
        path.write_bytes(data)
        print(f"wrote {path} ({len(data)} bytes)")


if __name__ == "__main__":
    main()
