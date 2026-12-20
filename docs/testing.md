# Testing

## Suites

Both suites are plain C++ executables registered with CTest.

```sh
ctest --test-dir build --output-on-failure
```

### `tests/test_ops.cpp` (pure logic)

- Rotation, mip generation, EXIF orientation.
- Codec round-trips and saved-file behavior.
- Animated GIF/APNG/WebP decoding plus the streaming `AnimationSource`
  interface (frame counts, restart, pixel caps).
- Optional system codecs when compiled in: TIFF round-trip and oversized-IFD
  rejection, embedded HEIC and JXL fixtures, librsvg CSS styling and
  straight-alpha output.
- File reading limits, decode limits and truncated-input handling.
- Trash moves.
- Renderer invariants: every output pixel is opaque, partial redraw behavior,
  overlay CPU/GPU equivalence, and rotated presentation at 1:1 and at scaled
  offsets compared against pre-rotated reference rendering.

### `tests/test_app.cpp` (state machine)

Drives `App` through a `FakeHost`:

- Async load and compose.
- Navigation keys and modifiers.
- Double-click proximity and zoom.
- SVG re-rasterization.
- Streaming animation playback.
- Rotation keys (`Ctrl+R` / `Ctrl+L`) including fit-mode re-layout.
- Cached reload and path-prefix handling.

Fixtures are written into a per-process temporary directory so parallel CTest
runs cannot collide.

## Sanitizers

CI and local validation run both suites under:

```sh
-DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
-DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"

ASAN_OPTIONS=detect_leaks=1 \
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
  ctest --test-dir build-asan --output-on-failure
```

Leak detection is enabled; third-party library allocations are expected to be
clean.

## Local build matrix

Recommended before releasing a change:

| Configuration | Optional codecs | GPU | Sanitizers |
| --- | --- | --- | --- |
| Full, GL on | all | on | no |
| Full, GL off | all | off | no |
| Baseline | none | off | no |
| Full, GL on | all | on | ASan + UBSan |
| Baseline | none | off | ASan + UBSan |
| Nix package | flake defaults | dynamic: on, static: off | - |

The matrix is run through `nix develop` so every optional library is present
for the full configurations.

## CI

`.github/workflows/ci.yml` has two jobs, both in `nix develop`:

1. **Sanitizers, full**: system codecs plus the GPU backend compiled in, with
   ASan + UBSan.
2. **Baseline**: all optional codecs and the GPU backend disabled, also with
   ASan + UBSan, guaranteeing the hermetic configuration still builds.

## GPU renderer tests

`tests/test_gl.cpp` (target `aether_gl_tests`, CTest name `gl`) exercises the
real EGL/GLES2 renderer offscreen, without a compositor:

- `GlRenderer` is constructed in pbuffer mode (surfaceless EGL platform when
  available) and the pixels are read back with `glReadPixels`.
- The GPU output is compared against the CPU renderer for rotations 0-3 at
  2x, an exact 1:1 copy, mip-selected minification (0.4x), rotated
  minification, a partially offscreen negative origin, and repeated frames
  that hit the texture cache.
- The suite runs twice: once with `GL_MAX_TEXTURE_SIZE` capped at 8 so the
  20x12 source splits into bordered 6x6 tiles (the tiling path), and once with
  the driver's real limit (the single-texture path).
- It skips (passes) if EGL/GLES2 cannot be initialized, so a machine without a
  GPU driver does not fail. The target exists only when the GL backend is
  built.

Image origins are integers on purpose: the CPU renderer also paints partially
covered boundary pixels (with clamped sampling) while GL rasterization clips
them, so fractional origins would compare different edge policies rather than
sampling. Colors are compared channel-wise with a small tolerance for
fixed-point filter-weight differences.

This test caught a real bug: mip-level tile coordinates were scaled by the
base-image step, drawing selected mip levels too small.

### Manual live validation

On a running compositor:

1. Launch the GL build and confirm the window appears.
2. Capture it (e.g. `grim -o <output> -t ppm shot.ppm`) and compare colors
   with the CPU build.
3. Exercise rotation, fit/1:1 and large images (wider or taller than
   `GL_MAX_TEXTURE_SIZE`) to hit the tiling path.
4. Check stderr for fallback messages.

This was done on Umbriel 1.1.0 for basic presentation (a 2x1 image rendered
correctly with the expected bilinear transition). Rotation and tiling are
covered by the offscreen test above; live presentation of rotated and very
large images remains a useful manual check.
