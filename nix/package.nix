# Aether package expression. Version follows the CMake project version in
# CMakeLists.txt; keep them in sync.
{ lib
, stdenv
, cmake
, pkg-config
, wayland
, wayland-scanner
, wayland-protocols
, libxkbcommon
, libffi
, libwebp
, libpng
, libjpeg_turbo
, libtiff
, libheif
, libjxl
, librsvg
, cairo
, libraw
, lcms2
, zlib
, libglvnd
, mesa
}:

stdenv.mkDerivation {
  pname = "aether";
  version = "0.2.0";

  src = ../.;

  nativeBuildInputs = [ cmake pkg-config wayland-scanner wayland-protocols ];
  buildInputs = [
    wayland
    libxkbcommon
    libffi
    libwebp
    libpng
    libjpeg_turbo
    libtiff
    libheif
    libjxl
    librsvg
    cairo
    libraw
    lcms2
    zlib
    libglvnd
    mesa
  ];

  cmakeFlags = [
    "-DCMAKE_BUILD_TYPE=Release"
    "-DAETHER_WEBP_SYSTEM=ON"
  ];

  doCheck = true;

  meta = with lib; {
    description = "Minimal, fast Wayland-native image viewer";
    homepage = "https://github.com/yashsio/aether";
    license = licenses.gpl3Only;
    platforms = platforms.linux;
    mainProgram = "aether";
  };
}
