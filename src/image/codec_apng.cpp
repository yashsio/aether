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

// Decode APNG frames (including compositing/disposal). Returns false if the
// data is not an animated PNG so still PNGs fall through to stb_image.
bool decode_apng_frames(const uint8_t* data, size_t size,
                        std::vector<AnimationFrame>* out, std::string* err) {
    if (!out)
        return false;
    out->clear();
    if (!is_apng(data, size))
        return false;

    std::vector<uint8_t> ihdr_tail;
    std::vector<uint8_t> plte, trns;
    std::vector<ApngFrame> frames;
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
            return false;
        }
        const uint8_t* type = data + p + 4;
        const uint8_t* body = data + p + 8;
        p += 12 + static_cast<size_t>(len);

        if (std::memcmp(type, "IHDR", 4) == 0) {
            if (len != 13)
                return false;
            cw = static_cast<int>(be32(body));
            ch = static_cast<int>(be32(body + 4));
            std::string reason;
            if (!check_dimensions(cw, ch, limits::kMaxImagePixels, &reason, "APNG image")) {
                if (err)
                    *err = reason;
                return false;
            }
            ihdr_tail.assign(body + 8, body + 13);
            have_ihdr = true;
        } else if (std::memcmp(type, "acTL", 4) == 0) {
            if (len != 8)
                return false;
            actl_frames = be32(body);
            have_actl = true;
            if (actl_frames == 0 || actl_frames > limits::kMaxAnimFrames) {
                if (err)
                    *err = "APNG has too many frames (limit " +
                           std::to_string(limits::kMaxAnimFrames) + ")";
                return false;
            }
        } else if (std::memcmp(type, "PLTE", 4) == 0) {
            plte.assign(body, body + len);
        } else if (std::memcmp(type, "tRNS", 4) == 0) {
            trns.assign(body, body + len);
        } else if (std::memcmp(type, "fcTL", 4) == 0) {
            if (len != 26 || !have_ihdr)
                return false;
            ApngFrame f;
            f.w = static_cast<int>(be32(body + 4));
            f.h = static_cast<int>(be32(body + 8));
            f.x = static_cast<int>(be32(body + 12));
            f.y = static_cast<int>(be32(body + 16));
            f.delay_num = be16(body + 20);
            f.delay_den = be16(body + 22);
            f.dispose = body[24];
            f.blend = body[25];
            if (f.w <= 0 || f.h <= 0 || f.x < 0 || f.y < 0 || f.x + f.w > cw ||
                f.y + f.h > ch || f.dispose > 2 || f.blend > 1) {
                if (err)
                    *err = "invalid APNG frame rectangle";
                return false;
            }
            if (frames.size() >= limits::kMaxAnimFrames) {
                if (err)
                    *err = "APNG has too many frames (limit " +
                           std::to_string(limits::kMaxAnimFrames) + ")";
                return false;
            }
            frames.push_back(std::move(f));
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            if (first_idat) {
                first_idat = false;
                idat_is_frame = !frames.empty();
            }
            if (idat_is_frame && frames.size() == 1)
                frames[0].data.insert(frames[0].data.end(), body, body + len);
        } else if (std::memcmp(type, "fdAT", 4) == 0) {
            if (len < 4 || frames.empty())
                return false;
            frames.back().data.insert(frames.back().data.end(), body + 4, body + len);
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            break;
        }
    }

    if (!have_actl || !have_ihdr || frames.size() < 2)
        return false;
    if (frames.size() != actl_frames) {
        if (err)
            *err = "APNG frame count does not match acTL";
        return false;
    }
    const uint64_t total =
        static_cast<uint64_t>(cw) * static_cast<uint64_t>(ch) * frames.size();
    if (total > limits::kMaxAnimPixels) {
        if (err)
            *err = "APNG is too large (" + std::to_string(frames.size()) + " frames of " +
                   std::to_string(cw) + "x" + std::to_string(ch) +
                   " exceed the decode limit)";
        return false;
    }

    try {
        std::vector<uint8_t> canvas(static_cast<size_t>(cw) * ch * 4, 0);
        std::vector<uint8_t> prev;
        out->reserve(frames.size());
        for (const ApngFrame& f : frames) {
            if (f.data.empty()) {
                out->clear();
                if (err)
                    *err = "APNG frame has no image data";
                return false;
            }
            if (f.dispose == 2)
                prev = canvas;

            std::vector<uint8_t> png =
                build_frame_png(ihdr_tail, plte, trns, f.w, f.h, f.data);
            int fw = 0, fh = 0, comp = 0;
            stbi_uc* px = stbi_load_from_memory(png.data(), static_cast<int>(png.size()),
                                                &fw, &fh, &comp, 4);
            if (!px || fw != f.w || fh != f.h) {
                if (px)
                    stbi_image_free(px);
                out->clear();
                if (err)
                    *err = "APNG frame decode failed";
                return false;
            }
            blend_rect(canvas, cw, px, f.w, f.h, f.x, f.y, f.blend == 1);
            stbi_image_free(px);

            AnimationFrame af;
            af.img = Image::create(cw, ch);
            std::memcpy(af.img.px.data(), canvas.data(), canvas.size());
            const uint32_t den = f.delay_den ? f.delay_den : 100;
            af.delay_ms = std::max(
                10, static_cast<int>((static_cast<uint64_t>(f.delay_num) * 1000 + den / 2) /
                                     den));
            out->push_back(std::move(af));

            if (f.dispose == 1)
                clear_rect(canvas, cw, f.x, f.y, f.w, f.h);
            else if (f.dispose == 2 && !prev.empty())
                canvas.swap(prev);
        }
    } catch (const std::bad_alloc&) {
        out->clear();
        if (err)
            *err = "not enough memory to decode APNG";
        return false;
    } catch (const std::length_error&) {
        out->clear();
        if (err)
            *err = "APNG is too large to decode";
        return false;
    }
    return true;
}

} // namespace aether
