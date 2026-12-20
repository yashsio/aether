#pragma once

#include "image/codecs.hpp"
#include "image/image.hpp"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace aether {

// Result of decoding an image file on disk. Still images fill `still`; an
// animated image keeps its first frame in `still` and a lazy sequential
// decoder in `anim` for the remaining frames.
struct LoadedImage {
    Image still;
    // Streaming animation source, already positioned after `still` (frame 0).
    std::unique_ptr<AnimationSource> anim;
    int anim_delay_ms = 100; // display time of the first frame
    // Encoded bytes retained because AnimationSource reads frames from them.
    std::vector<uint8_t> anim_data;
    // Original SVG document, retained so the app can re-rasterize when
    // zoomed past the initial raster resolution.
    std::vector<uint8_t> svg;

    // A source with an unknown frame count (0) is assumed to be animated.
    bool animated() const { return anim && anim->frame_count() != 1; }

    // Approximate resident bytes of the decoded pixels, animation state and
    // source documents. Encoded animation bytes are included once.
    size_t bytes() const;
};

// Read and decode `path`, honouring decode limits and EXIF orientation.
// Safe to call from background threads. Returns false with *err set on
// any failure (including std::bad_alloc, which is caught internally).
bool load_image_file(const std::string& path, LoadedImage* out, std::string* err);

} // namespace aether
