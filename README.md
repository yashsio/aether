<p align="center">
  <img src="./assets/aether-light.svg#gh-dark-mode-only" alt="Aether logo" width="240">
  <img src="./assets/aether-dark.svg#gh-light-mode-only" alt="Aether logo" width="240">
</p>

<h1 align="center">Aether</h1>

<p align="center">
  A minimal, fast, <b>Wayland-native</b> image viewer in C++17 — built to be small,
hermetic, and dependency-light.
</p>

<p align="center">
  <a href="https://github.com/yashsio/aether/actions/workflows/ci.yml"><img src="https://github.com/yashsio/aether/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <a href="https://github.com/yashsio/aether/actions/workflows/release.yml"><img src="https://github.com/yashsio/aether/actions/workflows/release.yml/badge.svg" alt="Release"></a>
  <a href="https://github.com/yashsio/aether/tags"><img src="https://img.shields.io/github/v/tag/yashsio/aether?include_prereleases&sort=semver" alt="GitHub Tag"></a>
  <a href="https://github.com/yashsio/aether/releases"><img src="https://img.shields.io/github/downloads/yashsio/aether/total" alt="Downloads"></a>
  <a href="https://opensource.org/licenses/GPL-3.0"><img src="https://img.shields.io/badge/License-GPL--3.0-blue.svg" alt="License: GPL-3.0"></a>
</p>

---

## Features

- **Formats**: PNG, JPEG, BMP, TGA, GIF, HDR, PSD, PNM, PIC and SVG out of the
  box; optional TIFF, HEIF/AVIF, JPEG XL, WebP and camera RAW, plus preferred
  libpng/libjpeg-turbo/librsvg backends when installed.
- **Animations**: animated GIF, APNG and WebP stream frame by frame.
- **Viewing**: fit/1:1, zoom, pan, drag and drop, rotate with atomic save,
  pinch-to-zoom, metadata and help overlays, folder navigation.
- **HiDPI**: integer and fractional (`wp_fractional_scale_v1`) scaling.
- **Safety**: file, dimension, frame and pixel limits; EXIF orientation;
  recoverable trash deletes; bounded LRU cache.
- **Color management**: embedded ICC profiles (JPEG, PNG, WebP, HEIF/AVIF) are
  converted to sRGB with lcms2 when available, so wide-gamut photos display
  with their intended colors.
- **GPU accelerated**: optional EGL/GLES2 backend presents through the GPU with
  automatic CPU fallback.
- **Minimal**: The baseline renderer draws pixels straight into a shared-memory
  (wl_shm) buffer with a minimal embedded rasterizer (no GTK/Qt, no Pango).

## Quick start

Prebuilt static binaries (x86_64 and aarch64, core codecs + WebP, CPU renderer)
are attached to [releases](https://github.com/yashsio/aether/releases) as tarballs
with a `SHA256SUMS` file, CycloneDX SBOMs and signed build provenance
attestations.

## Build

```sh
cmake -B build
cmake --build build -j"$(nproc)"
./build/aether path/to/photo.jpg
```

You can also customize the build as per you choice with available options.
Checkout [Building](docs/build.md) for details.

```sh
#(CPU renderer only; enable GPU with -DAETHER_GL=ON)
cmake -B build -DAETHER_GL=OFF -DAETHER_WEBP=ON -DAETHER_PNG=ON -DAETHER_JPEG=ON \
  -DAETHER_TIFF=OFF -DAETHER_JXL=OFF -DAETHER_HEIF=OFF -DAETHER_RAW=OFF \
  -DAETHER_RSVG=OFF -DAETHER_JXL=OFF -DAETHER_RSVG=OFF
cmake --build build -j"$(nproc)"
./build/aether path/to/photo.jpg
```

Needs a C++17 compiler, CMake >= 3.16, pkg-config and the Wayland development
packages (`wayland-client`, `wayland-cursor`, `wayland-scanner`,
`wayland-protocols`, `libxkbcommon`, `libffi`). Optional codec and GPU
libraries are detected automatically; missing ones are reported and skipped.
`-DAETHER_GL=OFF` forces the CPU renderer. With Nix, `nix develop` provides
the full toolchain.

Run the tests with:

```sh
ctest --test-dir build --output-on-failure
```

## Install with Nix

Add the flake as an input:

```nix
{
  inputs.aether.url = "github:yashsio/aether";
}
```

Then enable it through the module (NixOS):

```nix
{ inputs, ... }: 
{
  imports = [ inputs.aether.nixosModules.default ];
  programs.aether.enable = true;
}
```

or with Home Manager:

```nix
{
  imports = [ inputs.aether.homeModules.default ];
  programs.aether.enable = true;
}
```

Without a module, use the package or overlay directly:

```nix
environment.systemPackages = [ inputs.aether.packages.${pkgs.system}.default ];
# or: nixpkgs.overlays = [ inputs.aether.overlays.default ];  ->  pkgs.aether
```

`nix run github:yashsio/aether -- image.png` runs it without installing.

The default package enables all optional codecs and the GPU backend. Override
`withGL` / `withCodecs` on the package to trim it, e.g.
`inputs.aether.packages.${pkgs.system}.default.override { withGL = false; withCodecs = false; }`;
see [Building](docs/build.md) for details.

## Documentation

The detailed documentation lives in [docs/](docs/README.md):

- [Usage](docs/usage.md) - command line, keybinds, pointer gestures
- [Formats](docs/formats.md) - complete codec matrix, encoders, animations
- [Building](docs/build.md) - CMake options, codec-less builds, the Nix flake
- [Architecture](docs/architecture.md) - modules, main loop, cache, streaming
- [Rendering](docs/rendering.md) - CPU and GPU renderers, mipmaps, tiling, rotation
- [Limits and safety](docs/limits-and-safety.md)
- [Platform](docs/platform.md) - Wayland protocols and compositor notes
- [Testing](docs/testing.md) - suites, sanitizers, build matrix
- [Releasing](docs/releasing.md) - versioning, changelog, release policy

## License

Third-party code under `third_party/stb/` is public domain and
`third_party/nanosvg/` is zlib-licensed (see their headers). The rest of the
project is licensed under [GPL-3.0](LICENSE).
