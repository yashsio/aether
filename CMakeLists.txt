cmake_minimum_required(VERSION 3.16)

# The version lives in the top-level VERSION file so CMake, the Nix package
# and the release workflow all read the same value.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" AETHER_VERSION)
string(STRIP "${AETHER_VERSION}" AETHER_VERSION)
project(aether VERSION ${AETHER_VERSION} LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-Wall -Wextra)

include(GNUInstallDirs)
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(WAYLAND REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(WAYLAND_CURSOR REQUIRED IMPORTED_TARGET wayland-cursor)
pkg_check_modules(XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)

find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
set(XDG_SHELL_XML "${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml")
set(POINTER_GESTURES_XML
    "${WAYLAND_PROTOCOLS_DIR}/unstable/pointer-gestures/pointer-gestures-unstable-v1.xml")
set(FRACTIONAL_SCALE_XML
    "${WAYLAND_PROTOCOLS_DIR}/staging/fractional-scale/fractional-scale-v1.xml")
set(VIEWPORTER_XML "${WAYLAND_PROTOCOLS_DIR}/stable/viewporter/viewporter.xml")

set(GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GEN_DIR}")

add_custom_command(
    OUTPUT "${GEN_DIR}/xdg-shell-protocol.h"
    COMMAND ${WAYLAND_SCANNER} client-header "${XDG_SHELL_XML}" "${GEN_DIR}/xdg-shell-protocol.h"
    DEPENDS "${XDG_SHELL_XML}" VERBATIM)
add_custom_command(
    OUTPUT "${GEN_DIR}/xdg-shell-protocol.c"
    COMMAND ${WAYLAND_SCANNER} private-code "${XDG_SHELL_XML}" "${GEN_DIR}/xdg-shell-protocol.c"
    DEPENDS "${XDG_SHELL_XML}" VERBATIM)

add_custom_command(
    OUTPUT "${GEN_DIR}/pointer-gestures-unstable-v1-client-protocol.h"
    COMMAND ${WAYLAND_SCANNER} client-header "${POINTER_GESTURES_XML}"
            "${GEN_DIR}/pointer-gestures-unstable-v1-client-protocol.h"
    DEPENDS "${POINTER_GESTURES_XML}" VERBATIM)
add_custom_command(
    OUTPUT "${GEN_DIR}/pointer-gestures-unstable-v1-protocol.c"
    COMMAND ${WAYLAND_SCANNER} private-code "${POINTER_GESTURES_XML}"
            "${GEN_DIR}/pointer-gestures-unstable-v1-protocol.c"
    DEPENDS "${POINTER_GESTURES_XML}" VERBATIM)

add_custom_command(
    OUTPUT "${GEN_DIR}/fractional-scale-v1-client-protocol.h"
    COMMAND ${WAYLAND_SCANNER} client-header "${FRACTIONAL_SCALE_XML}"
            "${GEN_DIR}/fractional-scale-v1-client-protocol.h"
    DEPENDS "${FRACTIONAL_SCALE_XML}" VERBATIM)
add_custom_command(
    OUTPUT "${GEN_DIR}/fractional-scale-v1-protocol.c"
    COMMAND ${WAYLAND_SCANNER} private-code "${FRACTIONAL_SCALE_XML}"
            "${GEN_DIR}/fractional-scale-v1-protocol.c"
    DEPENDS "${FRACTIONAL_SCALE_XML}" VERBATIM)
add_custom_command(
    OUTPUT "${GEN_DIR}/viewporter-client-protocol.h"
    COMMAND ${WAYLAND_SCANNER} client-header "${VIEWPORTER_XML}"
            "${GEN_DIR}/viewporter-client-protocol.h"
    DEPENDS "${VIEWPORTER_XML}" VERBATIM)
add_custom_command(
    OUTPUT "${GEN_DIR}/viewporter-protocol.c"
    COMMAND ${WAYLAND_SCANNER} private-code "${VIEWPORTER_XML}"
            "${GEN_DIR}/viewporter-protocol.c"
    DEPENDS "${VIEWPORTER_XML}" VERBATIM)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/assets/font-subset.ttf" FONT_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," FONT_BYTES "${FONT_HEX}")
file(WRITE "${GEN_DIR}/font_data.hpp"
     "// Generated from assets/font-subset.ttf - do not edit.\n"
     "#pragma once\n"
     "static const unsigned char kFontData[] = {${FONT_BYTES}};\n")

option(AETHER_WEBP "Enable WebP support when system libwebp is available" ON)
option(AETHER_WEBP_FETCH "Download libwebp when no system copy is found" OFF)
# Kept for compatibility with older build scripts. System libwebp is always
# preferred; this option no longer forces a download.
option(AETHER_WEBP_SYSTEM "Deprecated: system libwebp is always preferred" ON)
option(AETHER_PNG "Use system libpng for PNG when available" ON)
option(AETHER_JPEG "Use system libjpeg-turbo for JPEG when available" ON)
option(AETHER_RAW "Enable camera RAW via system libraw when available" ON)
option(AETHER_TIFF "Enable TIFF via system libtiff when available" ON)
option(AETHER_HEIF "Enable HEIF/AVIF via system libheif when available" ON)
option(AETHER_JXL "Enable JPEG XL via system libjxl when available" ON)
option(AETHER_RSVG "Enable full SVG via system librsvg when available" ON)
option(AETHER_GL "Use the EGL/GLES2 renderer when available (falls back to wl_shm)" ON)
option(AETHER_COLOR "Convert embedded ICC profiles to sRGB when lcms2 is available" ON)
# libFuzzer targets for the image decoders (dev only). Requires Clang.
option(AETHER_FUZZ "Build libFuzzer targets for the image decoders" OFF)
if(AETHER_FUZZ)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR
            "AETHER_FUZZ requires Clang for libFuzzer; configure with "
            "-DCMAKE_CXX_COMPILER=clang++")
    endif()
    # Instrument the whole library for coverage and memory errors; the fuzz
    # executables add the libFuzzer main at link time.
    add_compile_options(-fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

add_library(aether_core STATIC
    src/image/codecs.cpp
    src/image/codec_svg.cpp
    src/image/codec_apng.cpp
    src/image/codec_gif.cpp
    src/image/ops.cpp
    src/image/loader.cpp
    src/image/exif.cpp
    src/image/trash.cpp
    src/image/directory.cpp
    src/text/text.cpp
    src/render/render.cpp
    src/app.cpp)
target_include_directories(aether_core PUBLIC src "${GEN_DIR}")
# Vendored code is third-party: SYSTEM keeps its warnings out of our builds.
target_include_directories(aether_core SYSTEM PUBLIC third_party third_party/stb)
target_link_libraries(aether_core PUBLIC Threads::Threads)

set(AETHER_CODEC_STATUS "  stb/nanosvg: built-in baseline (png, jpeg, bmp, tga, gif, hdr, psd, pnm, svg)")

function(aether_add_optional_codec option pkg define source)
    if(NOT ${option})
        set(AETHER_CODEC_STATUS "${AETHER_CODEC_STATUS}\n  ${define}: disabled" PARENT_SCOPE)
        return()
    endif()
    pkg_check_modules(PC_${define} QUIET IMPORTED_TARGET ${pkg})
    if(PC_${define}_FOUND)
        target_sources(aether_core PRIVATE ${source})
        target_compile_definitions(aether_core PUBLIC ${define}=1)
        target_link_libraries(aether_core PUBLIC PkgConfig::PC_${define})
        set(AETHER_CODEC_STATUS
            "${AETHER_CODEC_STATUS}\n  ${define}: system ${pkg} (${PC_${define}_VERSION})"
            PARENT_SCOPE)
    else()
        set(AETHER_CODEC_STATUS
            "${AETHER_CODEC_STATUS}\n  ${define}: system ${pkg} not found; disabled"
            PARENT_SCOPE)
    endif()
endfunction()

# Optional hard-format backends. Missing libraries never fail configure; the
# baseline stb/nanosvg codecs remain available for common formats.
aether_add_optional_codec(AETHER_PNG libpng AETHER_LIBPNG src/image/codec_libpng.cpp)
aether_add_optional_codec(AETHER_JPEG libjpeg AETHER_LIBJPEG src/image/codec_libjpeg.cpp)
# RAW before TIFF: TIFF-based raws (DNG, NEF, CR2, ...) should reach libraw
# first; plain TIFFs are rejected by libraw and fall through to libtiff.
aether_add_optional_codec(AETHER_RAW libraw AETHER_RAW src/image/codec_raw.cpp)
aether_add_optional_codec(AETHER_TIFF libtiff-4 AETHER_TIFF src/image/codec_tiff.cpp)
aether_add_optional_codec(AETHER_HEIF libheif AETHER_HEIF src/image/codec_heif.cpp)
aether_add_optional_codec(AETHER_JXL libjxl AETHER_JXL src/image/codec_jxl.cpp)
aether_add_optional_codec(AETHER_RSVG librsvg-2.0 AETHER_RSVG src/image/codec_rsvg.cpp)

if(AETHER_WEBP)
    pkg_check_modules(PC_LIBWEBP QUIET IMPORTED_TARGET libwebp libwebpdemux)
    if(PC_LIBWEBP_FOUND)
        target_sources(aether_core PRIVATE src/image/codec_webp.cpp)
        target_compile_definitions(aether_core PUBLIC AETHER_WEBP=1)
        target_link_libraries(aether_core PUBLIC PkgConfig::PC_LIBWEBP)
        set(AETHER_CODEC_STATUS
            "${AETHER_CODEC_STATUS}\n  AETHER_WEBP: system libwebp/libwebpdemux (${PC_LIBWEBP_libwebp_VERSION})")
    elseif(AETHER_WEBP_FETCH)
        include(FetchContent)
        FetchContent_Declare(libwebp
            URL https://github.com/webmproject/libwebp/archive/refs/tags/v1.6.0.tar.gz
            URL_HASH SHA256=93a852c2b3efafee3723efd4636de855b46f9fe1efddd607e1f42f60fc8f2136)
        set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
        set(WEBP_BUILD_ANIM_UTILS OFF CACHE BOOL "" FORCE)
        set(WEBP_BUILD_CWEBP OFF CACHE BOOL "" FORCE)
        set(WEBP_BUILD_DWEBP OFF CACHE BOOL "" FORCE)
        set(WEBP_BUILD_GIF2WEBP OFF CACHE BOOL "" FORCE)
        set(WEBP_BUILD_IMG2WEBP OFF CACHE BOOL "" FORCE)
        set(WEBP_BUILD_VWEBP OFF CACHE BOOL "" FORCE)
        set(WEBP_BUILD_WEBPMUX OFF CACHE BOOL "" FORCE)
        set(WEBP_BUILD_WEBPINFO OFF CACHE BOOL "" FORCE)
        set(WEBP_BUILD_EXTRAS OFF CACHE BOOL "" FORCE)
        set(WEBP_BUILD_LIBWEBPMUX OFF CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(libwebp)
        target_sources(aether_core PRIVATE src/image/codec_webp.cpp)
        target_compile_definitions(aether_core PUBLIC AETHER_WEBP=1)
        target_link_libraries(aether_core PUBLIC webp webpdemux)
        set(AETHER_CODEC_STATUS "${AETHER_CODEC_STATUS}\n  AETHER_WEBP: downloaded libwebp 1.6.0")
    else()
        set(AETHER_CODEC_STATUS
            "${AETHER_CODEC_STATUS}\n  AETHER_WEBP: system libwebp not found; WebP disabled (set AETHER_WEBP_FETCH=ON to download)")
    endif()
else()
    set(AETHER_CODEC_STATUS "${AETHER_CODEC_STATUS}\n  AETHER_WEBP: disabled")
endif()

message(STATUS "Image codecs:")
message(STATUS "${AETHER_CODEC_STATUS}")

# Optional color management: convert embedded ICC profiles to sRGB before
# display. zlib enables PNG iCCP extraction.
if(AETHER_COLOR)
    pkg_check_modules(LCMS2 QUIET IMPORTED_TARGET lcms2)
else()
    set(LCMS2_FOUND FALSE)
endif()
if(LCMS2_FOUND)
    target_sources(aether_core PRIVATE src/image/color.cpp)
    target_compile_definitions(aether_core PUBLIC AETHER_LCMS2=1)
    target_link_libraries(aether_core PUBLIC PkgConfig::LCMS2)
    pkg_check_modules(ZLIB QUIET IMPORTED_TARGET zlib)
    if(ZLIB_FOUND)
        target_compile_definitions(aether_core PUBLIC AETHER_ZLIB=1)
        target_link_libraries(aether_core PUBLIC PkgConfig::ZLIB)
    endif()
    message(STATUS "Color management: lcms2 (embedded ICC profiles -> sRGB)")
elseif(AETHER_COLOR)
    message(STATUS "Color management: lcms2 not found; ICC profiles are ignored")
else()
    message(STATUS "Color management: disabled")
endif()

add_executable(aether
    src/main.cpp
    src/platform/connection.cpp
    src/platform/window.cpp
    src/platform/shm_pool.cpp
    src/platform/input.cpp
    src/platform/dnd.cpp
    src/platform/cursors.cpp
    "${GEN_DIR}/xdg-shell-protocol.c"
    "${GEN_DIR}/xdg-shell-protocol.h"
    "${GEN_DIR}/pointer-gestures-unstable-v1-protocol.c"
    "${GEN_DIR}/pointer-gestures-unstable-v1-client-protocol.h"
    "${GEN_DIR}/fractional-scale-v1-protocol.c"
    "${GEN_DIR}/fractional-scale-v1-client-protocol.h"
    "${GEN_DIR}/viewporter-protocol.c"
    "${GEN_DIR}/viewporter-client-protocol.h")
target_include_directories(aether PRIVATE src "${GEN_DIR}")
target_include_directories(aether SYSTEM PRIVATE third_party third_party/stb)
target_link_libraries(aether PRIVATE aether_core PkgConfig::WAYLAND PkgConfig::WAYLAND_CURSOR
                                      PkgConfig::XKBCOMMON)
target_compile_definitions(aether PRIVATE AETHER_VERSION="${PROJECT_VERSION}")

if(AETHER_GL)
    pkg_check_modules(EGL QUIET IMPORTED_TARGET egl glesv2 wayland-egl)
    if(EGL_FOUND)
        target_sources(aether PRIVATE src/platform/gl_renderer.cpp)
        target_compile_definitions(aether PRIVATE AETHER_GL=1)
        target_link_libraries(aether PRIVATE PkgConfig::EGL)
        message(STATUS "GPU rendering: EGL/GLES2 enabled (runtime fallback: wl_shm)")
    else()
        message(STATUS "GPU rendering: EGL/GLES2 not found; building the wl_shm CPU renderer")
    endif()
endif()

install(TARGETS aether RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES assets/aether.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES assets/aether.svg
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)

enable_testing()
add_executable(aether_tests tests/test_ops.cpp)
target_link_libraries(aether_tests PRIVATE aether_core)
target_compile_definitions(aether_tests PRIVATE
    AETHER_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
add_test(NAME ops COMMAND aether_tests)

add_executable(aether_app_tests tests/test_app.cpp)
target_link_libraries(aether_app_tests PRIVATE aether_core)
add_test(NAME app COMMAND aether_app_tests)

# Development benchmark for the hot paths; not registered with CTest.
add_executable(aether_bench tests/bench.cpp)
target_link_libraries(aether_bench PRIVATE aether_core)

# Offscreen EGL/GLES2 renderer tests. They skip cleanly when no EGL driver is
# available, so the target only exists when the GL backend is built.
if(AETHER_GL AND EGL_FOUND)
    add_executable(aether_gl_tests tests/test_gl.cpp src/platform/gl_renderer.cpp)
    target_include_directories(aether_gl_tests PRIVATE src "${GEN_DIR}")
    target_include_directories(aether_gl_tests SYSTEM PRIVATE third_party third_party/stb)
    target_link_libraries(aether_gl_tests PRIVATE aether_core PkgConfig::EGL
                                                 PkgConfig::WAYLAND)
    target_compile_definitions(aether_gl_tests PRIVATE AETHER_GL=1)
    add_test(NAME gl COMMAND aether_gl_tests)
endif()

if(AETHER_FUZZ)
    # Run e.g.:
    #   ./fuzz_decode -dict=tests/fuzz/aether.dict tests/fuzz/corpus
    #   ./fuzz_animation -dict=tests/fuzz/aether.dict tests/fuzz/corpus
    foreach(fuzzer fuzz_decode fuzz_animation)
        add_executable(${fuzzer} tests/fuzz/${fuzzer}.cpp)
        target_link_libraries(${fuzzer} PRIVATE aether_core)
        target_link_options(${fuzzer} PRIVATE -fsanitize=fuzzer)
    endforeach()
endif()
