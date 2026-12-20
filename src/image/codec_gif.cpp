#include "image/codecs.hpp"

#include "stb_image.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace aether {

namespace {

constexpr int kMinFrameMs = 10;

uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

bool gif_signature(const uint8_t* data, size_t size) {
    return size >= 6 && (std::memcmp(data, "GIF87a", 6) == 0 ||
                         std::memcmp(data, "GIF89a", 6) == 0);
}

struct GifFrameMeta {
    int w = 0, h = 0, x = 0, y = 0;
    uint16_t delay_cs = 0;
    uint8_t dispose = 0;
    int transparent = -1;
    bool interlace = false;
    // GIF image data starts at the LZW minimum-code-size byte and ends after
    // the zero-length sub-block terminator. The bytes stay in the input.
    size_t data_begin = 0, data_end = 0;
    std::vector<uint8_t> palette; // RGB triples
};

// Skip a GIF sub-block chain starting at *p. On success *p points just past
// the zero-length terminator.
bool skip_sub_blocks(const uint8_t* data, size_t size, size_t* p) {
    size_t pos = *p;
    while (pos < size) {
        const size_t len = data[pos++];
        if (len == 0) {
            *p = pos;
            return true;
        }
        if (len > size - pos)
            return false;
        pos += len;
    }
    return false;
}

bool read_palette(const uint8_t* data, size_t size, size_t* p, int entries,
                  std::vector<uint8_t>* out) {
    const size_t bytes = static_cast<size_t>(entries) * 3;
    if (entries <= 0 || bytes > size - *p)
        return false;
    out->assign(data + *p, data + *p + bytes);
    *p += bytes;
    return true;
}

// Walk the container once, validating limits and recording frame descriptors
// without touching pixel data.
bool scan_gif(const uint8_t* data, size_t size, int* screen_w, int* screen_h,
              std::vector<GifFrameMeta>* frames, std::string* err) {
    if (!gif_signature(data, size) || size < 13) {
        if (err)
            *err = "not a gif";
        return false;
    }

    const int w = le16(data + 6);
    const int h = le16(data + 8);
    std::string reason;
    if (!check_dimensions(w, h, limits::kMaxImagePixels, &reason, "GIF image")) {
        if (err)
            *err = reason;
        return false;
    }

    size_t p = 13;
    const uint8_t packed = data[10];
    std::vector<uint8_t> global_palette;
    if (packed & 0x80) {
        const int entries = 1 << ((packed & 7) + 1);
        if (!read_palette(data, size, &p, entries, &global_palette)) {
            if (err)
                *err = "truncated GIF color table";
            return false;
        }
    }

    uint16_t pending_delay = 0;
    uint8_t pending_dispose = 0;
    int pending_transparent = -1;

    frames->clear();
    while (p < size) {
        const uint8_t introducer = data[p++];
        if (introducer == 0x3B) // trailer
            break;

        if (introducer == 0x21) { // extension
            if (p >= size) {
                if (err)
                    *err = "truncated GIF extension";
                return false;
            }
            const uint8_t label = data[p++];
            if (label == 0xF9) { // graphic control
                if (p >= size) {
                    if (err)
                        *err = "truncated GIF control extension";
                    return false;
                }
                const size_t len = data[p];
                if (len < 4 || len > size - p - 1) {
                    if (err)
                        *err = "invalid GIF control extension";
                    return false;
                }
                const uint8_t flags = data[p + 1];
                pending_delay = le16(data + p + 2);
                pending_transparent = (flags & 0x01) ? data[p + 4] : -1;
                pending_dispose = static_cast<uint8_t>((flags >> 2) & 0x07);
                if (pending_dispose > 3) {
                    if (err)
                        *err = "invalid GIF disposal method";
                    return false;
                }
                p += 1 + len;
                // The block is followed by a zero terminator; tolerate a
                // missing one only if the file ends here.
                if (p >= size) {
                    if (err)
                        *err = "truncated GIF control extension";
                    return false;
                }
                if (data[p] == 0)
                    ++p;
                else if (!skip_sub_blocks(data, size, &p)) {
                    if (err)
                        *err = "truncated GIF control extension";
                    return false;
                }
            } else if (!skip_sub_blocks(data, size, &p)) {
                if (err)
                    *err = "truncated GIF extension";
                return false;
            }
            continue;
        }

        if (introducer != 0x2C) { // image descriptor
            if (err)
                *err = "invalid GIF block";
            return false;
        }

        if (p + 9 > size) {
            if (err)
                *err = "truncated GIF image descriptor";
            return false;
        }
        GifFrameMeta f;
        f.x = le16(data + p);
        f.y = le16(data + p + 2);
        f.w = le16(data + p + 4);
        f.h = le16(data + p + 6);
        const uint8_t lflags = data[p + 8];
        f.interlace = (lflags & 0x40) != 0;
        p += 9;

        // Count before validating the rectangle so a crafted file with an
        // absurd number of descriptors is rejected by the frame budget first.
        if (frames->size() >= limits::kMaxAnimFrames) {
            if (err)
                *err = "GIF has too many frames (limit " +
                       std::to_string(limits::kMaxAnimFrames) + ")";
            return false;
        }
        if (lflags & 0x80) {
            const int entries = 1 << ((lflags & 7) + 1);
            if (!read_palette(data, size, &p, entries, &f.palette)) {
                if (err)
                    *err = "truncated GIF frame color table";
                return false;
            }
        } else {
            f.palette = global_palette;
        }
        if (p >= size) {
            if (err)
                *err = "truncated GIF image data";
            return false;
        }
        f.data_begin = p; // LZW minimum code size
        ++p;              // skip the minimum code size for the scan
        if (!skip_sub_blocks(data, size, &p)) {
            if (err)
                *err = "truncated GIF image data";
            return false;
        }
        f.data_end = p;
        f.delay_cs = pending_delay;
        f.dispose = pending_dispose;
        f.transparent = pending_transparent;
        pending_delay = 0;
        pending_dispose = 0;
        pending_transparent = -1;

        frames->push_back(std::move(f));
    }

    if (frames->empty()) {
        if (err)
            *err = "GIF has no image frames";
        return false;
    }
    for (const GifFrameMeta& f : *frames) {
        if (f.palette.empty()) {
            if (err)
                *err = "GIF frame has no color table";
            return false;
        }
        if (f.w <= 0 || f.h <= 0 || f.x < 0 || f.y < 0 ||
            static_cast<int64_t>(f.x) + f.w > w ||
            static_cast<int64_t>(f.y) + f.h > h) {
            if (err)
                *err = "invalid GIF frame rectangle";
            return false;
        }
    }
    const uint64_t total = static_cast<uint64_t>(w) * h * frames->size();
    if (total > limits::kMaxAnimPixels) {
        if (err)
            *err = "GIF is too large (" + std::to_string(frames->size()) +
                   " frames of " + std::to_string(w) + "x" + std::to_string(h) +
                   " exceed the decode limit)";
        return false;
    }
    *screen_w = w;
    *screen_h = h;
    return true;
}

// Build a one-frame GIF for a frame rectangle, reusing the original LZW data.
// stb then decodes/composites it exactly as it would the whole animation.
std::vector<uint8_t> frame_gif(const uint8_t* data, size_t size,
                               const GifFrameMeta& f) {
    if (f.data_begin > size || f.data_end > size || f.data_end < f.data_begin + 2)
        return {};

    int bits = 0;
    size_t entries = f.palette.size() / 3;
    while ((size_t(2) << bits) < entries && bits < 7)
        ++bits;
    const size_t table_entries = size_t(2) << bits;

    std::vector<uint8_t> out;
    out.reserve(32 + table_entries * 3 + (f.data_end - f.data_begin));
    out.insert(out.end(), {'G', 'I', 'F', '8', '9', 'a'});
    out.push_back(static_cast<uint8_t>(f.w & 0xFF));
    out.push_back(static_cast<uint8_t>((f.w >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(f.h & 0xFF));
    out.push_back(static_cast<uint8_t>((f.h >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(0x80 | (7 << 4) | bits));
    out.push_back(0); // background index
    out.push_back(0); // pixel aspect ratio

    for (size_t i = 0; i < table_entries; ++i) {
        const size_t src = i * 3;
        if (src + 2 < f.palette.size()) {
            out.push_back(f.palette[src]);
            out.push_back(f.palette[src + 1]);
            out.push_back(f.palette[src + 2]);
        } else {
            out.push_back(0);
            out.push_back(0);
            out.push_back(0);
        }
    }

    if (f.transparent >= 0 && f.transparent < 256) {
        out.insert(out.end(), {0x21, 0xF9, 0x04, 0x01, 0x00, 0x00,
                               static_cast<uint8_t>(f.transparent), 0x00});
    }

    out.push_back(0x2C);
    out.push_back(0);
    out.push_back(0);
    out.push_back(0);
    out.push_back(0);
    out.push_back(static_cast<uint8_t>(f.w & 0xFF));
    out.push_back(static_cast<uint8_t>((f.w >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(f.h & 0xFF));
    out.push_back(static_cast<uint8_t>((f.h >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(f.interlace ? 0x40 : 0x00));
    out.insert(out.end(), data + f.data_begin, data + f.data_end);
    out.push_back(0x3B);
    return out;
}

void clear_rect(std::vector<uint8_t>& canvas, int cw, int x, int y, int w, int h) {
    for (int row = y; row < y + h; ++row) {
        uint8_t* p = canvas.data() + (static_cast<size_t>(row) * cw + x) * 4;
        std::memset(p, 0, static_cast<size_t>(w) * 4);
    }
}

void blend_frame(std::vector<uint8_t>& canvas, int cw, const uint8_t* src, int w,
                 int h, int x, int y) {
    for (int row = 0; row < h; ++row) {
        const uint8_t* srow = src + static_cast<size_t>(row) * w * 4;
        uint8_t* drow = canvas.data() + (static_cast<size_t>(y + row) * cw + x) * 4;
        for (int col = 0; col < w; ++col) {
            const uint8_t* s = srow + static_cast<size_t>(col) * 4;
            uint8_t* d = drow + static_cast<size_t>(col) * 4;
            const int sa = s[3];
            if (sa == 255) {
                std::memcpy(d, s, 4);
            } else if (sa > 0) {
                const int da = d[3];
                const int outa = sa + (da * (255 - sa) + 127) / 255;
                if (outa <= 0) {
                    std::memset(d, 0, 4);
                } else {
                    for (int c = 0; c < 3; ++c) {
                        const int num = s[c] * sa * 255 + d[c] * da * (255 - sa);
                        const int v = (num + (outa * 255) / 2) / (outa * 255);
                        d[c] = static_cast<uint8_t>(std::clamp(v, 0, 255));
                    }
                    d[3] = static_cast<uint8_t>(std::clamp(outa, 0, 255));
                }
            }
        }
    }
}

class GifSource : public AnimationSource {
public:
    GifSource(const uint8_t* data, size_t size, int w, int h,
              std::vector<GifFrameMeta> frames)
        : mData(data),
          mSize(size),
          mW(w),
          mH(h),
          mFrames(std::move(frames)),
          mCanvas(static_cast<size_t>(w) * h * 4, 0) {}

    int frame_count() const override { return static_cast<int>(mFrames.size()); }

    bool restart() override {
        mIndex = 0;
        mPrev.clear();
        try {
            mCanvas.assign(static_cast<size_t>(mW) * mH * 4, 0);
        } catch (const std::bad_alloc&) {
            return false;
        }
        return true;
    }

    bool next(AnimationFrame* out, std::string* err) override {
        if (!out) {
            if (err)
                *err = "invalid animation output";
            return false;
        }
        if (mIndex >= mFrames.size())
            return false; // end of animation; *err untouched

        const GifFrameMeta& f = mFrames[mIndex];
        try {
            const std::vector<uint8_t> gif = frame_gif(mData, mSize, f);
            if (gif.empty()) {
                if (err)
                    *err = "truncated GIF frame data";
                return false;
            }
            int fw = 0, fh = 0, comp = 0;
            stbi_uc* px = stbi_load_from_memory(gif.data(), static_cast<int>(gif.size()),
                                                &fw, &fh, &comp, 4);
            if (!px || fw != f.w || fh != f.h) {
                if (px)
                    stbi_image_free(px);
                if (err)
                    *err = "GIF frame decode failed";
                return false;
            }

            if (f.dispose == 3)
                mPrev = mCanvas;
            blend_frame(mCanvas, mW, px, f.w, f.h, f.x, f.y);
            stbi_image_free(px);

            AnimationFrame af;
            af.img = Image::create(mW, mH);
            std::memcpy(af.img.px.data(), mCanvas.data(), mCanvas.size());
            af.delay_ms = std::max(kMinFrameMs, static_cast<int>(f.delay_cs) * 10);

            if (f.dispose == 2)
                clear_rect(mCanvas, mW, f.x, f.y, f.w, f.h);
            else if (f.dispose == 3 && !mPrev.empty())
                mCanvas.swap(mPrev);

            ++mIndex;
            *out = std::move(af);
            return true;
        } catch (const std::bad_alloc&) {
            if (err)
                *err = "not enough memory to decode GIF";
            return false;
        } catch (const std::length_error&) {
            if (err)
                *err = "GIF frame is too large to decode";
            return false;
        }
    }

    size_t memory_bytes() const override {
        size_t n = mCanvas.capacity() + mPrev.capacity();
        for (const GifFrameMeta& f : mFrames)
            n += sizeof(GifFrameMeta) + f.palette.capacity();
        return n;
    }

private:
    const uint8_t* mData;
    size_t mSize;
    int mW, mH;
    std::vector<GifFrameMeta> mFrames;
    std::vector<uint8_t> mCanvas;
    std::vector<uint8_t> mPrev;
    size_t mIndex = 0;
};

} // namespace

std::unique_ptr<AnimationSource> open_gif_animation_source(const uint8_t* data,
                                                           size_t size,
                                                           std::string* err) {
    if (!gif_signature(data, size))
        return nullptr;
    try {
        int w = 0, h = 0;
        std::vector<GifFrameMeta> frames;
        if (!scan_gif(data, size, &w, &h, &frames, err))
            return nullptr;
        return std::make_unique<GifSource>(data, size, w, h, std::move(frames));
    } catch (const std::bad_alloc&) {
        if (err)
            *err = "not enough memory to decode GIF";
        return nullptr;
    } catch (const std::length_error&) {
        if (err)
            *err = "GIF is too large to decode";
        return nullptr;
    }
}

bool decode_gif_frames(const uint8_t* data, size_t size,
                       std::vector<AnimationFrame>* out, std::string* err) {
    if (!out)
        return false;
    out->clear();
    std::unique_ptr<AnimationSource> source = open_gif_animation_source(data, size, err);
    if (!source) {
        if (err && err->empty())
            *err = "not a gif";
        return false;
    }
    return decode_all_frames(source.get(), out, err);
}

} // namespace aether
