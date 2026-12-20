#pragma once

#include "image/image.hpp"

#include <string>
#include <vector>

namespace aether {

// Build the downsampled mip levels below full resolution: levels[0] is half
// size, levels[k] halves again until 1x1 (edge-clamped for odd dimensions).
// Each level is a 2x2 box average in premultiplied-alpha space (RGB already
// multiplied by A) so transparent edges filter without dark fringes.
// Empty input yields no levels.
std::vector<Image> build_mip_levels(const Image& src);

// Rotate by a multiple of 90 degrees clockwise: quarter_turns in 0..3.
// Pure pixel transpose, lossless.
Image rotate_quarters(const Image& src, int quarter_turns);

// Apply an EXIF orientation (1..8) so the pixels are upright. Values
// outside 2..8 are treated as 1 (a plain copy).
Image orient_image(const Image& src, int orientation);

// Encode `img` to `path` using the codec for `path`'s extension.
// Returns false (with *err set) if the extension has no encoder.
bool save_image(const std::string& path, const Image& img, std::string* err);

} // namespace aether
