#!/usr/bin/env python3
"""Write a tiny valid DNG so the RAW codec can be tested without a camera file.

Usage: python3 tests/fixtures/make_dng.py [output.dng]
"""
import struct
import sys
from pathlib import Path

W = H = 32

BYTE, ASCII, SHORT, LONG, RATIONAL, SRATIONAL = 1, 2, 3, 4, 5, 10


def bayer_strip():
    out = bytearray()
    for y in range(H):
        for x in range(W):
            if y % 2 == 0 and x % 2 == 0:
                v = 60000  # R
            elif y % 2 == 1 and x % 2 == 1:
                v = 5000  # B
            else:
                v = 32000  # G
            v = (v + (x * 37 + y * 53)) & 0xFFFF
            out += struct.pack("<H", v)
    return bytes(out)


def build():
    strip = bayer_strip()
    entries = []

    def add(tag, typ, count, payload):
        entries.append([tag, typ, count, payload])

    add(254, LONG, 1, struct.pack("<I", 0))
    add(256, LONG, 1, struct.pack("<I", W))
    add(257, LONG, 1, struct.pack("<I", H))
    add(258, SHORT, 1, struct.pack("<H", 16))
    add(259, SHORT, 1, struct.pack("<H", 1))
    add(262, SHORT, 1, struct.pack("<H", 32803))  # CFA
    add(271, ASCII, 5, b"Test\x00")
    add(272, ASCII, 8, b"TestCam\x00")
    add(273, LONG, 1, None)  # strip offset, filled below
    add(277, SHORT, 1, struct.pack("<H", 1))
    add(278, LONG, 1, struct.pack("<I", H))
    add(279, LONG, 1, struct.pack("<I", len(strip)))
    add(274, SHORT, 1, struct.pack("<H", 1))  # Orientation
    add(284, SHORT, 1, struct.pack("<H", 1))
    add(339, SHORT, 1, struct.pack("<H", 1))  # SampleFormat: unsigned
    add(33421, SHORT, 2, struct.pack("<HH", 2, 2))
    add(33422, BYTE, 4, bytes([0, 1, 1, 2]))  # RGGB
    add(50706, BYTE, 4, bytes([1, 4, 0, 0]))  # DNG 1.4
    add(50707, BYTE, 4, bytes([1, 1, 0, 0]))
    add(50708, ASCII, 8, b"TestCam\x00")
    add(50710, BYTE, 3, bytes([0, 1, 2]))
    add(50711, SHORT, 1, struct.pack("<H", 1))  # rectangular
    add(50714, SHORT, 1, struct.pack("<H", 0))  # black level
    add(50717, LONG, 1, struct.pack("<I", 65535))  # white level
    add(50718, LONG, 2, struct.pack("<II", 0, 0))  # DefaultCropOrigin
    add(50719, LONG, 2, struct.pack("<II", W, H))  # DefaultCropSize
    add(50720, RATIONAL, 2, struct.pack("<4I", 1, 1, 1, 1))  # DefaultScale
    asn = struct.pack("<6I", 1, 1, 1, 1, 1, 1)  # AsShotNeutral 1,1,1
    add(50728, RATIONAL, 3, asn)
    cam = struct.pack("<18i", 1, 1, 0, 1, 0, 1, 0, 1, 1, 1, 0, 1, 0, 1, 0, 1, 1, 1)
    add(50721, SRATIONAL, 9, cam)
    add(50778, SHORT, 1, struct.pack("<H", 21))  # D65
    add(50829, LONG, 4, struct.pack("<IIII", 0, 0, H, W))  # ActiveArea

    entries.sort(key=lambda e: e[0])
    ifd_size = 2 + 12 * len(entries) + 4
    data_off = 8 + ifd_size
    data = bytearray()
    for e in entries:
        if e[3] is None or len(e[3]) <= 4:
            continue
        e.append(data_off + len(data))
        data += e[3]
        if len(data) % 2:
            data += b"\x00"
    strip_off = data_off + len(data)
    for e in entries:
        if e[0] == 273:
            e[3] = struct.pack("<I", strip_off)

    out = bytearray(b"II" + struct.pack("<HI", 42, 8))
    out += struct.pack("<H", len(entries))
    for tag, typ, count, payload, *rest in entries:
        out += struct.pack("<HHI", tag, typ, count)
        if len(payload) <= 4:
            out += payload + b"\x00" * (4 - len(payload))
        else:
            out += struct.pack("<I", rest[0])
    out += struct.pack("<I", 0)
    out += data
    out += strip
    return bytes(out)


if __name__ == "__main__":
    path = sys.argv[1] if len(sys.argv) > 1 else str(Path(__file__).resolve().parent / "tiny.dng")
    with open(path, "wb") as f:
        f.write(build())
    print(f"wrote {path}")
