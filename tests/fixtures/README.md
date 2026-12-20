# Test fixtures

Binary fixtures used by the optional-codec tests in `tests/test_ops.cpp`.
They are tiny and only need regenerating if a codec library changes its
output format.

| File | Description | Generated with |
| --- | --- | --- |
| `tiny.dng` | 32x32 RGGB DNG that exercises the libraw adapter | `python3 make_dng.py` |
| `png16.png` | 2x2 16-bit RGB PNG with known samples; checks raw high-byte reduction without implicit gamma | `python3 make_png16.py` |
| `anim.heic` | 2-frame HEIC image sequence (4x4 red/blue frames; libheif pads the sequence canvas to 64x64, 100 ms per frame) | `magick -size 4x4 xc:red frame-0001.png`, `magick -size 4x4 xc:blue frame-0002.png`, `heif-enc -S --duration 10 --timebase 100 frame-0001.png -o anim.heic` |
| `anim.jxl` | 2-frame 8x8 animated JPEG XL (red then blue, 100 ms per frame) | compile `make_jxl_anim.cpp` against libjxl and run it (see the file header) |

`heif-enc` pulls in the numbered sibling images when given `-S` and
`frame-0001.png`. `cjxl` cannot encode animations, hence the small C++
generator for the JXL fixture.
