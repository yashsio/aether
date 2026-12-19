#pragma once

#include "image/codecs.hpp"
#include "image/image.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace aether {

// Result of decoding an image file on disk. Still images fill `still`;
// multi-frame GIFs fill `frames` (usually with `still` empty).
struct LoadedImage {
    Image still;
    std::vector<AnimationFrame> frames;
    // Original SVG document, retained so the app can re-rasterize when
    // zoomed past the initial raster resolution.
    std::vector<uint8_t> svg;

    // Approximate resident bytes of the decoded pixels and source SVG.
    size_t bytes() const;
};

// Read and decode `path`, honouring decode limits and EXIF orientation.
// Safe to call from background threads. Returns false with *err set on
// any failure (including std::bad_alloc, which is caught internally).
bool load_image_file(const std::string& path, LoadedImage* out, std::string* err);

} // namespace aether
