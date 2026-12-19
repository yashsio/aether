#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace aether {

// Hard caps applied before any pixel buffer is allocated. Image files are
// compressed descriptions of pixels: a tiny crafted file can otherwise ask
// for gigabytes of RAM (decompression bomb) or overflow size arithmetic.
// These limits are deliberately generous for real photos while keeping the
// worst case bounded.
namespace limits {
constexpr size_t kMaxFileBytes = 256ull * 1024 * 1024; // 256 MiB
constexpr int kMaxImageSide = 32768;                   // px on either axis
constexpr uint64_t kMaxImagePixels = 100'000'000ull;   // 100 MP (~400 MB RGBA)
constexpr size_t kMaxAnimFrames = 1000;
constexpr uint64_t kMaxAnimPixels = 100'000'000ull; // summed over all frames
} // namespace limits

// Returns false and fills *err with a human-readable reason if (w, h) is
// non-positive, exceeds the per-axis limit, or exceeds max_pixels.
inline bool check_dimensions(int w, int h, uint64_t max_pixels, std::string* err,
                             const char* what = "image") {
    const auto fail = [&](const std::string& reason) {
        if (err)
            *err = std::string(what) + " " + reason;
        return false;
    };
    if (w <= 0 || h <= 0)
        return fail("has invalid dimensions");
    const uint64_t px = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
    if (w > limits::kMaxImageSide || h > limits::kMaxImageSide || px > max_pixels)
        return fail("is too large (" + std::to_string(w) + "x" + std::to_string(h) +
                    " exceeds the decode limit)");
    return true;
}

} // namespace aether
