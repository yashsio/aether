#pragma once

#include "image/image.hpp"
#include "text/text.hpp"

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
    const std::vector<Image>* mips = nullptr;
    const Font* font = nullptr;

    int log_w = 0, log_h = 0;
    double buf_scale = 1.0;
    int buf_w = 0, buf_h = 0;

    double scale = 1.0;
    double offx = 0.0, offy = 0.0;

    std::string meta;   // empty = hidden
    std::string help;   // empty = hidden
    std::string status; // empty = hidden
};

// Compose into `px` (XRGB8888, buf_w * buf_h, tightly packed, top-left origin).
void render_frame(const Frame& f, uint32_t* px);

// Render only the metadata/help/status overlays into `out`, which must be a
// buf_w x buf_h straight-alpha RGBA image (cleared to transparent first).
// Used by the optional GPU backend to blend overlays in a single texture pass.
void render_overlays_rgba(const Frame& f, Image* out);

} // namespace aether
