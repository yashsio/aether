## [Unreleased]

Nothing yet.

## [1.0.1] - 2026-12-23

### Fixed

- Hardened Wayland output hotplug handling, drag-and-drop teardown and URI
  parsing, compositor keymap handling, buffer size clamping, cursor sizing, and
  GL texture reuse.
- Hardened image decoders and error paths against malformed files, allocation
  failures, and C-boundary exceptions; added WebP and streamed animation EXIF
  orientation handling and TIFF orientation support.
- Preserved animated and multi-page images when saving a rotation, rejected
  stale rotation saves during navigation, and hardened trash directory checks
  and no-replace moves.
- Preserved ownership and extended attributes on atomic saves, supported
  target names near `NAME_MAX`, corrected scroll documentation, and fixed
  hard-wrapped text layout.

## [1.0.0] - 2026-12-21

First stable release. Aether is a minimal, hermetic Wayland-native
image viewer with a CPU `wl_shm` renderer and an optional EGL/GLES2 backend.

### Added

- Wayland-native viewer with a `wl_shm` CPU renderer and an optional
  EGL/GLES2 renderer that falls back to `wl_shm` at runtime.
- Built-in codecs via stb/nanosvg plus in-house GIF/APNG handling: PNG, JPEG,
  BMP, TGA, GIF, HDR, PSD, PNM, PIC and SVG work without optional libraries.
- Optional system codecs: libpng, libjpeg-turbo, libtiff, libheif
  (HEIF/AVIF), libjxl (JPEG XL), librsvg, libwebp and libraw (camera RAW).
- Streaming animation playback for GIF, APNG, WebP, HEIF and JPEG XL, keeping
  one frame in memory.
- Color management: embedded ICC profiles in JPEG, PNG, WebP and HEIF/AVIF
  are converted to sRGB with lcms2 when available.
- EXIF orientation, fit/1:1, zoom, pan, rotate with atomic save,
  XDG trash deletes, folder navigation, drag and drop, and metadata/help
  overlays.
- Integer and fractional scaling (`wp_fractional_scale_v1`), pinch-to-zoom
  and key repeat.
- Safety limits for file size, dimensions, frames and pixels, a bounded LRU
  cache, and recoverable allocation-failure handling.
- Nix flake with `packages.default`, `packages.static`, an overlay, apps, a
  dev shell, and NixOS/Home Manager modules (`programs.aether.enable`).
- CMake install rules for the binary, desktop entry and icon.
- Tests for image operations, the app state machine and the offscreen GPU
  renderer, plus ASan/UBSan builds, a codec-less baseline build matrix,
  clang-tidy, valgrind, libFuzzer targets and a hot-path benchmark.
- CI covering the full and baseline builds, analysis, flake evaluation, a
  libFuzzer smoke run and an aarch64 Release build, with a cached Nix store.
- Tag-driven release workflow producing reproducible static musl tarballs for
  x86_64 and aarch64 with the desktop file, icon, SHA-256 checksums,
  CycloneDX SBOMs, signed build provenance attestations, a clean-container
  smoke test and prerelease detection.
- Hand-written Keep a Changelog release notes embedded in each GitHub release,
  with tag, `VERSION` and changelog validation in CI.
- `-w`/`--window` opens a window without images (the desktop entry uses it),
  showing the help overlay and accepting drag and drop.

### Changed

- GPU presentation is the default when EGL/GLES2 is available; the CPU
  renderer is the build-time and runtime fallback.
- The CPU mip chain is built once and reused, mip levels are selected without
  magnification, and rotated views use tiled rendering.
- The project version is read from the top-level `VERSION` file, shared by
  CMake, the Nix package and the release workflow.
- Release notes list the contributors (commit authors and co-authors) since
  the previous stable tag.
- Rotation saves are documented as atomic rather than lossless: JPEG is
  re-encoded at high quality, while PNG, WebP, TIFF, BMP and TGA are written
  without loss.

### Fixed

- clang-tidy now runs with the Nix compiler wrapper's include paths and
  generated Wayland headers, so static analysis actually parses the project
  and fails on compiler errors instead of silently checking nothing.
- clang-tidy `bugprone-infinite-loop` false positives on the libjpeg scanline
  loops and the natural-sort zero skipping are suppressed with comments that
  explain why the loops make progress.
- 16-bit PNGs are read as raw samples instead of being implicitly
  sRGB-encoded, fixing washed-out colors.
- Hardened libraw output bounds and an error-path leak, JPEG/JPEG XL/ICC
  error handling, and 32-bit `wl_shm` field overflow checks.
- APNG frames are validated against a fixed canvas with overflow-safe
  rectangles, preventing out-of-bounds writes from crafted files.
- `Ctrl+S` no longer replaces animated images or multi-page TIFFs with a
  single rotated frame; it writes `<name>.rotated.png` and keeps the
  original.
- `F` toggles between fit and 1:1 instead of always fitting.
- Resizing the window clamps the pan offsets when not in fit mode.
- Multi-output and fractional HiDPI scale changes update the buffer scale
  correctly.
- UTF-8 text is decoded correctly for codepoints that set the payload bits
  above the first byte's low bits.
- Passing a directory opens its first image instead of the parent directory.
- Saving a rotation through a symlink updates the target instead of replacing
  the link.
- File reads open the path once and reject non-regular files, so a FIFO
  cannot block the viewer, and allocation failures are reported instead of
  thrown.
- HEIF and JPEG XL animation dimensions are validated before integer casts
  or output-buffer sizing.
- EXIF orientation failures are handled inside the decoder's error path
  instead of escaping as exceptions.

### Security

- Decoder inputs are bounded before allocation, and the decode paths are
  exercised by sanitizers, static analysis, valgrind and libFuzzer.

[Unreleased]: https://github.com/yashsio/aether/compare/v1.0.1...HEAD
[1.0.1]: https://github.com/yashsio/aether/releases/tag/v1.0.1
[1.0.0]: https://github.com/yashsio/aether/releases/tag/v1.0.0
