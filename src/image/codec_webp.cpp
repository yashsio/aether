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
    }
}

} // namespace

bool decode_webp_frames(const uint8_t* data, size_t size,
                        std::vector<AnimationFrame>* out, std::string* err) {
    if (!out)
        return false;
    out->clear();
    WebPBitstreamFeatures features;
    if (WebPGetFeatures(data, size, &features) != VP8_STATUS_OK ||
        !features.has_animation)
        return false;
    std::string reason;
    if (!check_dimensions(features.width, features.height, limits::kMaxImagePixels,
                          &reason, "WebP image")) {
        if (err)
            *err = reason;
        return false;
    }

    WebPAnimDecoderOptions opts;
    if (!WebPAnimDecoderOptionsInit(&opts)) {
        if (err)
            *err = "webp animation decoder init failed";
        return false;
    }
    opts.color_mode = MODE_RGBA;
    WebPData wd{data, size};
    WebPAnimDecoder* dec = WebPAnimDecoderNew(&wd, &opts);
    if (!dec) {
        if (err)
            *err = "webp animation decode failed";
        return false;
    }
    WebPAnimInfo info;
    if (!WebPAnimDecoderGetInfo(dec, &info) || info.canvas_width == 0 ||
        info.canvas_height == 0) {
        WebPAnimDecoderDelete(dec);
        if (err)
            *err = "webp animation header is invalid";
        return false;
    }
    if (!check_dimensions(static_cast<int>(info.canvas_width),
                          static_cast<int>(info.canvas_height), limits::kMaxImagePixels,
                          &reason, "WebP image")) {
        WebPAnimDecoderDelete(dec);
        if (err)
            *err = reason;
        return false;
    }
    if (info.frame_count == 0 || info.frame_count > limits::kMaxAnimFrames) {
        WebPAnimDecoderDelete(dec);
        if (err)
            *err = "WebP has too many frames (limit " +
                   std::to_string(limits::kMaxAnimFrames) + ")";
        return false;
    }
    const uint64_t total =
        static_cast<uint64_t>(info.canvas_width) * info.canvas_height * info.frame_count;
    if (total > limits::kMaxAnimPixels) {
        WebPAnimDecoderDelete(dec);
        if (err)
            *err = "WebP is too large (" + std::to_string(info.frame_count) +
                   " frames of " + std::to_string(info.canvas_width) + "x" +
                   std::to_string(info.canvas_height) + " exceed the decode limit)";
        return false;
    }

    // Read per-frame durations from the demuxer; the animation decoder
    // provides composited frames but not each frame's duration.
    std::vector<int> delays;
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

    bool ok = true;
    size_t idx = 0;
    try {
        out->reserve(info.frame_count);
        while (WebPAnimDecoderHasMoreFrames(dec)) {
            uint8_t* buf = nullptr;
            int ts = 0;
            if (!WebPAnimDecoderGetNext(dec, &buf, &ts) || !buf) {
                ok = false;
                break;
            }
            if (idx >= limits::kMaxAnimFrames) {
                ok = false;
                break;
            }
            AnimationFrame f;
            f.img = Image::create(static_cast<int>(info.canvas_width),
                                  static_cast<int>(info.canvas_height));
            const size_t n =
                static_cast<size_t>(info.canvas_width) * info.canvas_height * 4;
            std::memcpy(f.img.px.data(), buf, n);
            f.delay_ms = idx < delays.size() ? delays[idx] : 100;
            out->push_back(std::move(f));
            ++idx;
        }
    } catch (const std::bad_alloc&) {
        out->clear();
        WebPAnimDecoderDelete(dec);
        if (err)
            *err = "not enough memory to decode WebP animation";
        return false;
    } catch (const std::length_error&) {
        out->clear();
        WebPAnimDecoderDelete(dec);
        if (err)
            *err = "WebP animation is too large to decode";
        return false;
    }
    WebPAnimDecoderDelete(dec);
    if (!ok || idx == 0) {
        out->clear();
        if (err)
            *err = "webp animation decode failed";
        return false;
    }
    return true;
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
    if (ok)
        out.assign(writer.mem, writer.mem + writer.size);
    WebPMemoryWriterClear(&writer);

    if (!ok && err)
        *err = "webp encode failed";
    return out;
}

} // namespace

void register_webp_codec(std::vector<Codec>& v) {
    // Lossless encode keeps rotation-save from degrading an existing WebP.
    v.push_back({"webp", {"webp"}, decode_webp, encode_webp});
}

} // namespace aether
