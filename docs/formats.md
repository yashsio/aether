# Format support

Aether has two codec tiers:

1. **Baseline codecs**, always compiled in from vendored sources
   (`third_party/stb`, `third_party/nanosvg`) plus Aether's own GIF/APNG
   animation decoders. Common images always work offline.
2. **Optional system codecs**, detected at configure time through
   `pkg-config`. A missing library only removes that format; configuration
   still succeeds and prints the status of every backend.

System adapters register *before* the baseline codecs, so when both can
decode a format the system library is preferred. The baseline remains as a
fallback.

## Baseline (always available)

| Codec | Extensions | Decode | Encode | Animation |
| --- | --- | --- | --- | --- |
| PNG (stb) | `png` | yes | yes | APNG, streaming |
| JPEG (stb) | `jpg`, `jpeg`, `jpe` | yes | yes | - |
| BMP | `bmp` | yes | yes | - |
| TGA | `tga` | yes | yes | - |
| GIF | `gif` | yes (stb) | - | animated, streaming (in-house decoder) |
| HDR | `hdr` | yes | - | - |
| PSD | `psd` | yes | - | - |
| PNM | `pnm`, `ppm`, `pgm`, `pbm` | yes | - | - |
| PIC | `pic` | yes | - | - |
| SVG (nanosvg) | `svg` | yes | - | - |

## Optional system codecs

| Library | CMake option | Compile macro | Extensions | Decode | Encode | Animation |
| --- | --- | --- | --- | --- | --- | --- |
| libpng | `AETHER_PNG` | `AETHER_LIBPNG` | `png` | yes, preferred | yes | APNG |
| libjpeg-turbo | `AETHER_JPEG` | `AETHER_LIBJPEG` | `jpg`, `jpeg`, `jpe` | yes, preferred | yes | - |
| libraw | `AETHER_RAW` | `AETHER_RAW` | `dng`, `cr2`, `cr3`, `nef`, `arw`, `raf`, `rw2`, `orf`, `pef`, ... | yes | - | - |
| libtiff | `AETHER_TIFF` | `AETHER_TIFF` | `tif`, `tiff` | yes | yes | - |
| libheif | `AETHER_HEIF` | `AETHER_HEIF` | `heic`, `heif`, `avif` | yes | - | image sequences |
| libjxl | `AETHER_JXL` | `AETHER_JXL` | `jxl` | yes | - | animation |
| librsvg | `AETHER_RSVG` | `AETHER_RSVG` | `svg` | yes, preferred | - | - |
| libwebp | `AETHER_WEBP` | `AETHER_WEBP` | `webp` | yes | yes (lossless) | animated, streaming |

Notes:

- All optional codecs default to `ON` (WebP included); each is used only if
  its pkg-config modules are found.
- WebP has no baseline implementation. Without libwebp, WebP files are simply
  not opened. `AETHER_WEBP_FETCH=ON` downloads a pinned libwebp 1.6.0 at
  configure time when no system copy exists.
- SVG always works: librsvg is used when present, and documents it rejects
  fall back to nanosvg.
- libheif handles HEIC/HEIF stills and AVIF, and streams HEIF image sequences
  (animated HEIC/AVIF). libjxl streams JPEG XL animations. The still decoder
  keeps the first frame; the animation source yields all of them.
- libraw handles camera RAW, including TIFF-based containers (DNG, CR2, NEF,
  ARW, ...). It is registered before libtiff and only claims TIFF headers that
  carry RAW-specific markers (DNGVersion, CFA tags, SubIFDs or CR2), so
  ordinary TIFFs go straight to libtiff. RAW has no encoder, so saving a
  rotation of a RAW file fails cleanly.
- TIFF dimensions are checked before allocating the raster, and the
  Orientation tag is applied after decoding.

## Encoders

Used by rotation save (`Ctrl+S`) and by `save_image()`:

- Always: PNG, JPEG, BMP, TGA.
- With libwebp: WebP (lossless).
- With libtiff: TIFF.
- SVG has no encoder (a PNG sibling is written instead).
- GIF, HDR, PSD, PNM, PIC, HEIF and JXL have no encoder, so saving a rotation
  of those formats fails with a status message while leaving the original
  untouched.

## Animation

Animated containers are decoded through the streaming `AnimationSource`
interface (`src/image/animation.hpp`):

- GIF: in-house decoder and compositor.
- APNG: in-house decoder over the PNG chunks.
- Animated WebP: libwebp demux (optional).
- HEIF image sequences: libheif track API (optional).
- JPEG XL animations: libjxl frame events (optional).

HEIF sequences and JPEG XL animations do not expose a frame count in their
headers, so `frame_count()` returns 0 for them; the player treats that as
"animated" and keeps decoding until the source reports the end. The cumulative
pixel budget still applies.

The loader keeps frame 0 in `LoadedImage::still` and opens the streaming decoder
for the remaining frames. Frames are decoded on demand as the animation timer
fires, so a long animation never materializes every frame in memory. The
encoded bytes stay alive for the lifetime of the source (`anim_data`).

## Color management

Embedded ICC profiles are converted to sRGB before display when Aether is built
with lcms2 (`AETHER_COLOR`, on by default). Profiles are extracted from:

| Container | Where the profile lives |
| --- | --- |
| JPEG | `APP2` segments with the `ICC_PROFILE` identifier (multi-segment profiles are reassembled) |
| PNG | `iCCP` chunk (requires zlib) |
| WebP | `ICCP` RIFF chunk |
| HEIF/AVIF | `colr` box of type `prof`/`rICC` in the item properties |

The conversion preserves alpha, applies to streamed animation frames as well,
and is best-effort: an invalid or unsupported profile leaves the decoded pixels
unchanged rather than failing the image. Colorspace hints that only exist in
EXIF (for example an Adobe RGB JPEG without an embedded profile) are not
guessed.

Aether converts to sRGB and lets the compositor treat the buffer as sRGB; it
does not negotiate an output color space through `wp_color_manager_v1`.

## EXIF orientation

JPEG, PNG and WebP (EXIF chunk) stills read the EXIF orientation and apply it
so pixels are upright before display. TIFF uses its Orientation tag. Streamed
APNG and animated WebP frames apply the same still-image orientation to both
the first frame and all subsequent frames. See
[limits-and-safety.md](limits-and-safety.md).

## Adding a codec

1. Write `register_<fmt>_codec(std::vector<Codec>&)` in its own translation
   unit.
2. Call it from `codecs()` in `src/image/codecs.cpp`, optionally behind a
   CMake option (see `aether_add_optional_codec` in `CMakeLists.txt`).
3. Implement decode, encode and/or an `open_animation` factory as needed by
   filling the `Codec` struct.
