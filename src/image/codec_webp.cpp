#include "image/codecs.hpp"

#include <webp/decode.h>
#include <webp/demux.h>
#include <webp/encode.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

namespace aether {

namespace {

Image decode_webp(const uint8_t* data, size_t size, std::string* err) {
    WebPBitstreamFeatures features;
    if (WebPGetFeatures(data, size, &features) != VP8_STATUS_OK) {
        // Not WebP data: leave *err untouched for the next codec / fallback.
        return {};
    }
    std::string reason;
    if (!check_dimensions(features.width, features.height, limits::kMaxImagePixels, &reason,
                          "WebP image")) {
        if (err)
            *err = reason;
        return {};
    }

    int w = 0, h = 0;
    uint8_t* rgba = WebPDecodeRGBA(data, size, &w, &h);
    if (!rgba) {
        if (err && err->empty())
            *err = "webp decode failed";
        return {};
    }
    if (w != features.width || h != features.height ||
        !check_dimensions(w, h, limits::kMaxImagePixels, &reason, "WebP image")) {
        WebPFree(rgba);
        if (err)
            *err = reason.empty() ? "webp decoded dimensions do not match its header"
                                  : reason;
        return {};
    }

    try {
        Image img = Image::create(w, h);
        std::memcpy(img.px.data(), rgba, img.px.size());
        WebPFree(rgba);
        return img;
    } catch (const std::bad_alloc&) {
        WebPFree(rgba);
        if (err)
            *err = "not enough memory to decode WebP image";
        return {};
    } catch (const std::length_error&) {
        WebPFree(rgba);
        if (err)
            *err = "WebP image is too large to decode";
        return {};
    } catch (const std::exception& e) {
        WebPFree(rgba);
        if (err)
            *err = e.what();
        return {};
    } catch (...) {
        WebPFree(rgba);
        if (err)
            *err = "webp decode failed";
        return {};
    }
}

} // namespace

namespace {

class WebPSource : public AnimationSource {
public:
    WebPSource(const uint8_t* data, size_t size, const WebPAnimInfo& info,
               std::vector<int> delays)
        : mData{data, size},
          mInfo(info),
          mDelays(std::move(delays)),
          mW(static_cast<int>(info.canvas_width)),
          mH(static_cast<int>(info.canvas_height)) {
        WebPAnimDecoderOptions opts;
        if (!WebPAnimDecoderOptionsInit(&opts)) {
            mDec = nullptr;
            return;
        }
        opts.color_mode = MODE_RGBA;
        mDec = WebPAnimDecoderNew(&mData, &opts);
    }

    ~WebPSource() override {
        if (mDec)
            WebPAnimDecoderDelete(mDec);
    }

    int frame_count() const override { return static_cast<int>(mInfo.frame_count); }

    bool restart() override {
        if (!mDec)
            return false;
        WebPAnimDecoderReset(mDec);
        mIndex = 0;
        return true;
    }

    bool next(AnimationFrame* out, std::string* err) override {
        if (!out) {
            if (err)
                *err = "invalid animation output";
            return false;
        }
        if (!mDec) {
            if (err)
                *err = "webp animation decoder is not ready";
            return false;
        }
        if (mIndex >= mInfo.frame_count)
            return false; // end of animation; *err untouched

        uint8_t* buf = nullptr;
        int ts = 0;
        if (!WebPAnimDecoderGetNext(mDec, &buf, &ts) || !buf) {
            if (err)
                *err = "webp animation decode failed";
            return false;
        }
        try {
            AnimationFrame f;
            f.img = Image::create(mW, mH);
            const size_t n = static_cast<size_t>(mW) * mH * 4;
            std::memcpy(f.img.px.data(), buf, n);
            f.delay_ms = mIndex < mDelays.size() ? mDelays[mIndex] : 100;
            ++mIndex;
            *out = std::move(f);
            return true;
        } catch (const std::bad_alloc&) {
            if (err)
                *err = "not enough memory to decode WebP animation";
            return false;
        } catch (const std::length_error&) {
            if (err)
                *err = "WebP animation is too large to decode";
            return false;
        } catch (const std::exception& e) {
            if (err)
                *err = e.what();
            return false;
        } catch (...) {
            if (err)
                *err = "webp animation decode failed";
            return false;
        }
    }

    size_t memory_bytes() const override {
        return mDelays.capacity() * sizeof(int) +
               static_cast<size_t>(mW) * mH * 4;
    }

private:
    WebPData mData;
    WebPAnimInfo mInfo;
    std::vector<int> mDelays;
    WebPAnimDecoder* mDec = nullptr;
    int mW, mH;
    size_t mIndex = 0;
};

} // namespace

std::unique_ptr<AnimationSource> open_webp_animation_source(const uint8_t* data,
                                                            size_t size,
                                                            std::string* err) {
    if (size < 12 || std::memcmp(data, "RIFF", 4) != 0 ||
        std::memcmp(data + 8, "WEBP", 4) != 0)
        return nullptr;

    WebPBitstreamFeatures features;
    if (WebPGetFeatures(data, size, &features) != VP8_STATUS_OK)
        return nullptr;
    if (!features.has_animation)
        return nullptr;

    std::string reason;
    if (!check_dimensions(features.width, features.height, limits::kMaxImagePixels,
                          &reason, "WebP image")) {
        if (err)
            *err = reason;
        return nullptr;
    }

    WebPData wd{data, size};
    WebPAnimDecoderOptions opts;
    if (!WebPAnimDecoderOptionsInit(&opts)) {
        if (err)
            *err = "webp animation decoder init failed";
        return nullptr;
    }
    opts.color_mode = MODE_RGBA;
    WebPAnimDecoder* dec = WebPAnimDecoderNew(&wd, &opts);
    if (!dec) {
        if (err)
            *err = "webp animation decode failed";
        return nullptr;
    }
    WebPAnimInfo info;
    if (!WebPAnimDecoderGetInfo(dec, &info) || info.canvas_width == 0 ||
        info.canvas_height == 0) {
        WebPAnimDecoderDelete(dec);
        if (err)
            *err = "webp animation header is invalid";
        return nullptr;
    }
    WebPAnimDecoderDelete(dec);

    if (!check_dimensions(static_cast<int>(info.canvas_width),
                          static_cast<int>(info.canvas_height), limits::kMaxImagePixels,
                          &reason, "WebP image")) {
        if (err)
            *err = reason;
        return nullptr;
    }
    if (info.frame_count == 0 || info.frame_count > limits::kMaxAnimFrames) {
        if (err)
            *err = "WebP has too many frames (limit " +
                   std::to_string(limits::kMaxAnimFrames) + ")";
        return nullptr;
    }
    const uint64_t total =
        static_cast<uint64_t>(info.canvas_width) * info.canvas_height * info.frame_count;
    if (total > limits::kMaxAnimPixels) {
        if (err)
            *err = "WebP is too large (" + std::to_string(info.frame_count) +
                   " frames of " + std::to_string(info.canvas_width) + "x" +
                   std::to_string(info.canvas_height) + " exceed the decode limit)";
        return nullptr;
    }

    // The animation decoder provides composited frames but not per-frame
    // durations, so read those from the demuxer once.
    std::vector<int> delays;
    try {
        if (WebPDemuxer* dem = WebPDemux(&wd)) {
            delays.reserve(info.frame_count);
            WebPIterator it;
            if (WebPDemuxGetFrame(dem, 1, &it)) {
                do {
                    delays.push_back(std::max(10, it.duration));
                } while (WebPDemuxNextFrame(&it));
                WebPDemuxReleaseIterator(&it);
            }
            WebPDemuxDelete(dem);
        }
        auto source = std::make_unique<WebPSource>(data, size, info, std::move(delays));
        if (!source->restart()) {
            if (err)
                *err = "webp animation decoder is not ready";
            return nullptr;
        }
        return source;
    } catch (const std::bad_alloc&) {
        if (err)
            *err = "not enough memory to decode WebP animation";
        return nullptr;
    } catch (const std::length_error&) {
        if (err)
            *err = "WebP animation is too large to decode";
        return nullptr;
    } catch (const std::exception& e) {
        if (err)
            *err = e.what();
        return nullptr;
    } catch (...) {
        if (err)
            *err = "webp animation decode failed";
        return nullptr;
    }
}

bool decode_webp_frames(const uint8_t* data, size_t size,
                        std::vector<AnimationFrame>* out, std::string* err) {
    if (!out)
        return false;
    out->clear();
    std::unique_ptr<AnimationSource> source = open_webp_animation_source(data, size, err);
    if (!source) {
        if (err && err->empty())
            *err = "not a webp animation";
        return false;
    }
    return decode_all_frames(source.get(), out, err);
}

namespace {

std::vector<uint8_t> encode_webp(const Image& img, std::string* err) {
    if (img.empty())
        return {};

    WebPConfig config;
    if (!WebPConfigInit(&config)) {
        if (err)
            *err = "webp encoder init failed";
        return {};
    }
    config.lossless = 1;
    config.quality = 75; // effort/size knob; lossless is still bit-exact
    config.exact = 1;    // preserve RGB in fully transparent pixels

    WebPPicture picture;
    if (!WebPPictureInit(&picture)) {
        if (err)
            *err = "webp picture init failed";
        return {};
    }
    picture.width = img.w;
    picture.height = img.h;
    picture.use_argb = 1;
    if (!WebPPictureImportRGBA(&picture, img.px.data(), img.w * 4)) {
        WebPPictureFree(&picture);
        if (err)
            *err = "webp import failed";
        return {};
    }

    WebPMemoryWriter writer;
    WebPMemoryWriterInit(&writer);
    picture.writer = WebPMemoryWrite;
    picture.custom_ptr = &writer;

    const int ok = WebPEncode(&config, &picture);
    WebPPictureFree(&picture);

    std::vector<uint8_t> out;
    if (ok && writer.size > 0 && writer.mem) {
        try {
            out.assign(writer.mem, writer.mem + writer.size);
        } catch (const std::bad_alloc&) {
            WebPMemoryWriterClear(&writer);
            if (err)
                *err = "not enough memory to encode WebP image";
            return {};
        } catch (const std::length_error&) {
            WebPMemoryWriterClear(&writer);
            if (err)
                *err = "WebP image is too large to encode";
            return {};
        } catch (...) {
            WebPMemoryWriterClear(&writer);
            if (err)
                *err = "webp encode failed";
            return {};
        }
    }
    WebPMemoryWriterClear(&writer);

    if ((!ok || out.empty()) && err)
        *err = "webp encode failed";
    return out;
}

} // namespace

void register_webp_codec(std::vector<Codec>& v) {
    // Lossless encode keeps rotation-save from degrading an existing WebP.
    v.push_back({"webp", {"webp"}, decode_webp, encode_webp,
                 open_webp_animation_source});
}

} // namespace aether
