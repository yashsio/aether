#include "image/codecs.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

// nanosvg is third-party code; keep -Wall -Wextra noise out of our build.
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif

#define NANOSVG_IMPLEMENTATION
#include "nanosvg/nanosvg.h"

#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvg/nanosvgrast.h"

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace aether {

#ifdef AETHER_RSVG
bool rasterize_svg_rsvg(const uint8_t* data, size_t size, double scale, Image* out,
                        std::string* err);
#endif

namespace {

// Rasterized SVGs are fixed-size bitmaps; cap the long edge so a hostile
// document (width="1000000") cannot force a huge allocation.
constexpr double kMaxSvgSide = 4096.0;

// Cheap sniff so we don't hand every non-SVG file to the XML parser.
bool looks_like_svg(const uint8_t* data, size_t size) {
    size_t i = 0;
    if (size >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF)
        i = 3; // UTF-8 BOM
    while (i < size && (data[i] == ' ' || data[i] == '\t' || data[i] == '\r' ||
                        data[i] == '\n'))
        ++i;
    if (i >= size || data[i] != '<')
        return false;
    // The root can follow an XML declaration, comments or a doctype.
    const size_t end = std::min(size, i + 4096);
    for (size_t j = i; j + 4 <= end; ++j) {
        const unsigned char a = data[j + 1] | 0x20u;
        const unsigned char b = data[j + 2] | 0x20u;
        const unsigned char c = data[j + 3] | 0x20u;
        if (data[j] == '<' && a == 's' && b == 'v' && c == 'g')
            return true;
    }
    return false;
}

Image rasterize_svg_impl(const uint8_t* data, size_t size, double zoom,
                         std::string* err) {
    if (!data || size == 0 || !looks_like_svg(data, size))
        return {};
    try {
#ifdef AETHER_RSVG
        // Prefer the full system SVG renderer; the built-in nanosvg path stays
        // available as a fallback for documents librsvg rejects.
        Image rsvg_img;
        std::string rsvg_err;
        if (rasterize_svg_rsvg(data, size, zoom, &rsvg_img, &rsvg_err) &&
            !rsvg_img.empty())
            return rsvg_img;
#endif

        // nsvgParse() mutates its input and requires a NUL terminator.
        std::vector<char> text(data, data + size);
        text.push_back('\0');

        NSVGimage* parsed = nsvgParse(text.data(), "px", 96.0f);
        if (!parsed) {
            if (err && err->empty())
                *err = "invalid svg";
            return {};
        }
        const std::unique_ptr<NSVGimage, void (*)(NSVGimage*)> svg(parsed, nsvgDelete);

        double fw = svg->width;
        double fh = svg->height;
        if (!(fw > 0.0) || !(fh > 0.0) || !std::isfinite(fw) || !std::isfinite(fh))
            fw = fh = 512.0; // no usable size or viewBox: pick a sane default

        if (!(zoom > 0.0) || !std::isfinite(zoom))
            zoom = 1.0;
        const double scale = std::min(zoom, kMaxSvgSide / std::max(fw, fh));
        const auto dim = [](double v) {
            return std::max(1, static_cast<int>(std::min(kMaxSvgSide, std::ceil(v))));
        };
        const int w = dim(fw * scale);
        const int h = dim(fh * scale);

        NSVGrasterizer* rast = nsvgCreateRasterizer();
        if (!rast) {
            if (err && err->empty())
                *err = "svg rasterizer init failed";
            return {};
        }
        const std::unique_ptr<NSVGrasterizer, void (*)(NSVGrasterizer*)> guard(
            rast, nsvgDeleteRasterizer);

        std::string reason;
        if (!check_dimensions(w, h, limits::kMaxImagePixels, &reason, "SVG image")) {
            if (err)
                *err = reason;
            return {};
        }
        Image img = Image::create(w, h);
        nsvgRasterize(rast, svg.get(), 0.0f, 0.0f, static_cast<float>(scale), img.px.data(),
                      w, h, w * 4);
        return img;
    } catch (const std::bad_alloc&) {
        if (err)
            *err = "not enough memory to rasterize SVG";
        return {};
    } catch (const std::length_error&) {
        if (err)
            *err = "SVG is too large to rasterize";
        return {};
    } catch (const std::exception& e) {
        if (err)
            *err = e.what();
        return {};
    } catch (...) {
        if (err)
            *err = "could not rasterize SVG";
        return {};
    }
}

Image decode_svg(const uint8_t* data, size_t size, std::string* err) {
    return rasterize_svg_impl(data, size, 1.0, err);
}

} // namespace

bool is_svg_data(const uint8_t* data, size_t size) {
    return looks_like_svg(data, size);
}

bool rasterize_svg(const uint8_t* data, size_t size, double scale, Image* out,
                   std::string* err) {
    if (!out)
        return false;
    Image img = rasterize_svg_impl(data, size, scale, err);
    if (img.empty())
        return false;
    *out = std::move(img);
    return true;
}

void register_svg_codec(std::vector<Codec>& v) {
    // SVG is vector: there is no lossless way to write it back in place, so
    // encode is intentionally null (the app saves rotations to a PNG sibling).
    v.push_back({"svg", {"svg"}, decode_svg, nullptr, nullptr});
}

} // namespace aether
