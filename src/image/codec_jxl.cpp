#include "image/codecs.hpp"

#include <jxl/decode.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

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
                bytes != img.px.size())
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

// Streams a JPEG XL animation. libjxl does not expose a frame count in the
// header, so frame_count() is 0 (unknown) and playback runs until the decoder
// reports the end. Coalescing stays enabled (the default), so each decoded
// frame is a full canvas composite.
class JxlAnimationSource : public AnimationSource {
public:
    JxlAnimationSource(JxlDecoder* dec, const JxlBasicInfo& info,
                       const uint8_t* data, size_t size)
        : mDec(dec), mInfo(info), mData(data), mSize(size) {}
    ~JxlAnimationSource() override { JxlDecoderDestroy(mDec); }
    JxlAnimationSource(const JxlAnimationSource&) = delete;
    JxlAnimationSource& operator=(const JxlAnimationSource&) = delete;

    int frame_count() const override { return 0; }

    bool next(AnimationFrame* out, std::string* err) override {
        if (!out)
            return false;
        for (;;) {
            const JxlDecoderStatus status = JxlDecoderProcessInput(mDec);
            switch (status) {
            case JXL_DEC_ERROR:
                if (err)
                    *err = "JPEG XL animation decode failed";
                return false;
            case JXL_DEC_SUCCESS:
                return false; // end of animation, err stays empty
            case JXL_DEC_FRAME: {
                JxlFrameHeader header{};
                if (JxlDecoderGetFrameHeader(mDec, &header) != JXL_DEC_SUCCESS) {
                    if (err)
                        *err = "JPEG XL frame header is invalid";
                    return false;
                }
                mDelayMs = frame_delay_ms(header.duration, mInfo);
                continue;
            }
            case JXL_DEC_NEED_IMAGE_OUT_BUFFER: {
                JxlPixelFormat format{4, JXL_TYPE_UINT8, JXL_LITTLE_ENDIAN, 0};
                size_t bytes = 0;
                if (JxlDecoderImageOutBufferSize(mDec, &format, &bytes) !=
                    JXL_DEC_SUCCESS) {
                    if (err)
                        *err = "JPEG XL output buffer size is unavailable";
                    return false;
                }
                const size_t expected =
                    static_cast<size_t>(mInfo.xsize) * mInfo.ysize * 4;
                if (bytes != expected) {
                    if (err)
                        *err = "JPEG XL animation frame size mismatch";
                    return false;
                }
                try {
                    mBuf.resize(bytes);
                } catch (const std::bad_alloc&) {
                    if (err)
                        *err = "not enough memory to decode JPEG XL animation";
                    return false;
                } catch (const std::length_error&) {
                    if (err)
                        *err = "JPEG XL animation frame is too large";
                    return false;
                }
                if (JxlDecoderSetImageOutBuffer(mDec, &format, mBuf.data(),
                                               mBuf.size()) != JXL_DEC_SUCCESS) {
                    if (err)
                        *err = "JPEG XL output buffer setup failed";
                    return false;
                }
                continue;
            }
            case JXL_DEC_FULL_IMAGE: {
                std::string reason;
                if (!check_dimensions(static_cast<int>(mInfo.xsize),
                                      static_cast<int>(mInfo.ysize),
                                      limits::kMaxImagePixels, &reason,
                                      "JPEG XL image")) {
                    if (err)
                        *err = reason;
                    return false;
                }
                mTotalPixels +=
                    static_cast<uint64_t>(mInfo.xsize) * mInfo.ysize;
                if (mTotalPixels > limits::kMaxAnimPixels) {
                    if (err)
                        *err = "animation is too large";
                    return false;
                }
                try {
                    Image img = Image::create(static_cast<int>(mInfo.xsize),
                                              static_cast<int>(mInfo.ysize));
                    std::memcpy(img.px.data(), mBuf.data(), img.px.size());
                    out->img = std::move(img);
                    out->delay_ms = mDelayMs;
                    return true;
                } catch (const std::bad_alloc&) {
                    if (err)
                        *err = "not enough memory to decode JPEG XL image";
                    return false;
                } catch (const std::length_error&) {
                    if (err)
                        *err = "JPEG XL image is too large to decode";
                    return false;
                }
            }
            case JXL_DEC_NEED_MORE_INPUT:
                if (err)
                    *err = "truncated JPEG XL animation";
                return false;
            default:
                continue; // BASIC_INFO after a restart, or other events
            }
        }
    }

    bool restart() override {
        JxlDecoderRewind(mDec);
        if (JxlDecoderSetInput(mDec, mData, mSize) != JXL_DEC_SUCCESS)
            return false;
        JxlDecoderCloseInput(mDec);
        mTotalPixels = 0;
        return true;
    }

private:
    static int frame_delay_ms(uint32_t duration, const JxlBasicInfo& info) {
        if (duration == 0 || info.animation.tps_numerator == 0)
            return 100;
        const long double ms = static_cast<long double>(duration) * 1000.0L *
                               info.animation.tps_denominator /
                               info.animation.tps_numerator;
        if (ms < 10.0L)
            return 10;
        if (ms > 60000.0L)
            return 60000;
        return static_cast<int>(ms);
    }

    JxlDecoder* mDec;
    JxlBasicInfo mInfo;
    const uint8_t* mData;
    size_t mSize;
    std::vector<uint8_t> mBuf;
    int mDelayMs = 100;
    uint64_t mTotalPixels = 0;
};

std::unique_ptr<AnimationSource> open_jxl_animation_source(const uint8_t* data,
                                                           size_t size,
                                                           std::string* err) {
    if (!jxl_signature(data, size))
        return nullptr;
    JxlDecoder* dec = JxlDecoderCreate(nullptr);
    if (!dec)
        return nullptr;
    // NEED_IMAGE_OUT_BUFFER is always delivered; subscribing to it is an
    // error in libjxl.
    if (JxlDecoderSubscribeEvents(dec, JXL_DEC_BASIC_INFO | JXL_DEC_FRAME |
                                         JXL_DEC_FULL_IMAGE) != JXL_DEC_SUCCESS ||
        JxlDecoderSetUnpremultiplyAlpha(dec, JXL_TRUE) != JXL_DEC_SUCCESS) {
        JxlDecoderDestroy(dec);
        return nullptr;
    }
    if (JxlDecoderSetInput(dec, data, size) != JXL_DEC_SUCCESS) {
        JxlDecoderDestroy(dec);
        return nullptr;
    }
    JxlDecoderCloseInput(dec);

    // Read only the header: the loader positions the source after frame 0.
    for (;;) {
        const JxlDecoderStatus status = JxlDecoderProcessInput(dec);
        if (status == JXL_DEC_BASIC_INFO) {
            JxlBasicInfo info{};
            if (JxlDecoderGetBasicInfo(dec, &info) != JXL_DEC_SUCCESS ||
                !info.have_animation) {
                JxlDecoderDestroy(dec);
                return nullptr;
            }
            std::string reason;
            if (info.xsize > static_cast<uint32_t>(limits::kMaxImageSide) ||
                info.ysize > static_cast<uint32_t>(limits::kMaxImageSide)) {
                JxlDecoderDestroy(dec);
                if (err && err->empty())
                    *err = "JPEG XL image is too large (" + std::to_string(info.xsize) +
                           "x" + std::to_string(info.ysize) +
                           " exceeds the decode limit)";
                return nullptr;
            }
            if (!check_dimensions(static_cast<int>(info.xsize),
                                  static_cast<int>(info.ysize),
                                  limits::kMaxImagePixels, &reason,
                                  "JPEG XL image")) {
                JxlDecoderDestroy(dec);
                if (err && err->empty())
                    *err = reason;
                return nullptr;
            }
            return std::make_unique<JxlAnimationSource>(dec, info, data, size);
        }
        if (status == JXL_DEC_ERROR || status == JXL_DEC_NEED_MORE_INPUT ||
            status == JXL_DEC_SUCCESS) {
            JxlDecoderDestroy(dec);
            return nullptr;
        }
    }
}

} // namespace

void register_jxl_codec(std::vector<Codec>& v) {
    v.push_back({"jxl", {"jxl"}, decode_jxl, nullptr, open_jxl_animation_source});
}

} // namespace aether
