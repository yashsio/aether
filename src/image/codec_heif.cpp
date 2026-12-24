#include "image/codecs.hpp"

#include <libheif/heif.h>
#include <libheif/heif_sequences.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace aether {

namespace {

bool is_heif_brand(const uint8_t* p) {
    static const char* const kBrands[] = {
        "heic", "heix", "hevc", "hevx", "heim", "heis", "hevm", "hevs",
        "heif", "mif1", "msf1", "avif", "avis", "avio",
    };
    for (const char* brand : kBrands)
        if (std::memcmp(p, brand, 4) == 0)
            return true;
    return false;
}

bool heif_signature(const uint8_t* data, size_t size) {
    if (!data || size < 12 || std::memcmp(data + 4, "ftyp", 4) != 0)
        return false;
    if (is_heif_brand(data + 8))
        return true;
    // Check the compatible brands list inside the ftyp box; ordinary MP4
    // files with ftyp/mp42 must not reach libheif.
    const uint32_t box_size = (static_cast<uint32_t>(data[0]) << 24) |
                              (static_cast<uint32_t>(data[1]) << 16) |
                              (static_cast<uint32_t>(data[2]) << 8) |
                              static_cast<uint32_t>(data[3]);
    size_t end = size;
    if (box_size >= 16 && box_size < size)
        end = box_size;
    for (size_t off = 16; off + 4 <= end; off += 4)
        if (is_heif_brand(data + off))
            return true;
    return false;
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

    const int handle_w = heif_image_handle_get_width(handle);
    const int handle_h = heif_image_handle_get_height(handle);
    std::string reason;
    if (!check_dimensions(handle_w, handle_h, limits::kMaxImagePixels, &reason,
                          "HEIF image")) {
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
    if (e.code != heif_error_Ok || !decoded) {
        if (decoded)
            heif_image_release(decoded);
        return fail(std::move(decode_error));
    }

    // libheif may apply crop/rotation transformations while decoding, so the
    // decoded channel dimensions can differ from the handle dimensions.
    const int w = heif_image_get_width(decoded, heif_channel_interleaved);
    const int h = heif_image_get_height(decoded, heif_channel_interleaved);
    if (!check_dimensions(w, h, limits::kMaxImagePixels, &reason, "HEIF image")) {
        heif_image_release(decoded);
        return fail(reason.empty() ? "HEIF decoded dimensions are invalid" : reason);
    }
    size_t stride = 0;
    const uint8_t* plane =
        heif_image_get_plane_readonly2(decoded, heif_channel_interleaved, &stride);
    const size_t row_bytes = static_cast<size_t>(w) * 4;
    if (!plane || stride < row_bytes ||
        stride > std::numeric_limits<size_t>::max() / static_cast<size_t>(h)) {
        heif_image_release(decoded);
        return fail("HEIF image plane is unavailable");
    }

    try {
        Image img = Image::create(w, h);
        for (int y = 0; y < h; ++y)
            std::memcpy(img.row(y), plane + static_cast<size_t>(y) * stride, row_bytes);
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
    } catch (const std::exception& ex) {
        heif_image_release(decoded);
        heif_context_free(ctx);
        if (err)
            *err = ex.what();
        return {};
    } catch (...) {
        heif_image_release(decoded);
        heif_context_free(ctx);
        if (err)
            *err = "HEIF decode failed";
        return {};
    }
}

// Streams an HEIF image sequence (animated HEIC/AVIF) through libheif's track
// API. libheif does not expose the number of frames up front, so frame_count()
// is 0 (unknown) and playback stops when next() reports the end.
class HeifAnimationSource : public AnimationSource {
public:
    HeifAnimationSource(heif_context* ctx, const uint8_t* data, size_t size,
                        uint32_t timescale)
        : mCtx(ctx), mData(data), mSize(size), mTimescale(timescale) {
        mTrack = heif_context_get_track(mCtx, 0);
    }
    ~HeifAnimationSource() override {
        if (mTrack)
            heif_track_release(mTrack);
        if (mCtx)
            heif_context_free(mCtx);
    }
    HeifAnimationSource(const HeifAnimationSource&) = delete;
    HeifAnimationSource& operator=(const HeifAnimationSource&) = delete;

    int frame_count() const override { return 0; }

    bool next(AnimationFrame* out, std::string* err) override {
        if (!out)
            return false;
        if (!mTrack) {
            if (err)
                *err = "HEIF sequence is unavailable";
            return false;
        }
        heif_image* img = nullptr;
        const heif_error e = heif_track_decode_next_image(
            mTrack, &img, heif_colorspace_RGB, heif_chroma_interleaved_RGBA, nullptr);
        // The message can live inside the image/context, so copy it first.
        const std::string message = e.message ? e.message : "";
        if (e.code == heif_error_End_of_sequence) {
            if (img)
                heif_image_release(img);
            return false;
        }
        if (e.code != heif_error_Ok || !img) {
            if (img)
                heif_image_release(img);
            if (err && err->empty())
                *err = message.empty() ? "HEIF sequence decode failed" : message;
            return false;
        }

        if (mFrameCount >= limits::kMaxAnimFrames) {
            heif_image_release(img);
            if (err)
                *err = "animation has too many frames (limit " +
                       std::to_string(limits::kMaxAnimFrames) + ")";
            return false;
        }

        const int w = heif_image_get_width(img, heif_channel_interleaved);
        const int h = heif_image_get_height(img, heif_channel_interleaved);
        size_t stride = 0;
        const uint8_t* plane =
            heif_image_get_plane_readonly2(img, heif_channel_interleaved, &stride);
        const uint32_t duration = heif_image_get_duration(img);
        std::string reason;
        const size_t row_bytes = w > 0 ? static_cast<size_t>(w) * 4 : 0;
        if (!plane || !check_dimensions(w, h, limits::kMaxImagePixels, &reason, "HEIF image") ||
            stride < row_bytes ||
            (h > 0 && stride > std::numeric_limits<size_t>::max() / static_cast<size_t>(h))) {
            heif_image_release(img);
            if (err && err->empty())
                *err = reason.empty() ? "HEIF image plane is unavailable" : reason;
            return false;
        }
        mTotalPixels += static_cast<uint64_t>(w) * h;
        if (mTotalPixels > limits::kMaxAnimPixels) {
            heif_image_release(img);
            if (err)
                *err = "animation is too large";
            return false;
        }

        try {
            Image frame = Image::create(w, h);
            for (int y = 0; y < h; ++y)
                std::memcpy(frame.row(y), plane + static_cast<size_t>(y) * stride,
                            row_bytes);
            heif_image_release(img);
            ++mFrameCount;
            out->img = std::move(frame);
            out->delay_ms = frame_delay_ms(duration, mTimescale);
            return true;
        } catch (const std::bad_alloc&) {
            heif_image_release(img);
            if (err)
                *err = "not enough memory to decode HEIF image";
            return false;
        } catch (const std::length_error&) {
            heif_image_release(img);
            if (err)
                *err = "HEIF image is too large to decode";
            return false;
        } catch (const std::exception& ex) {
            heif_image_release(img);
            if (err)
                *err = ex.what();
            return false;
        } catch (...) {
            heif_image_release(img);
            if (err)
                *err = "HEIF sequence decode failed";
            return false;
        }
    }

    bool restart() override {
        if (mTrack) {
            heif_track_release(mTrack);
            mTrack = nullptr;
        }
        mTotalPixels = 0;
        mFrameCount = 0;
        // libheif has no track rewind, so rebuild the context from the bytes
        // the caller keeps alive for the lifetime of this source.
        if (mCtx) {
            heif_context_free(mCtx);
            mCtx = nullptr;
        }
        mCtx = heif_context_alloc();
        if (!mCtx)
            return false;
        const heif_error e =
            heif_context_read_from_memory_without_copy(mCtx, mData, mSize, nullptr);
        if (e.code != heif_error_Ok) {
            heif_context_free(mCtx);
            mCtx = nullptr;
            return false;
        }
        mTrack = heif_context_get_track(mCtx, 0);
        return mTrack != nullptr;
    }

private:
    static int frame_delay_ms(uint32_t duration, uint32_t timescale) {
        if (timescale == 0 || duration == 0)
            return 100;
        const uint64_t ms = static_cast<uint64_t>(duration) * 1000 / timescale;
        return static_cast<int>(std::clamp<uint64_t>(ms, 10, 60000));
    }

    heif_context* mCtx;
    heif_track* mTrack = nullptr;
    const uint8_t* mData;
    size_t mSize;
    uint32_t mTimescale;
    uint64_t mTotalPixels = 0;
    size_t mFrameCount = 0;
};

std::unique_ptr<AnimationSource> open_heif_animation_source(const uint8_t* data,
                                                             size_t size,
                                                             std::string* err) {
    if (!heif_signature(data, size))
        return nullptr;
    heif_context* ctx = heif_context_alloc();
    if (!ctx)
        return nullptr;
    const heif_error read =
        heif_context_read_from_memory_without_copy(ctx, data, size, nullptr);
    if (read.code != heif_error_Ok || !heif_context_has_sequence(ctx)) {
        heif_context_free(ctx);
        return nullptr;
    }

    const uint32_t timescale = heif_context_get_sequence_timescale(ctx);
    heif_track* track = heif_context_get_track(ctx, 0);
    if (!track) {
        heif_context_free(ctx);
        return nullptr;
    }
    uint16_t w = 0, h = 0;
    const heif_error res = heif_track_get_image_resolution(track, &w, &h);
    heif_track_release(track);

    std::string reason;
    if (res.code != heif_error_Ok ||
        !check_dimensions(w, h, limits::kMaxImagePixels, &reason, "HEIF image")) {
        heif_context_free(ctx);
        if (err && err->empty() && !reason.empty())
            *err = reason;
        return nullptr;
    }
    try {
        return std::make_unique<HeifAnimationSource>(ctx, data, size, timescale);
    } catch (const std::bad_alloc&) {
        heif_context_free(ctx);
        if (err && err->empty())
            *err = "not enough memory to decode HEIF animation";
        return nullptr;
    } catch (...) {
        heif_context_free(ctx);
        if (err && err->empty())
            *err = "HEIF animation decode failed";
        return nullptr;
    }
}

} // namespace

void register_heif_codec(std::vector<Codec>& v) {
    v.push_back({"heif", {"heic", "heif", "avif"}, decode_heif, nullptr,
                 open_heif_animation_source});
}

} // namespace aether
