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

## GPU testing status

The EGL/GLES2 renderer currently has no automated test: exercising it needs a
Wayland/EGL surface, which the unit tests do not create. It is compile- and
sanitizer-checked, and the shared rotation/overlay logic is covered through
the CPU renderer, but texture upload, tiling and UV rotation are validated
manually.

A valuable next step would be an offscreen EGL (surfaceless platform) test
that renders the GPU path into an FBO and diffs it against the CPU renderer,
plus a test-only cap on `GL_MAX_TEXTURE_SIZE` to force the tiling path.

### Manual live validation

On a running compositor:

1. Launch the GL build and confirm the window appears.
2. Capture it (e.g. `grim -o <output> -t ppm shot.ppm`) and compare colors
   with the CPU build.
3. Exercise rotation, fit/1:1 and large images (wider or taller than
   `GL_MAX_TEXTURE_SIZE`) to hit the tiling path.
4. Check stderr for fallback messages.

This was done once on Umbriel 1.1.0 for basic presentation (a 2x1 image
rendered correctly with the expected bilinear transition); rotation and tiling
remain to be checked live.
