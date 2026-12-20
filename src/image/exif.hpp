#pragma once

#include <cstddef>
#include <cstdint>

namespace aether {

// Returns the EXIF/TIFF orientation tag (1..8) from a JPEG APP1 Exif segment
// or a PNG eXIf chunk, or 1 (normal) if absent, malformed, or unsupported.
int exif_orientation(const uint8_t* data, size_t size);

} // namespace aether
