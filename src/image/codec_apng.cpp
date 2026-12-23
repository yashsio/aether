#include "image/codecs.hpp"

#include "stb_image.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

namespace aether {

namespace {

uint32_t be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

// Frame rectangles come from the file as uint32_t and are converted to int.
// Compare with subtraction so x + w / y + h cannot overflow, and require the
// rectangle to be non-empty and inside the canvas.
bool frame_fits(int x, int y, int w, int h, int canvas_w, int canvas_h) {
    return w > 0 && h > 0 && x >= 0 && y >= 0 && w <= canvas_w && h <= canvas_h &&
           x <= canvas_w - w && y <= canvas_h - h;
}

uint16_t be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

void put_be32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x >> 24));
    v.push_back(static_cast<uint8_t>(x >> 16));
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x));
}

uint32_t crc32(const uint8_t* data, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= data[i];
        for (int k = 0; k < 8; ++k)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

void append_chunk(std::vector<uint8_t>& out, const char type[4], const uint8_t* data,
                  size_t len) {
    put_be32(out, static_cast<uint32_t>(len));
    const size_t type_pos = out.size();
    out.insert(out.end(), type, type + 4);
    if (len > 0 && data)
        out.insert(out.end(), data, data + len);
    put_be32(out, crc32(out.data() + type_pos, 4 + len));
}

void append_chunk_vec(std::vector<uint8_t>& out, const char type[4],
                      const std::vector<uint8_t>& data) {
    append_chunk(out, type, data.data(), data.size());
}

struct ApngFrame {
    int w = 0, h = 0, x = 0, y = 0;
    uint16_t delay_num = 0, delay_den = 0;
    uint8_t dispose = 0, blend = 0;
    std::vector<uint8_t> data;
};

bool png_signature(const uint8_t* data, size_t size) {
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    return size >= 8 && std::memcmp(data, sig, 8) == 0;
}

bool is_apng(const uint8_t* data, size_t size) {
    if (!png_signature(data, size))
        return false;
    size_t p = 8;
    while (p + 12 <= size) {
        const uint32_t len = be32(data + p);
        if (len > size - p - 12)
            return false;
        const uint8_t* type = data + p + 4;
        if (std::memcmp(type, "acTL", 4) == 0)
            return true;
        if (std::memcmp(type, "IDAT", 4) == 0)
            return false;
        p += 12 + static_cast<size_t>(len);
    }
    return false;
}

std::vector<uint8_t> build_frame_png(const std::vector<uint8_t>& ihdr_tail,
                                     const std::vector<uint8_t>& plte,
                                     const std::vector<uint8_t>& trns, int w, int h,
                                     const std::vector<uint8_t>& idat) {
    std::vector<uint8_t> png = {137, 80, 78, 71, 13, 10, 26, 10};
    std::vector<uint8_t> ihdr;
    ihdr.reserve(13);
    put_be32(ihdr, static_cast<uint32_t>(w));
    put_be32(ihdr, static_cast<uint32_t>(h));
    ihdr.insert(ihdr.end(), ihdr_tail.begin(), ihdr_tail.end());
    append_chunk_vec(png, "IHDR", ihdr);
    if (!plte.empty())
        append_chunk_vec(png, "PLTE", plte);
    if (!trns.empty())
        append_chunk_vec(png, "tRNS", trns);
    append_chunk(png, "IDAT", idat.data(), idat.size());
    const std::vector<uint8_t> empty;
    append_chunk_vec(png, "IEND", empty);
    return png;
}

void clear_rect(std::vector<uint8_t>& canvas, int cw, int x, int y, int w, int h) {
    for (int row = y; row < y + h; ++row) {
        uint8_t* p = canvas.data() + (static_cast<size_t>(row) * cw + x) * 4;
        std::memset(p, 0, static_cast<size_t>(w) * 4);
    }
}

void blend_rect(std::vector<uint8_t>& canvas, int cw, const uint8_t* src, int w, int h,
                int x, int y, bool over) {
    for (int row = 0; row < h; ++row) {
        const uint8_t* srow = src + static_cast<size_t>(row) * w * 4;
        uint8_t* drow =
            canvas.data() + (static_cast<size_t>(y + row) * cw + x) * 4;
        if (!over) {
            std::memcpy(drow, srow, static_cast<size_t>(w) * 4);
            continue;
        }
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
                        const int dst_weight = da * (255 - sa);
                        const int num =
                            s[c] * sa * 255 + d[c] * dst_weight;
                        const int v = (num + (outa * 255) / 2) / (outa * 255);
                        d[c] = static_cast<uint8_t>(std::clamp(v, 0, 255));
                    }
                    d[3] = static_cast<uint8_t>(std::clamp(outa, 0, 255));
                }
            }
        }
    }
}

} // namespace

namespace {

struct ApngFrameMeta {
    int w = 0, h = 0, x = 0, y = 0;
    uint16_t delay_num = 0, delay_den = 0;
    uint8_t dispose = 0, blend = 0;
    // Byte ranges in the original file holding this frame's zlib data
    // (IDAT for the default/first frame, fdAT payloads for the rest).
    std::vector<std::pair<size_t, size_t>> spans;
};

class ApngSource : public AnimationSource {
public:
    ApngSource(const uint8_t* data, size_t size, int canvas_w, int canvas_h,
               std::vector<uint8_t> ihdr_tail, std::vector<uint8_t> plte,
               std::vector<uint8_t> trns, std::vector<ApngFrameMeta> frames)
        : mData(data),
          mSize(size),
          mW(canvas_w),
          mH(canvas_h),
          mIhdrTail(std::move(ihdr_tail)),
          mPlte(std::move(plte)),
          mTrns(std::move(trns)),
          mFrames(std::move(frames)),
          mCanvas(static_cast<size_t>(canvas_w) * canvas_h * 4, 0) {}

    int frame_count() const override { return static_cast<int>(mFrames.size()); }

    size_t memory_bytes() const override {
        size_t n = mCanvas.capacity() + mPrev.capacity();
        n += mIhdrTail.capacity() + mPlte.capacity() + mTrns.capacity();
        for (const ApngFrameMeta& f : mFrames)
            n += sizeof(ApngFrameMeta) + f.spans.capacity() * sizeof(f.spans[0]);
        return n;
    }

    bool restart() override {
        mIndex = 0;
        mPrev.clear();
        try {
            mCanvas.assign(static_cast<size_t>(mW) * mH * 4, 0);
        } catch (const std::bad_alloc&) {
            return false;
        } catch (const std::length_error&) {
            return false;
        } catch (...) {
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

        const ApngFrameMeta& f = mFrames[mIndex];
        try {
            if (f.spans.empty()) {
                if (err)
                    *err = "APNG frame has no image data";
                return false;
            }
            if (f.dispose == 2)
                mPrev = mCanvas;

            std::vector<uint8_t> idat;
            size_t total = 0;
            for (const auto& sp : f.spans) {
                if (sp.first > mSize || sp.second > mSize - sp.first) {
                    if (err)
                        *err = "truncated APNG frame data";
                    return false;
                }
                total += sp.second;
            }
            idat.reserve(total);
            for (const auto& sp : f.spans)
                idat.insert(idat.end(), mData + sp.first, mData + sp.first + sp.second);

            std::vector<uint8_t> png =
                build_frame_png(mIhdrTail, mPlte, mTrns, f.w, f.h, idat);
            idat.clear();
            idat.shrink_to_fit();

            int fw = 0, fh = 0, comp = 0;
            stbi_uc* px = stbi_load_from_memory(png.data(), static_cast<int>(png.size()),
                                                &fw, &fh, &comp, 4);
            if (!px || fw != f.w || fh != f.h) {
                if (px)
                    stbi_image_free(px);
                if (err)
                    *err = "APNG frame decode failed";
                return false;
            }
            blend_rect(mCanvas, mW, px, f.w, f.h, f.x, f.y, f.blend == 1);
            stbi_image_free(px);

            AnimationFrame af;
            af.img = Image::create(mW, mH);
            std::memcpy(af.img.px.data(), mCanvas.data(), mCanvas.size());
            const uint32_t den = f.delay_den ? f.delay_den : 100;
            af.delay_ms = std::max(
                10, static_cast<int>((static_cast<uint64_t>(f.delay_num) * 1000 + den / 2) /
                                     den));

            if (f.dispose == 1)
                clear_rect(mCanvas, mW, f.x, f.y, f.w, f.h);
            else if (f.dispose == 2 && !mPrev.empty())
                mCanvas.swap(mPrev);

            ++mIndex;
            *out = std::move(af);
            return true;
        } catch (const std::bad_alloc&) {
            if (err)
                *err = "not enough memory to decode APNG";
            return false;
        } catch (const std::length_error&) {
            if (err)
                *err = "APNG frame is too large to decode";
            return false;
        } catch (const std::exception& e) {
            if (err)
                *err = e.what();
            return false;
        } catch (...) {
            if (err)
                *err = "APNG frame decode failed";
            return false;
        }
    }

private:
    const uint8_t* mData;
    size_t mSize;
    int mW, mH;
    std::vector<uint8_t> mIhdrTail, mPlte, mTrns;
    std::vector<ApngFrameMeta> mFrames;
    std::vector<uint8_t> mCanvas;
    std::vector<uint8_t> mPrev;
    size_t mIndex = 0;
};

} // namespace

// Open a streaming decoder for an animated PNG. Returns null with *err empty
// when the data is not an APNG (still PNGs fall through to the still codec).
std::unique_ptr<AnimationSource> open_apng_animation_source(const uint8_t* data,
                                                            size_t size,
                                                            std::string* err) {
    if (!is_apng(data, size))
        return nullptr;

    try {
        std::vector<uint8_t> ihdr_tail;
        std::vector<uint8_t> plte, trns;
        std::vector<ApngFrameMeta> frames;
        uint32_t actl_frames = 0;
        bool have_ihdr = false;
        bool have_actl = false;
        bool first_idat = true;
        bool idat_is_frame = false;
        int cw = 0, ch = 0;

        size_t p = 8;
        while (p + 12 <= size) {
            const uint32_t len = be32(data + p);
            if (len > size - p - 12) {
                if (err)
                    *err = "truncated APNG chunk";
                return nullptr;
            }
            const uint8_t* type = data + p + 4;
            const uint8_t* body = data + p + 8;
            p += 12 + static_cast<size_t>(len);

            if (std::memcmp(type, "IHDR", 4) == 0) {
                // IHDR is unique and must precede every frame. A second one
                // could change the canvas after frame rectangles were
                // validated against the first.
                if (have_ihdr) {
                    if (err)
                        *err = "APNG has more than one IHDR";
                    return nullptr;
                }
                if (len != 13)
                    return nullptr;
                cw = static_cast<int>(be32(body));
                ch = static_cast<int>(be32(body + 4));
                std::string reason;
                if (!check_dimensions(cw, ch, limits::kMaxImagePixels, &reason, "APNG image")) {
                    if (err)
                        *err = reason;
                    return nullptr;
                }
                ihdr_tail.assign(body + 8, body + 13);
                have_ihdr = true;
            } else if (std::memcmp(type, "acTL", 4) == 0) {
                if (len != 8)
                    return nullptr;
                actl_frames = be32(body);
                have_actl = true;
                if (actl_frames == 0 || actl_frames > limits::kMaxAnimFrames) {
                    if (err)
                        *err = "APNG has too many frames (limit " +
                               std::to_string(limits::kMaxAnimFrames) + ")";
                    return nullptr;
                }
            } else if (std::memcmp(type, "PLTE", 4) == 0) {
                plte.assign(body, body + len);
            } else if (std::memcmp(type, "tRNS", 4) == 0) {
                trns.assign(body, body + len);
            } else if (std::memcmp(type, "fcTL", 4) == 0) {
                if (len != 26 || !have_ihdr)
                    return nullptr;
                ApngFrameMeta f;
                f.w = static_cast<int>(be32(body + 4));
                f.h = static_cast<int>(be32(body + 8));
                f.x = static_cast<int>(be32(body + 12));
                f.y = static_cast<int>(be32(body + 16));
                f.delay_num = be16(body + 20);
                f.delay_den = be16(body + 22);
                f.dispose = body[24];
                f.blend = body[25];
                if (!frame_fits(f.x, f.y, f.w, f.h, cw, ch) || f.dispose > 2 ||
                    f.blend > 1) {
                    if (err)
                        *err = "invalid APNG frame rectangle";
                    return nullptr;
                }
                if (frames.size() >= limits::kMaxAnimFrames) {
                    if (err)
                        *err = "APNG has too many frames (limit " +
                               std::to_string(limits::kMaxAnimFrames) + ")";
                    return nullptr;
                }
                frames.push_back(std::move(f));
            } else if (std::memcmp(type, "IDAT", 4) == 0) {
                if (first_idat) {
                    first_idat = false;
                    idat_is_frame = !frames.empty();
                }
                if (idat_is_frame && frames.size() == 1)
                    frames[0].spans.emplace_back(
                        static_cast<size_t>(body - data), static_cast<size_t>(len));
            } else if (std::memcmp(type, "fdAT", 4) == 0) {
                if (len < 4 || frames.empty())
                    return nullptr;
                frames.back().spans.emplace_back(
                    static_cast<size_t>(body + 4 - data), static_cast<size_t>(len - 4));
            } else if (std::memcmp(type, "IEND", 4) == 0) {
                break;
            }
        }

        if (!have_actl || !have_ihdr || frames.size() < 2)
            return nullptr;
        if (frames.size() != actl_frames) {
            if (err)
                *err = "APNG frame count does not match acTL";
            return nullptr;
        }
        // Defense in depth: re-check every frame against the final canvas.
        for (const ApngFrameMeta& f : frames) {
            if (!frame_fits(f.x, f.y, f.w, f.h, cw, ch)) {
                if (err)
                    *err = "invalid APNG frame rectangle";
                return nullptr;
            }
        }
        const uint64_t total =
            static_cast<uint64_t>(cw) * static_cast<uint64_t>(ch) * frames.size();
        if (total > limits::kMaxAnimPixels) {
            if (err)
                *err = "APNG is too large (" + std::to_string(frames.size()) +
                       " frames of " + std::to_string(cw) + "x" + std::to_string(ch) +
                       " exceed the decode limit)";
            return nullptr;
        }

        return std::make_unique<ApngSource>(
            data, size, cw, ch, std::move(ihdr_tail), std::move(plte), std::move(trns),
            std::move(frames));
    } catch (const std::bad_alloc&) {
        if (err)
            *err = "not enough memory to decode APNG";
        return nullptr;
    } catch (const std::length_error&) {
        if (err)
            *err = "APNG is too large to decode";
        return nullptr;
    } catch (const std::exception& e) {
        if (err)
            *err = e.what();
        return nullptr;
    } catch (...) {
        if (err)
            *err = "APNG decode failed";
        return nullptr;
    }
}

bool decode_apng_frames(const uint8_t* data, size_t size,
                        std::vector<AnimationFrame>* out, std::string* err) {
    if (!out)
        return false;
    out->clear();
    std::unique_ptr<AnimationSource> source = open_apng_animation_source(data, size, err);
    if (!source) {
        if (err && err->empty())
            *err = "not an apng";
        return false;
    }
    return decode_all_frames(source.get(), out, err);
}

} // namespace aether
