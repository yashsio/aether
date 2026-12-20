#include "image/codecs.hpp"

#include <jxl/decode.h>

#include <cstring>
#include <new>
#include <stdexcept>
#include <string>

namespace aether {

namespace {

bool jxl_signature(const uint8_t* data, size_t size) {
    if (size >= 2 && data[0] == 0xFF && data[1] == 0x0A)
        return true; // raw codestream
    static const uint8_t container[12] = {0x00, 0x00, 0x00, 0x0C, 'J', 'X',
                                          'L', ' ', 0x0D, 0x0A, 0x87, 0x0A};
    return size >= 12 && std::memcmp(data, container, 12) == 0;
}

Image decode_jxl(const uint8_t* data, size_t size, std::string* err) {
    if (!jxl_signature(data, size))
        return {};

    JxlDecoder* dec = JxlDecoderCreate(nullptr);
    if (!dec) {
        if (err)
            *err = "not enough memory for JPEG XL decoder";
        return {};
    }

    const auto fail = [&](const char* msg) {
        JxlDecoderDestroy(dec);
        if (err && err->empty())
            *err = msg;
        return Image{};
    };

    // NEED_IMAGE_OUT_BUFFER is always delivered; subscribing to it is an
    // error in libjxl.
    if (JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO | JXL_DEC_FULL_IMAGE) !=
        JXL_DEC_SUCCESS)
        return fail("JPEG XL decoder setup failed");
    JxlDecoderSetUnpremultiplyAlpha(dec, JXL_TRUE);
    if (JxlDecoderSetInput(dec, data, size) != JXL_DEC_SUCCESS)
        return fail("JPEG XL input setup failed");
    JxlDecoderCloseInput(dec);

    Image img;
    bool have_info = false;
    bool have_pixels = false;
    for (;;) {
        const JxlDecoderStatus status = JxlDecoderProcessInput(dec);
        if (status == JXL_DEC_ERROR)
            return fail("JPEG XL decode failed");
        if (status == JXL_DEC_SUCCESS)
            break;
        if (status == JXL_DEC_BASIC_INFO) {
            JxlBasicInfo info{};
            if (JxlDecoderGetBasicInfo(dec, &info) != JXL_DEC_SUCCESS)
                return fail("JPEG XL header is invalid");
            if (info.xsize > static_cast<uint32_t>(limits::kMaxImageSide) ||
                info.ysize > static_cast<uint32_t>(limits::kMaxImageSide)) {
                JxlDecoderDestroy(dec);
                if (err) {
                    *err = "JPEG XL image is too large (" + std::to_string(info.xsize) +
                           "x" + std::to_string(info.ysize) +
                           " exceeds the decode limit)";
                }
                return {};
            }
            std::string reason;
            if (!check_dimensions(static_cast<int>(info.xsize),
                                  static_cast<int>(info.ysize),
                                  limits::kMaxImagePixels, &reason, "JPEG XL image")) {
                JxlDecoderDestroy(dec);
                if (err)
                    *err = reason;
                return {};
            }
            try {
                img = Image::create(static_cast<int>(info.xsize),
                                    static_cast<int>(info.ysize));
            } catch (const std::bad_alloc&) {
                return fail("not enough memory to decode JPEG XL image");
            } catch (const std::length_error&) {
                return fail("JPEG XL image is too large to decode");
            }
            have_info = true;
        } else if (status == JXL_DEC_NEED_IMAGE_OUT_BUFFER) {
            if (!have_info)
                return fail("JPEG XL bounds are missing");
            JxlPixelFormat format{4, JXL_TYPE_UINT8, JXL_LITTLE_ENDIAN, 0};
            size_t bytes = 0;
            if (JxlDecoderImageOutBufferSize(dec, &format, &bytes) != JXL_DEC_SUCCESS ||
                bytes < img.px.size())
                return fail("JPEG XL output buffer size mismatch");
            if (JxlDecoderSetImageOutBuffer(dec, &format, img.px.data(), bytes) !=
                JXL_DEC_SUCCESS)
                return fail("JPEG XL output buffer setup failed");
        } else if (status == JXL_DEC_FULL_IMAGE) {
            have_pixels = true;
            // Still-image viewer: keep only the first frame of animation.
            break;
        } else if (status == JXL_DEC_NEED_MORE_INPUT) {
            return fail("truncated JPEG XL image");
        } else {
            return fail("unexpected JPEG XL decoder state");
        }
    }

    JxlDecoderDestroy(dec);
    if (!have_pixels || img.empty()) {
        if (err && err->empty())
            *err = "JPEG XL decode failed";
        return {};
    }
    return img;
}

} // namespace

void register_jxl_codec(std::vector<Codec>& v) {
    v.push_back({"jxl", {"jxl"}, decode_jxl, nullptr, nullptr});
}

} // namespace aether
