#include "image/codecs.hpp"

#include <png.h>

#include <cstring>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

namespace aether {

std::unique_ptr<AnimationSource> open_apng_animation_source(const uint8_t* data, size_t size,
                                                            std::string* err);

namespace {

bool png_signature(const uint8_t* data, size_t size) {
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    return size >= 8 && std::memcmp(data, sig, 8) == 0;
}

Image decode_png(const uint8_t* data, size_t size, std::string* err) {
    if (!png_signature(data, size))
        return {};

    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&image, data, size)) {
        if (err && err->empty())
            *err = image.message[0] ? image.message : "png header read failed";
        png_image_free(&image);
        return {};
    }

    if (image.width > static_cast<png_uint_32>(limits::kMaxImageSide) ||
        image.height > static_cast<png_uint_32>(limits::kMaxImageSide)) {
        if (err) {
            *err = "PNG image is too large (" + std::to_string(image.width) + "x" +
                   std::to_string(image.height) + " exceeds the decode limit)";
        }
        png_image_free(&image);
        return {};
    }
    std::string reason;
    if (!check_dimensions(static_cast<int>(image.width), static_cast<int>(image.height),
                          limits::kMaxImagePixels, &reason, "PNG image")) {
        if (err)
            *err = reason;
        png_image_free(&image);
        return {};
    }

    image.format = PNG_FORMAT_RGBA;
    try {
        Image img = Image::create(static_cast<int>(image.width),
                                  static_cast<int>(image.height));
        if (!png_image_finish_read(&image, nullptr, img.px.data(), 0, nullptr)) {
            if (err && err->empty())
                *err = image.message[0] ? image.message : "png decode failed";
            png_image_free(&image);
            return {};
        }
        png_image_free(&image);
        return img;
    } catch (const std::bad_alloc&) {
        png_image_free(&image);
        if (err)
            *err = "not enough memory to decode PNG image";
        return {};
    } catch (const std::length_error&) {
        png_image_free(&image);
        if (err)
            *err = "PNG image is too large to decode";
        return {};
    }
}

std::vector<uint8_t> encode_png(const Image& img, std::string* err) {
    if (img.empty())
        return {};

    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = static_cast<png_uint_32>(img.w);
    image.height = static_cast<png_uint_32>(img.h);
    image.format = PNG_FORMAT_RGBA;

    png_alloc_size_t size = 0;
    if (!png_image_write_to_memory(&image, nullptr, &size, 0, img.px.data(), 0, nullptr) ||
        size == 0) {
        if (err)
            *err = image.message[0] ? image.message : "png encode failed";
        return {};
    }
    std::vector<uint8_t> out;
    try {
        out.resize(size);
    } catch (const std::bad_alloc&) {
        if (err)
            *err = "not enough memory to encode PNG image";
        return {};
    }
    png_alloc_size_t written = size;
    if (!png_image_write_to_memory(&image, out.data(), &written, 0, img.px.data(), 0,
                                   nullptr)) {
        if (err)
            *err = image.message[0] ? image.message : "png encode failed";
        return {};
    }
    out.resize(written);
    return out;
}

} // namespace

void register_libpng_codec(std::vector<Codec>& v) {
    v.push_back({"png", {"png"}, decode_png, encode_png,
                 open_apng_animation_source});
}

} // namespace aether
