#pragma once

#include "image/image.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace aether {

// Best-effort extraction of the embedded ICC profile from the file bytes.
// Supports JPEG (APP2/ICC_PROFILE segments), PNG (iCCP when zlib is
// available), WebP (ICCP chunk) and HEIF/AVIF (colr box of type prof/rICC in
// the image metadata). Returns an empty vector when there is no profile.
std::vector<uint8_t> extract_icc_profile(const uint8_t* data, size_t size);

// Convert straight-alpha 8-bit RGBA pixels from `icc` into sRGB, preserving
// alpha. Returns false and leaves *img untouched when the profile cannot be
// applied (invalid or unsupported profile, allocation failure).
bool color_manage_image(const std::vector<uint8_t>& icc, Image* img, std::string* err);

} // namespace aether
