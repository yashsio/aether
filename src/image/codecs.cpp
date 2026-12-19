#include "image/codecs.hpp"

#include "image/exif.hpp"
#include "image/ops.hpp"

// stb is third-party code; keep -Wall -Wextra noise out of our build.
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <new>
#include <stdexcept>

namespace aether {

namespace {

Image decode_stb(const uint8_t* data, size_t size, std::string* err) {
    if (size == 0 || size > static_cast<size_t>(std::numeric_limits<int>::max())) {
        if (err)
            *err = "file is too large";
        return {};
    }
    int w = 0, h = 0, comp = 0;
    if (!stbi_info_from_memory(data, static_cast<int>(size), &w, &h, &comp)) {
        // Not an stb-recognised format: leave *err untouched so another codec
        // can report a specific reason (e.g. "too large" from WebP/SVG).
        return {};
    }
    std::string reason;
    if (!check_dimensions(w, h, limits::kMaxImagePixels, &reason, "image")) {
        if (err)
            *err = reason;
        return {};
    }
    int nch = 0;
    unsigned char* rgba = stbi_load_from_memory(data, static_cast<int>(size), &w, &h, &nch, 4);
    if (!rgba) {
        if (err) {
            const char* why = stbi_failure_reason();
            *err = (why && why[0]) ? why : "decode failed";
        }
        return {};
    }
    try {
        Image img = Image::create(w, h);
        std::memcpy(img.px.data(), rgba, img.px.size());
        stbi_image_free(rgba);
        return img;
    } catch (const std::bad_alloc&) {
        stbi_image_free(rgba);
        if (err)
            *err = "not enough memory to decode image";
        return {};
    }
}

std::vector<uint8_t> encode_png(const Image& img, std::string* err) {
    std::vector<uint8_t> out;
    const int ok = stbi_write_png_to_func(
        [](void* ctx, void* data, int size) {
            auto* v = static_cast<std::vector<uint8_t>*>(ctx);
            v->insert(v->end(), static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
        },
        &out, img.w, img.h, 4, img.px.data(), img.w * 4);
    if (!ok && err)
        *err = "png encode failed";
    return out;
}

std::vector<uint8_t> encode_bmp(const Image& img, std::string* err) {
    std::vector<uint8_t> out;
    const int ok = stbi_write_bmp_to_func(
        [](void* ctx, void* data, int size) {
            auto* v = static_cast<std::vector<uint8_t>*>(ctx);
            v->insert(v->end(), static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
        },
        &out, img.w, img.h, 4, img.px.data());
    if (!ok && err)
        *err = "bmp encode failed";
    return out;
}

std::vector<uint8_t> encode_tga(const Image& img, std::string* err) {
    std::vector<uint8_t> out;
    const int ok = stbi_write_tga_to_func(
        [](void* ctx, void* data, int size) {
            auto* v = static_cast<std::vector<uint8_t>*>(ctx);
            v->insert(v->end(), static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
        },
        &out, img.w, img.h, 4, img.px.data());
    if (!ok && err)
        *err = "tga encode failed";
    return out;
}

std::vector<uint8_t> encode_jpg(const Image& img, std::string* err) {
    std::vector<uint8_t> flat(static_cast<size_t>(img.w) * img.h * 3);
    for (size_t i = 0, p = 0; p < flat.size(); i += 4, p += 3) {
        const uint8_t a = img.px[i + 3];
        flat[p] = static_cast<uint8_t>(img.px[i] * a / 255);
        flat[p + 1] = static_cast<uint8_t>(img.px[i + 1] * a / 255);
        flat[p + 2] = static_cast<uint8_t>(img.px[i + 2] * a / 255);
    }
    std::vector<uint8_t> out;
    const int ok = stbi_write_jpg_to_func(
        [](void* ctx, void* data, int size) {
            auto* v = static_cast<std::vector<uint8_t>*>(ctx);
            v->insert(v->end(), static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + size);
        },
        &out, img.w, img.h, 3, flat.data(), 92);
    if (!ok && err)
        *err = "jpg encode failed";
    return out;
}

void register_stb_codecs(std::vector<Codec>& v) {
    v.push_back({"png", {"png"}, decode_stb, encode_png});
    v.push_back({"jpeg", {"jpg", "jpeg", "jpe"}, decode_stb, encode_jpg});
    v.push_back({"bmp", {"bmp"}, decode_stb, encode_bmp});
    v.push_back({"tga", {"tga"}, decode_stb, encode_tga});
    v.push_back({"gif", {"gif"}, decode_stb, nullptr});
    v.push_back({"hdr", {"hdr"}, decode_stb, nullptr});
    v.push_back({"psd", {"psd"}, decode_stb, nullptr});
    v.push_back({"pnm", {"pnm", "ppm", "pgm", "pbm"}, decode_stb, nullptr});
    v.push_back({"pic", {"pic"}, decode_stb, nullptr});
}

} // namespace

#ifdef AETHER_WEBP
void register_webp_codec(std::vector<Codec>& v); // codec_webp.cpp
bool decode_webp_frames(const uint8_t* data, size_t size,
                        std::vector<AnimationFrame>* out, std::string* err);
#endif
void register_svg_codec(std::vector<Codec>& v); // codec_svg.cpp
bool decode_apng_frames(const uint8_t* data, size_t size,
                        std::vector<AnimationFrame>* out, std::string* err);

const std::vector<Codec>& codecs() {
    static const std::vector<Codec> all = [] {
        std::vector<Codec> v;
        register_stb_codecs(v);
#ifdef AETHER_WEBP
        register_webp_codec(v);
#endif
        register_svg_codec(v);
        return v;
    }();
    return all;
}

bool decode_image(const uint8_t* data, size_t size, Image* out, std::string* err) {
    for (const Codec& c : codecs()) {
        if (!c.decode)
            continue;
        std::string local;
        Image img;
        try {
            img = c.decode(data, size, &local);
        } catch (const std::bad_alloc&) {
            local = "not enough memory to decode image";
        } catch (const std::length_error&) {
            local = "image is too large to decode";
        }
        if (!img.empty()) {
            const int orientation = exif_orientation(data, size);
            if (orientation > 1)
                img = orient_image(img, orientation);
            *out = std::move(img);
            return true;
        }
        if (err && err->empty() && !local.empty())
            *err = local;
    }
    if (err && err->empty())
        *err = "no codec could decode the data";
    return false;
}

namespace {
constexpr int kMinFrameMs = 10;

// Walk the GIF block structure without decoding pixels to learn the logical
// screen size and the frame count up front. Returns false for malformed or
// non-GIF data. Stops counting once the frame budget is exceeded so a crafted
// file cannot make the scan itself expensive.
bool scan_gif(const uint8_t* data, size_t size, int* w, int* h, size_t* frames) {
    if (size < 13)
        return false;
    if (std::memcmp(data, "GIF87a", 6) != 0 && std::memcmp(data, "GIF89a", 6) != 0)
        return false;
    *w = data[6] | (data[7] << 8);
    *h = data[8] | (data[9] << 8);
    size_t p = 13;
    const unsigned char flags = data[10];
    if (flags & 0x80) {
        const size_t gct = 3ull * (1ull << ((flags & 7) + 1));
        if (p + gct > size)
            return false;
        p += gct;
    }
    const auto skip_sub_blocks = [&]() -> bool {
        while (p < size) {
            const size_t len = data[p++];
            if (len == 0)
                return true;
            if (p + len > size)
                return false;
            p += len;
        }
        return false;
    };
    size_t count = 0;
    while (p < size) {
        const uint8_t introducer = data[p++];
        if (introducer == 0x3B) // trailer
            break;
        if (introducer == 0x21) { // extension
            if (p >= size)
                return false;
            ++p; // label
            if (!skip_sub_blocks())
                return false;
        } else if (introducer == 0x2C) { // image descriptor
            if (p + 9 > size)
                return false;
            const unsigned char lflags = data[p + 8];
            p += 9;
            if (lflags & 0x80) {
                const size_t lct = 3ull * (1ull << ((lflags & 7) + 1));
                if (p + lct > size)
                    return false;
                p += lct;
            }
            if (p >= size)
                return false;
            ++p; // LZW minimum code size
            if (!skip_sub_blocks())
                return false;
            if (++count > limits::kMaxAnimFrames)
                break;
        } else {
            break; // malformed; let the decoder reject it
        }
    }
    *frames = count;
    return true;
}

bool check_anim_budget(int w, int h, size_t frames, std::string* err) {
    std::string reason;
    if (!check_dimensions(w, h, limits::kMaxImagePixels, &reason, "GIF")) {
        if (err)
            *err = reason;
        return false;
    }
    if (frames > limits::kMaxAnimFrames) {
        if (err)
            *err = "GIF has too many frames (limit " +
                   std::to_string(limits::kMaxAnimFrames) + ")";
        return false;
    }
    const uint64_t total =
        static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * static_cast<uint64_t>(frames);
    if (frames > 0 && total > limits::kMaxAnimPixels) {
        if (err)
            *err = "GIF is too large (" + std::to_string(frames) + " frames of " +
                   std::to_string(w) + "x" + std::to_string(h) + " exceed the decode limit)";
        return false;
    }
    return true;
}
} // namespace

bool decode_gif_frames(const uint8_t* data, size_t size,
                       std::vector<AnimationFrame>* out, std::string* err) {
    if (!out)
        return false;
    out->clear();

    int scan_w = 0, scan_h = 0;
    size_t scan_frames = 0;
    if (!scan_gif(data, size, &scan_w, &scan_h, &scan_frames)) {
        if (err)
            *err = "not a gif";
        return false;
    }
    if (!check_anim_budget(scan_w, scan_h, scan_frames, err))
        return false;

    int w = 0, h = 0, frames = 0, comp = 0;
    int* delays = nullptr;
    unsigned char* pixels =
        stbi_load_gif_from_memory(data, static_cast<int>(size), &delays, &w, &h, &frames, &comp, 4);
    if (!pixels || frames <= 0 || w <= 0 || h <= 0) {
        if (err) {
            const char* reason = stbi_failure_reason();
            *err = (reason && reason[0]) ? reason : "not a gif";
        }
        if (pixels)
            stbi_image_free(pixels);
        if (delays)
            stbi_image_free(delays);
        return false;
    }
    if (!check_anim_budget(w, h, static_cast<size_t>(frames), err)) {
        stbi_image_free(pixels);
        if (delays)
            stbi_image_free(delays);
        return false;
    }

    const size_t stride = static_cast<size_t>(w) * h * 4;
    try {
        out->reserve(static_cast<size_t>(frames));
        for (int i = 0; i < frames; ++i) {
            AnimationFrame f;
            f.img = Image::create(w, h);
            std::memcpy(f.img.px.data(), pixels + static_cast<size_t>(i) * stride, stride);
            const int raw = delays ? delays[i] : 100;
            f.delay_ms = std::max(kMinFrameMs, raw); // stb reports ms
            out->push_back(std::move(f));
        }
    } catch (const std::bad_alloc&) {
        out->clear();
        stbi_image_free(pixels);
        if (delays)
            stbi_image_free(delays);
        if (err)
            *err = "not enough memory to decode GIF";
        return false;
    }

    stbi_image_free(pixels);
    if (delays)
        stbi_image_free(delays);
    return true;
}

bool decode_anim_frames(const uint8_t* data, size_t size,
                        std::vector<AnimationFrame>* out, std::string* err) {
    if (!out || !data || size == 0)
        return false;
    out->clear();
    if (size >= 6 && (std::memcmp(data, "GIF87a", 6) == 0 ||
                      std::memcmp(data, "GIF89a", 6) == 0))
        return decode_gif_frames(data, size, out, err);
    if (size >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' &&
        data[3] == 'G' && data[4] == 0x0D && data[5] == 0x0A && data[6] == 0x1A &&
        data[7] == 0x0A)
        return decode_apng_frames(data, size, out, err);
#ifdef AETHER_WEBP
    if (size >= 12 && std::memcmp(data, "RIFF", 4) == 0 &&
        std::memcmp(data + 8, "WEBP", 4) == 0)
        return decode_webp_frames(data, size, out, err);
#endif
    return false;
}

const Codec* codec_for_extension(std::string_view ext) {
    std::string lower(ext);
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const Codec& c : codecs())
        for (const char* e : c.extensions)
            if (lower == e)
                return &c;
    return nullptr;
}

const std::vector<std::string>& browse_extensions() {
    static const std::vector<std::string> exts = [] {
        std::vector<std::string> v;
        for (const Codec& c : codecs())
            for (const char* e : c.extensions)
                v.emplace_back(e);
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end()), v.end());
        return v;
    }();
    return exts;
}

bool read_file(const std::string& path, std::vector<uint8_t>* out, std::string* err,
               size_t max_bytes) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        if (err)
            *err = "cannot open " + path;
        return false;
    }
    const uintmax_t file_size = fs::file_size(path, ec);
    if (ec) {
        if (err)
            *err = "cannot read " + path;
        return false;
    }
    if (file_size > max_bytes) {
        if (err)
            *err = "file is too large (" + std::to_string(file_size) + " bytes, limit " +
                   std::to_string(max_bytes) + ")";
        return false;
    }

    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        if (err)
            *err = "cannot open " + path;
        return false;
    }
    const std::streamoff end = f.tellg();
    if (end < 0) {
        if (err)
            *err = "cannot read " + path;
        return false;
    }
    const size_t size = static_cast<size_t>(end);
    if (size > max_bytes) {
        if (err)
            *err = "file is too large";
        return false;
    }
    out->resize(size);
    f.seekg(0);
    if (size > 0 && !f.read(reinterpret_cast<char*>(out->data()),
                            static_cast<std::streamsize>(size))) {
        out->clear();
        if (err)
            *err = "read error: " + path;
        return false;
    }
    return true;
}

} // namespace aether
