# Aether package expression. The version is read from the top-level VERSION
# file, shared with CMake and the release workflow.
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
, withGL ? true
, withCodecs ? true
}:

stdenv.mkDerivation {
  pname = "aether";
  version = builtins.head (lib.strings.splitString "\n" (builtins.readFile ../VERSION));

  src = ../.;

  nativeBuildInputs = [ cmake pkg-config wayland-scanner wayland-protocols ];
  buildInputs = [
    wayland
    libxkbcommon
    libffi
    libwebp
  ] ++ lib.optionals withCodecs [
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
  ] ++ lib.optionals withGL [
    libglvnd
    mesa
  ];

  cmakeFlags = [
    "-DCMAKE_BUILD_TYPE=Release"
    "-DAETHER_WEBP_SYSTEM=ON"
  ]
  ++ lib.optionals (!withGL) [ "-DAETHER_GL=OFF" ]
  ++ lib.optionals (!withCodecs) [
    "-DAETHER_PNG=OFF"
    "-DAETHER_JPEG=OFF"
    "-DAETHER_TIFF=OFF"
    "-DAETHER_HEIF=OFF"
    "-DAETHER_JXL=OFF"
    "-DAETHER_RSVG=OFF"
    "-DAETHER_RAW=OFF"
    "-DAETHER_COLOR=OFF"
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
