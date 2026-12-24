#include "image/codecs.hpp"

#include <png.h>

#include <cstdint>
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

    const int w = static_cast<int>(image.width);
    const int h = static_cast<int>(image.height);
    // The simplified API's 8-bit read path converts 16-bit samples assuming
    // they are linear, which brightens ordinary sRGB-encoded 16-bit PNGs.
    // Aether never converts implicitly (embedded ICC is applied by the
    // loader), so read 16-bit files raw and reduce them like stb does.
    const bool sixteen_bit = (image.format & PNG_FORMAT_FLAG_LINEAR) != 0;
    image.format = sixteen_bit ? PNG_FORMAT_RGBA | PNG_FORMAT_FLAG_LINEAR
                               : PNG_FORMAT_RGBA;
    try {
        if (sixteen_bit) {
            std::vector<uint16_t> raw(static_cast<size_t>(w) * h * 4);
            if (!png_image_finish_read(&image, nullptr, raw.data(), 0, nullptr)) {
                if (err && err->empty())
                    *err = image.message[0] ? image.message : "png decode failed";
                png_image_free(&image);
                return {};
            }
            png_image_free(&image);
            Image img = Image::create(w, h);
            for (size_t i = 0; i < img.px.size(); ++i)
                img.px[i] = static_cast<uint8_t>(raw[i] >> 8);
            return img;
        }
        Image img = Image::create(w, h);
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
    } catch (const std::exception& e) {
        png_image_free(&image);
        if (err)
            *err = e.what();
        return {};
    } catch (...) {
        png_image_free(&image);
        if (err)
            *err = "png decode failed";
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
    try {
        std::vector<uint8_t> out;
        out.resize(size);
        png_alloc_size_t written = size;
        if (!png_image_write_to_memory(&image, out.data(), &written, 0, img.px.data(), 0,
                                       nullptr)) {
            if (err)
                *err = image.message[0] ? image.message : "png encode failed";
            return {};
        }
        out.resize(written);
        return out;
    } catch (const std::bad_alloc&) {
        if (err)
            *err = "not enough memory to encode PNG image";
        return {};
    } catch (const std::length_error&) {
        if (err)
            *err = "PNG image is too large to encode";
        return {};
    } catch (const std::exception& e) {
        if (err)
            *err = e.what();
        return {};
    } catch (...) {
        if (err)
            *err = "png encode failed";
        return {};
    }
}

} // namespace

void register_libpng_codec(std::vector<Codec>& v) {
    v.push_back({"png", {"png"}, decode_png, encode_png,
                 open_apng_animation_source});
}

} // namespace aether
