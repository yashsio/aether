# Building

## Requirements

- C++17 compiler (GCC or Clang) and CMake >= 3.16
- `pkg-config`
- Wayland development files:
  - `wayland-client`, `wayland-cursor`
  - `wayland-scanner` and `wayland-protocols` (build time)
  - `libxkbcommon`
  - `libffi` (transitive dependency of `wayland-client`)
- Optional: EGL/GLES2 (`egl`, `glesv2`, `wayland-egl`) for the GPU renderer
- Optional: any of the system codec libraries listed in
  [formats.md](formats.md)

## Quick start

```sh
cmake -B build
cmake --build build -j"$(nproc)"
./build/aether path/to/photo.jpg
```

Install the binary, desktop entry, icon and MIME associations:

```sh
cmake --install build --prefix ~/.local
```

## CMake options

| Option | Default | Meaning |
| --- | --- | --- |
| `AETHER_GL` | `ON` | Use EGL/GLES2 presentation when the modules are found |
| `AETHER_COLOR` | `ON` | Convert embedded ICC profiles to sRGB when lcms2 is found |
| `AETHER_FUZZ` | `OFF` | Build libFuzzer targets (requires Clang; see [testing.md](testing.md)) |
| `AETHER_WEBP` | `ON` | Enable WebP if system libwebp is found |
| `AETHER_WEBP_FETCH` | `OFF` | Download pinned libwebp 1.6.0 if no system copy exists |
| `AETHER_WEBP_SYSTEM` | `ON` | Deprecated compatibility alias; system libwebp is always preferred |
| `AETHER_PNG` | `ON` | Prefer system libpng for PNG |
| `AETHER_JPEG` | `ON` | Prefer system libjpeg-turbo for JPEG |
| `AETHER_RAW` | `ON` | Camera RAW through system libraw |
| `AETHER_TIFF` | `ON` | TIFF through system libtiff |
| `AETHER_HEIF` | `ON` | HEIC/HEIF/AVIF through system libheif |
| `AETHER_JXL` | `ON` | JPEG XL through system libjxl |
| `AETHER_RSVG` | `ON` | Full SVG through system librsvg |

Every codec library is probed with `pkg_check_modules(... QUIET ...)`; none is
ever `REQUIRED`. Configure prints a summary such as:

```
-- Image codecs:
  stb/nanosvg: built-in baseline (png, jpeg, bmp, tga, gif, hdr, psd, pnm, svg)
  AETHER_LIBPNG: system libpng (1.6.58)
  AETHER_TIFF: system libtiff-4 (4.7.2)
  AETHER_HEIF: system libheif (1.23.5)
  ...
-- GPU rendering: EGL/GLES2 enabled (runtime fallback: wl_shm)
```

## Useful configurations

Baseline, fully hermetic (no optional codecs, no color management, CPU
rendering only):

```sh
cmake -B build-baseline \
  -DAETHER_GL=OFF -DAETHER_COLOR=OFF -DAETHER_WEBP=OFF -DAETHER_PNG=OFF \
  -DAETHER_JPEG=OFF -DAETHER_TIFF=OFF -DAETHER_HEIF=OFF -DAETHER_JXL=OFF \
  -DAETHER_RSVG=OFF
```

Everything available on the machine, CPU renderer:

```sh
cmake -B build-cpu -DAETHER_GL=OFF
```

Sanitizer build:

```sh
cmake -B build-asan -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
```

## The Nix flake

`nix develop` provides the full toolchain and every optional codec library
(libpng, libjpeg-turbo, libtiff, libheif, libjxl, librsvg, cairo, libraw,
libnsgif, libwebp, lcms2), plus libglvnd/mesa for the GPU backend and
clang (for the fuzz targets), clang-tidy, valgrind and gdb for analysis.

The flake is also the install source (`x86_64-linux` and `aarch64-linux`):

| Output | Purpose |
| --- | --- |
| `packages.<system>.default` / `.aether` | The full viewer package (all optional codecs, GPU backend) |
| `packages.<system>.static` | Self-contained musl release build: built-in codecs + WebP, CPU renderer |
| `overlays.default` | Adds `pkgs.aether` to a nixpkgs instance |
| `apps.<system>.default` | `nix run github:yashsio/aether` |
| `nixosModules.default` | `programs.aether.enable` for NixOS |
| `homeModules.default` | `programs.aether.enable` for Home Manager |
| `devShells.<system>.default` | The development shell |

Add it as an input:

```nix
{
  inputs.aether.url = "github:yashsio/aether";
}
```

and then use the module:

```nix
{
  inputs,
  ...
}: {
  imports = [ inputs.aether.nixosModules.default ];
  programs.aether.enable = true;
}
```

Without a module, `inputs.aether.packages.${pkgs.system}.default` can be added
to `environment.systemPackages` or `home.packages`, or the overlay
(`nixpkgs.overlays = [ inputs.aether.overlays.default ];`) provides `pkgs.aether`.

`packages.<system>.default` links dynamically against the Nix store libraries
and enables every optional codec and the EGL/GLES2 backend by default. Both
switches are `callPackage` arguments and can be overridden:

```nix
# CPU renderer only (optional codecs still enabled)
inputs.aether.packages.${pkgs.system}.default.override { withGL = false; }

# Core build: built-in codecs + WebP, no optional system codecs, CPU only
inputs.aether.packages.${pkgs.system}.default.override {
  withGL = false;
  withCodecs = false;
}
```

`packages.<system>.static` is that core configuration built with
`pkgs.pkgsStatic` (musl), producing a self-contained executable with no
runtime library dependencies. It is what the release tarballs ship, and Nix
users can install it directly too. Setting `withCodecs = false` or
`withGL = false` on `default` still links dynamically against glibc and the
Nix store; only `packages.<system>.static` is built statically.

## WebP without a system copy

WebP is the only format with no built-in fallback. `AETHER_WEBP_FETCH=ON`
fetches the pinned libwebp 1.6.0 tarball (SHA-256 verified) with CMake
`FetchContent`, which needs network access at configure time. The default
`OFF` keeps configuration hermetic and simply disables WebP when the library
is absent.

## Releases

Pushing a tag matching `vMAJOR.MINOR.PATCH` (optionally with a `-prerelease`
suffix) runs `.github/workflows/release.yml`. The version is kept in one place,
the top-level `VERSION` file, which CMake and the Nix package both read. The
tag must match `VERSION`, `CHANGELOG.md` must contain a hand-written section
for that version, and tags containing `-` are published as prereleases. The
workflow can also be dispatched manually with the name of an existing tag.

Each architecture builds `packages.<system>.static` (x86_64 and aarch64): a
self-contained musl binary with the built-in codecs (PNG, JPEG, BMP, TGA,
GIF, HDR, PSD, PNM, PIC, SVG) plus WebP, and the CPU renderer only. Optional
system backends (libpng, libjpeg-turbo, libtiff, libheif, libjxl, librsvg,
libraw, lcms2) and EGL/GLES2 are left out of the tarball; use the Nix package
for those. Each tarball contains `bin/aether`, the desktop file, the icon,
README and LICENSE, is reproducible (sorted metadata, zero mtimes, no gzip
timestamp), and is smoke-tested in a network-isolated container.

The GitHub release body comes from the matching changelog section plus
verification and installation commands. Tarballs and CycloneDX build-time
SBOMs are attached with signed build provenance attestations and a
`SHA256SUMS` file. Publishing waits on the protected `release` environment.
See [releasing.md](releasing.md) for the full policy and checklist.

## CI

CI runs on pushes to main, PRs targeting main and manual dispatches, with
the Nix store cached. Jobs: version/changelog consistency, full sanitizer
build, hermetic baseline, clang-tidy + valgrind, flake evaluation and package
build, a 30-second libFuzzer smoke run per target, and an aarch64 Release
build with tests.

When EGL/GLES2 is found, CTest also runs the offscreen GPU renderer test
(`gl`, from `tests/test_gl.cpp`); it skips cleanly if no EGL driver can be
initialized at runtime.
