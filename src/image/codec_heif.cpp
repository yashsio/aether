#include "image/codecs.hpp"

#include <libheif/heif.h>

#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace aether {

namespace {

bool heif_signature(const uint8_t* data, size_t size) {
    if (size < 12 || std::memcmp(data + 4, "ftyp", 4) != 0)
        return false;
    // Common HEIF/AVIF major brands and compatible brands. Accepting any
    // ISO-BMFF file with ftyp is fine here because libheif validates it.
    return true;
}

Image decode_heif(const uint8_t* data, size_t size, std::string* err) {
    if (!heif_signature(data, size))
        return {};

    heif_context* ctx = heif_context_alloc();
    if (!ctx) {
        if (err)
            *err = "not enough memory for HEIF decoder";
        return {};
    }
    // libheif error messages can live inside the context; copy them before
    // freeing it (and before releasing the handle that produced them).
    const auto fail = [&](std::string msg) {
        if (err && err->empty())
            *err = std::move(msg);
        heif_context_free(ctx);
        return Image{};
    };

    heif_error e = heif_context_read_from_memory_without_copy(ctx, data, size, nullptr);
    if (e.code != heif_error_Ok)
        return fail(e.message ? e.message : "HEIF read failed");

    heif_image_handle* handle = nullptr;
    e = heif_context_get_primary_image_handle(ctx, &handle);
    if (e.code != heif_error_Ok || !handle)
        return fail(e.message ? e.message : "HEIF has no primary image");

    const int w = heif_image_handle_get_width(handle);
    const int h = heif_image_handle_get_height(handle);
    std::string reason;
    if (!check_dimensions(w, h, limits::kMaxImagePixels, &reason, "HEIF image")) {
        heif_image_handle_release(handle);
        heif_context_free(ctx);
        if (err)
            *err = reason;
        return {};
    }

    heif_image* decoded = nullptr;
    e = heif_decode_image(handle, &decoded, heif_colorspace_RGB,
                          heif_chroma_interleaved_RGBA, nullptr);
    std::string decode_error = e.message ? e.message : "HEIF decode failed";
    heif_image_handle_release(handle);
    if (e.code != heif_error_Ok || !decoded)
        return fail(std::move(decode_error));

    int stride = 0;
    const uint8_t* plane =
        heif_image_get_plane_readonly(decoded, heif_channel_interleaved, &stride);
    if (!plane || stride < w * 4) {
        heif_image_release(decoded);
        return fail("HEIF image plane is unavailable");
    }

    try {
        Image img = Image::create(w, h);
        for (int y = 0; y < h; ++y)
            std::memcpy(img.row(y), plane + static_cast<size_t>(y) * stride,
                        static_cast<size_t>(w) * 4);
        heif_image_release(decoded);
        heif_context_free(ctx);
        return img;
    } catch (const std::bad_alloc&) {
        heif_image_release(decoded);
        heif_context_free(ctx);
        if (err)
            *err = "not enough memory to decode HEIF image";
        return {};
    } catch (const std::length_error&) {
        heif_image_release(decoded);
        heif_context_free(ctx);
        if (err)
            *err = "HEIF image is too large to decode";
        return {};
    }
}

} // namespace

void register_heif_codec(std::vector<Codec>& v) {
    v.push_back({"heif", {"heic", "heif", "avif"}, decode_heif, nullptr, nullptr});
}

} // namespace aether
