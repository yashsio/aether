#pragma once

#include "image/image.hpp"
#include "text/text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace aether {

// Everything needed to compose one frame, in logical pixels except
// buf_w/buf_h which are physical buffer pixels (logical * buf_scale,
// where buf_scale may be fractional for fractional-scale displays).
struct Frame {
    // Full-resolution display image (straight 8-bit RGBA), may be null.
    const Image* base = nullptr;
    // Downsampled premultiplied-alpha mip levels below `base`, may be null.
    // Mips are stored in the unrotated base orientation.
    const std::vector<Image>* mips = nullptr;
    const Font* font = nullptr;

    // Clockwise quarter turns applied at presentation time (0..3). Keeping
    // rotation here lets the CPU and GPU renderers transform on the fly
    // instead of materializing a rotated copy of the image and its mips.
    int rotation = 0;

    int log_w = 0, log_h = 0;
    double buf_scale = 1.0;
    int buf_w = 0, buf_h = 0;

    double scale = 1.0;
    double offx = 0.0, offy = 0.0;

    std::string meta;   // empty = hidden
    std::string help;   // empty = hidden
    std::string status; // empty = hidden
};

// Normalize clockwise quarter turns into 0..3 and compute the displayed
// dimensions after rotation.
inline int normalized_rotation(int quarter_turns) {
    int r = quarter_turns % 4;
    return r < 0 ? r + 4 : r;
}

inline void display_dimensions(int w, int h, int quarter_turns, int* out_w,
                               int* out_h) {
    if (normalized_rotation(quarter_turns) & 1) {
        *out_w = h;
        *out_h = w;
    } else {
        *out_w = w;
        *out_h = h;
    }
}

// Pick the mip level for an effective magnification `eff` (source pixels per
// destination pixel) out of `max_level` available levels below full
// resolution. The level is floor(log2(1/eff)): the selected mip is never
// magnified (magnifying a smaller level is what makes fit mode look blurry)
// and never minified by more than 2x, where bilinear's 2x2 footprint still
// covers the source.
inline int mip_level_for_scale(double eff, int max_level) {
    if (!(eff > 0.0) || eff >= 1.0 || max_level <= 0)
        return 0;
    const int level = static_cast<int>(std::floor(-std::log2(eff) + 1e-9));
    return std::clamp(level, 0, max_level);
}

// Compose into `px` (XRGB8888, buf_w * buf_h, tightly packed, top-left origin).
void render_frame(const Frame& f, uint32_t* px);

// Render only the metadata/help/status overlays into `out`, which must be a
// buf_w x buf_h straight-alpha RGBA image (cleared to transparent first).
// Used by the optional GPU backend to blend overlays in a single texture pass.
void render_overlays_rgba(const Frame& f, Image* out);

} // namespace aether
