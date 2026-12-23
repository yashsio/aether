# Limits and safety

Aether treats every input file as untrusted. The safety policy lives in Aether
itself (in the loader and codec registry), not in the optional adapters, so it
applies no matter which codec library decoded the file.

## Decode limits

From `src/image/limits.hpp`:

| Constant | Value | Meaning |
| --- | --- | --- |
| `kMaxFileBytes` | 256 MiB | Largest file read into memory |
| `kMaxImageSide` | 32768 px | Maximum width or height |
| `kMaxImagePixels` | 100,000,000 | Maximum pixel count (~400 MB RGBA) |
| `kMaxAnimFrames` | 1000 | Maximum frames in an animation |
| `kMaxAnimPixels` | 100,000,000 | Pixel budget summed over animation frames |

`check_dimensions(w, h, max_pixels, &reason, label)` rejects non-positive
dimensions, sides above `kMaxImageSide`, and `w * h` above the pixel budget
before any raster allocation. It is called by every decoder: stb, libpng,
libjpeg, libtiff, libheif, libjxl, libwebp, SVG rasterizers and the animation
sources.

File size is checked by `read_file()` before reading, and the loader rejects
directories and other non-regular files.

## EXIF orientation

JPEG, PNG and WebP (EXIF chunk) decoding reads EXIF orientation and applies
it (`orient_image`) so the displayed pixels are upright; TIFF applies its
Orientation tag the same way. Streamed APNG and animated WebP frames apply
the same transform to every frame, including the first. Values outside 2..8
are treated as 1.

## Allocation failures

Every decoder catches `std::bad_alloc` (and usually `std::length_error`) and
turns it into a normal error string instead of terminating. The loader and the
worker threads also catch around `load_image_file()`, so a pathological file
can at worst fail to open.

## Atomic saves

`save_image()` (`src/image/ops.cpp`) never writes into the original file:

1. Chooses the encoder by extension; refuses if there is none.
2. If the target exists, requires it to be a regular file and preserves its
   mode, best-effort ownership and extended attributes (refuses directories,
   FIFOs, devices).
3. Writes to a unique sibling temp file (`O_EXCL`) whose name is truncated to
   fit `NAME_MAX`, `fsync`s it, and renames it over the target.
4. Best-effort `fsync` of the directory so the rename survives a power loss.

A failed encode or write unlinks the temp file and leaves the original intact.

## Cache and memory

- The decoded-image cache is capped at 256 MiB (LRU by byte accounting).
- Animations stream one frame at a time instead of materializing all frames.
- Encoded animation bytes are retained once per cached animation because the
  streaming source reads from them.
- SVG rasters are capped at 4096 px on the long edge.

## Recoverable deletion

`Delete`/`Backspace` moves the file to the XDG trash (`move_to_trash()`), never
unlinks it. Trash directories must be real directories owned by the current
user with private permissions; the payload move cannot replace an existing
entry (`renameat2(RENAME_NOREPLACE)` or link-then-unlink).

## Testing

Limits, EXIF orientation, truncation handling, oversized TIFF IFDs and
animation pixel caps are covered by `tests/test_ops.cpp`; see
[testing.md](testing.md).
