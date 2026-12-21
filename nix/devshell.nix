# Development shell with the full toolchain and every optional codec.
{ pkgs }:

pkgs.mkShell {
  name = "aether-dev";
  packages = with pkgs; [
    gcc
    cmake
    pkg-config
    wayland
    wayland-scanner
    wayland-protocols
    libxkbcommon
    libffi
    libwebp
    libpng
    libjpeg_turbo
    libtiff
    libheif
    libde265
    libjxl
    librsvg
    cairo
    libraw
    libnsgif
    lcms2
    zlib
    libsysprof-capture
    libglvnd
    mesa
    llvmPackages.openmp
    # Clang is needed for the libFuzzer targets (AETHER_FUZZ); it also brings
    # the sanitizer/fuzzer runtimes that the fuzz build links against.
    llvmPackages.clang
    clang-tools
    gdb
    valgrind
  ];
  shellHook = ''
    echo "ready: cmake -B build && cmake --build build"
  '';
}
