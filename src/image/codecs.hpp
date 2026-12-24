#pragma once

#include "image/animation.hpp"
#include "image/image.hpp"
#include "image/limits.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace aether {

// A codec knows how to decode and/or encode one or more file formats.
//
// To add a new format (e.g. AVIF):
//   1. write a register_<fmt>_codec(std::vector<Codec>&) in its own TU
//   2. call it from codecs() in codecs.cpp, ideally behind a CMake option
//      (see the optional AETHER_WEBP codec in CMakeLists.txt)
struct Codec {
    const char* name;                    // "png", "jpg", ...
    std::vector<const char*> extensions; // lower-case, no dot
    // Decode raw file bytes into an RGBA image. Empty image = failure.
    std::function<Image(const uint8_t* data, size_t size, std::string* err)> decode;
    // Encode an RGBA image into this format's file bytes.
    std::function<std::vector<uint8_t>(const Image& img, std::string* err)> encode;
    // Optional: open a stateful streaming decoder when the data is an
    // animated variation of this codec's format. Returns null with *err
    // untouched when the data is not an animation this codec recognizes.
    std::function<std::unique_ptr<AnimationSource>(const uint8_t* data, size_t size,
                                                   std::string* err)>
        open_animation;
};

// All codecs compiled into this build.
const std::vector<Codec>& codecs();

// Try every decode-capable codec in registration order until one succeeds.
bool decode_image(const uint8_t* data, size_t size, Image* out, std::string* err);

// Codec that can encode files with the given extension (no dot), or nullptr.
const Codec* codec_for_extension(std::string_view ext);

// Decode an animated GIF into all frames (full canvas, RGBA), with per-frame
// delays in ms. Single-frame GIFs yield one frame. False if not a GIF.
bool decode_gif_frames(const uint8_t* data, size_t size,
                       std::vector<AnimationFrame>* out, std::string* err);

// True when `data` starts like an SVG/XML document with an <svg> root.
bool is_svg_data(const uint8_t* data, size_t size);

// Rasterize an SVG at `scale` times its natural size, clamped to the SVG
// raster side limit. `scale` is typically >= 1 for crisp zooming.
bool rasterize_svg(const uint8_t* data, size_t size, double scale, Image* out,
                   std::string* err);

// Open a streaming decoder for an animated container (GIF, APNG, animated
// WebP). Returns true and stores the source, or false. On false *err is
// non-empty only when the data was recognized as a broken animation; an
// empty *err means the data is not one of the recognized animation formats
// (callers should fall back to decode_image for stills).
bool open_animation_source(const uint8_t* data, size_t size,
                           std::unique_ptr<AnimationSource>* out,
                           std::string* err = nullptr);

// Decode an animated container (GIF, APNG, animated WebP) eagerly into all
// frames. Kept as a convenience for tools and tests; the viewer streams via
// open_animation_source instead.
bool decode_anim_frames(const uint8_t* data, size_t size,
                        std::vector<AnimationFrame>* out, std::string* err);

// Drain an open streaming source from its current position to its end. Used
// by the eager decode_*_frames helpers and tests.
bool decode_all_frames(AnimationSource* source, std::vector<AnimationFrame>* out,
                       std::string* err);

// Union of all codec extensions, lower-case (for directory browsing).
const std::vector<std::string>& browse_extensions();

// Convenience: read a whole regular file. Fails (with *err set) if the file
// cannot be read or is larger than max_bytes.
bool read_file(const std::string& path, std::vector<uint8_t>* out, std::string* err,
               size_t max_bytes = limits::kMaxFileBytes);

// Number of pages (IFDs) in a TIFF file. Returns 1 when the data is not TIFF
// or TIFF support is not compiled in, and 0 when it looks like TIFF but
// cannot be parsed.
int tiff_page_count(const uint8_t* data, size_t size);

} // namespace aether
