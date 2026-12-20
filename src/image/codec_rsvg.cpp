#include "image/codecs.hpp"

#include <cairo.h>
#include <librsvg/rsvg.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>

namespace aether {

namespace {

constexpr double kMaxSvgSide = 4096.0;

Image rasterize_rsvg_impl(const uint8_t* data, size_t size, double zoom,
                          std::string* err) {
    if (!is_svg_data(data, size))
        return {};

    GError* gerr = nullptr;
    RsvgHandle* handle = rsvg_handle_new_from_data(data, size, &gerr);
    if (!handle) {
        if (err && err->empty())
            *err = gerr && gerr->message ? gerr->message : "invalid svg";
        if (gerr)
            g_error_free(gerr);
        return {};
    }

    double fw = 0.0, fh = 0.0;
    if (!rsvg_handle_get_intrinsic_size_in_pixels(handle, &fw, &fh) ||
        !(fw > 0.0) || !(fh > 0.0) || !std::isfinite(fw) || !std::isfinite(fh)) {
        fw = fh = 512.0;
    }
    if (!(zoom > 0.0) || !std::isfinite(zoom))
        zoom = 1.0;
    const double scale = std::min(zoom, kMaxSvgSide / std::max(fw, fh));
    const auto dim = [](double v) {
        return std::max(1, static_cast<int>(std::min(kMaxSvgSide, std::ceil(v))));
    };
    const int w = dim(fw * scale);
    const int h = dim(fh * scale);
    std::string reason;
    if (!check_dimensions(w, h, limits::kMaxImagePixels, &reason, "SVG image")) {
        g_object_unref(handle);
        if (gerr)
            g_error_free(gerr);
        if (err)
            *err = reason;
        return {};
    }

    cairo_surface_t* surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        g_object_unref(handle);
        if (gerr)
            g_error_free(gerr);
        if (err && err->empty())
            *err = "SVG raster surface allocation failed";
        return {};
    }
    cairo_t* cr = cairo_create(surface);
    cairo_scale(cr, scale, scale);
    const RsvgRectangle viewport{0.0, 0.0, fw, fh};
    const gboolean rendered =
        rsvg_handle_render_document(handle, cr, &viewport, &gerr);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    g_object_unref(handle);

    if (!rendered) {
        cairo_surface_destroy(surface);
        if (err && err->empty())
            *err = gerr && gerr->message ? gerr->message : "svg rasterization failed";
        if (gerr)
            g_error_free(gerr);
        return {};
    }
    if (gerr)
        g_error_free(gerr);

    try {
        Image img = Image::create(w, h);
        const unsigned char* src = cairo_image_surface_get_data(surface);
        const int stride = cairo_image_surface_get_stride(surface);
        // CAIRO_FORMAT_ARGB32 is premultiplied and stored native-endian as
        // B,G,R,A bytes on the little-endian platforms this viewer targets.
        for (int y = 0; y < h; ++y) {
            const unsigned char* srow = src + static_cast<size_t>(y) * stride;
            uint8_t* drow = img.row(y);
            for (int x = 0; x < w; ++x) {
                const unsigned char b = srow[x * 4];
                const unsigned char g = srow[x * 4 + 1];
                const unsigned char r = srow[x * 4 + 2];
                const unsigned a = srow[x * 4 + 3];
                drow[x * 4] = a ? static_cast<uint8_t>((r * 255 + a / 2) / a) : 0;
                drow[x * 4 + 1] = a ? static_cast<uint8_t>((g * 255 + a / 2) / a) : 0;
                drow[x * 4 + 2] = a ? static_cast<uint8_t>((b * 255 + a / 2) / a) : 0;
                drow[x * 4 + 3] = a;
            }
        }
        cairo_surface_destroy(surface);
        return img;
    } catch (const std::bad_alloc&) {
        cairo_surface_destroy(surface);
        if (err)
            *err = "not enough memory to rasterize SVG";
        return {};
    } catch (const std::length_error&) {
        cairo_surface_destroy(surface);
        if (err)
            *err = "SVG image is too large to rasterize";
        return {};
    }
}

Image decode_svg(const uint8_t* data, size_t size, std::string* err) {
    return rasterize_rsvg_impl(data, size, 1.0, err);
}

} // namespace

bool rasterize_svg_rsvg(const uint8_t* data, size_t size, double scale, Image* out,
                        std::string* err) {
    if (!out)
        return false;
    Image img = rasterize_rsvg_impl(data, size, scale, err);
    if (img.empty())
        return false;
    *out = std::move(img);
    return true;
}

void register_rsvg_codec(std::vector<Codec>& v) {
    v.push_back({"svg", {"svg"}, decode_svg, nullptr, nullptr});
}

} // namespace aether
