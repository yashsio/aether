# Aether

A minimal, fast, **Wayland-native** image viewer in C++17 — built to be small,
hermetic, and dependency-light.

Aether draws its own pixels straight into a shared-memory (`wl_shm`) buffer
using a minimal embedded rasterizer and hands that buffer to the running
Wayland compositor (no GTK/Qt, no Cairo, no Pango). Every image codec and the
font rasterizer are vendored (stb).

---

## Features

- **Formats** (decode): PNG, JPEG, BMP, TGA, GIF, HDR, PSD, PNM (PPM/PGM/PBM),
  PIC, WebP (default build), SVG (rasterized with nanosvg).
  **Animated GIF, APNG and animated WebP** are played with per-frame timing.
  **Encode** (for rotation save): PNG, JPEG, BMP, TGA, WebP (lossless).
  Rotating an SVG writes a `<name>.rotated.png` sibling rather than touching
  the vector source.
- **Navigation**: browse a folder with the arrow keys (wraps around), natural
  sort (`img2.png` before `img10.png`), or open several explicit files.
- **View**: fit-to-window and 1:1, zoom in/out, free pan by dragging,
  double-click to toggle fit. Images decode asynchronously and neighbouring
  files are prefetched into a bounded LRU cache.
- **HiDPI & fractional scaling**: honours `wl_surface` scale and
  `wp_fractional_scale_v1` + `wp_viewporter` when the compositor offers them.
- **Rotation**: rotate left/right in 90° steps, optionally saving the rotation
  back to disk losslessly and atomically.
- **Touchpad pinch-to-zoom** (anchored under your fingers), Ctrl+wheel zoom
  (anchored on the image center), and keyboard auto-repeat for navigation.
- **Metadata overlay** (toggle filename, path, size, resolution, modified time)
  and a **help overlay** listing all keybinds.
- **Drag & drop** image files onto the window, and delete the current image to
  the XDG trash with Delete/Backspace.
- **Safety**: decode and file-size limits guard against decompression bombs;
  JPEG/PNG EXIF orientation is applied on decode; rotations are saved via
  temp-file + atomic rename.
- **GPU presentation with automatic CPU fallback**: when EGL/GLES2 support is
  available at build time, the image and its mip levels are uploaded to GLES2
  textures and presented through EGL, blending the CPU-rasterized text
  overlays in a second texture. EGL/GLES2 is used by default; if the needed
  development libraries are missing the build uses the `wl_shm` CPU renderer
  instead, and if EGL initialization or a surface/context operation fails at
  runtime Aether falls back to `wl_shm` on the same frame.
- Ships a `.desktop` entry, scalable icon and image MIME associations.

---

## Requirements

- A C++17 compiler (GCC or Clang) and **CMake ≥ 3.16**
- **Wayland** client libraries:
  - `wayland-client` and `wayland-cursor` (both from the `wayland` package)
  - `wayland-scanner` + `wayland-protocols` (build time only; includes
    xdg-shell, pointer-gestures, fractional-scale and viewporter XML)
  - `libxkbcommon` (keyboard layout handling)
  - `libffi` (transitive dependency of `wayland-client`)

The application links only these (plus libwebp when enabled). Everything
above the platform layer — image decoding/encoding, mipmap generation, font
rasterization — is compiled in.

> **Note:** building from source requires a recent Wayland stack (Wayland ≥ 1.23
> and wayland-protocols providing xdg-shell v5). On older distributions, use
> the prebuilt static binary instead.

WebP is enabled by default: CMake fetches a pinned libwebp release
(v1.6.0, SHA-256 verified) and builds it statically. Pass
`-DAETHER_WEBP=OFF` to omit it, or `-DAETHER_WEBP_SYSTEM=ON` to link a
system libwebp through `pkg-config` instead (the `libwebp` + `libwebpdemux`
modules are needed; what the Nix package does). SVG support is always
compiled in via the vendored nanosvg.

The GPU path is enabled by default when CMake finds the `egl`, `glesv2` and
`wayland-egl` pkg-config modules, and needs an EGL/GLES2 driver (Mesa) at
runtime. If those modules are not installed, configuration succeeds with the
CPU `wl_shm` renderer only; pass `-DAETHER_GL=OFF` to force the CPU build.
The flake dev shell includes `libglvnd` and `mesa`, and the dynamic flake
package builds with GPU support (the static package explicitly stays
CPU-only). At runtime, if EGL initialization or a GL surface/context error
occurs, Aether prints a one-line reason and continues on `wl_shm`.

---

## Build Instructions

### On NixOS

The repo ships a flake providing the exact toolchain (GCC, CMake,
`pkg-config`, Wayland, `wayland-scanner`, `wayland-protocols`,
`libxkbcommon`, `libffi`, `libwebp`, `libglvnd`, `mesa`, `clangd`, `gdb`):

    nix develop                          # enter the dev shell
    cmake -B build                       # configure
    cmake --build build -j"$(nproc)"     # compile
    ./build/aether path/to/photo.jpg     # run


### On other distributions

Install the toolchain and Wayland development packages:

    sudo apt install build-essential cmake pkg-config \
        libwayland-dev libxkbcommon-dev libffi-dev libwebp-dev     # Debian/Ubuntu
    # GPU backend (auto-enabled when found): add libegl-dev libgles-dev libwayland-egl-backend-dev
    # or
    sudo dnf install gcc-c++ cmake pkgconf \
        wayland-devel wayland-protocols-devel libxkbcommon-devel libffi-devel \
        libwebp-devel     # Fedora
    # GPU backend (auto-enabled when found): add libglvnd-devel
    # or
    sudo pacman -S base-devel cmake pkgconf \
        wayland wayland-protocols libxkbcommon libffi libwebp  # Arch
    # GPU backend (auto-enabled when found): add libglvnd mesa

Then:

    cmake -B build                    # add -DAETHER_GL=OFF to force CPU rendering
    cmake --build build -j"$(nproc)"
    ./build/aether path/to/photo.jpg

Optionally install the binary, desktop entry, icon and MIME associations:

    cmake --install build --prefix ~/.local

You can also drag an image file onto a running window.

### Tests

    ctest --test-dir build --output-on-failure

`tests/test_ops.cpp` covers the non-platform logic: image rotation, mip
generation, codec round-trips, animated GIF/APNG/WebP decoding, natural sort,
saved-file round-trips, EXIF orientation, trash moves and the renderer's
opacity/partial-redraw invariants. `tests/test_app.cpp` drives the app state
machine through a fake host (navigation, modifiers, double-click proximity,
zoom/pan, SVG re-rasterization, async load/cache). CI runs both suites under
AddressSanitizer and UndefinedBehaviorSanitizer on every push and PR.

---

## Usage

    aether [options] <image> [image...]

    -h, --help     show help and exit
    -V, --version  print version and exit
    --             stop option parsing

With one image, Aether opens it inside its containing folder so the arrow keys
navigate the other images there (natural sort, wrapping). With several paths
they form the navigation list directly. Files can also be dropped onto the
running window.

Keybinds:

- `F` / double-click: toggle fit and 1:1
- `0` / `1` (also numpad): reset to 1:1
- `+`/`-` (also numpad): zoom in/out
- Arrow keys, `Space`, `PageUp`/`PageDown`: navigate (wraps)
- `Delete` / `Backspace`: move the current image to the XDG trash
- `Ctrl+M` / `M`: toggle metadata
- `Ctrl+R` / `Ctrl+L`: rotate right/left in 90° steps
- `Ctrl+S`: save the rotation to disk
- `?` / `/`: toggle the help overlay
- `F11`: toggle fullscreen
- `Q` or `Esc`: quit (`Esc` first closes the help overlay)

Just press the `?` key or `/` for the help overlay at runtime.

### SVG notes

SVG is rasterized with nanosvg at its natural size (capped at 4096 px on the
long edge) and re-rasterized from the retained vector source when you zoom in
so lines and shapes stay crisp up to that cap. nanosvg covers shapes, paths,
transforms, gradients and clip paths, but not text, filters, CSS selectors or
external references. Because there is no SVG encoder, `Ctrl+S` after rotating
an SVG writes `photo.rotated.png` next to `photo.svg` and leaves the original
untouched.

---

## License

Third-party code under `third_party/stb/` is public domain (see the headers),
and `third_party/nanosvg/` is zlib-licensed (see its headers).
The rest of the project is licensed under [GPL-3.0](LICENSE)
