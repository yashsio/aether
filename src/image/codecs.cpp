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
#include <cerrno>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace aether {

std::unique_ptr<AnimationSource> open_gif_animation_source(const uint8_t* data, size_t size,
                                                           std::string* err);
std::unique_ptr<AnimationSource> open_apng_animation_source(const uint8_t* data, size_t size,
                                                            std::string* err);
#ifdef AETHER_WEBP
std::unique_ptr<AnimationSource> open_webp_animation_source(const uint8_t* data, size_t size,
                                                            std::string* err);
void register_webp_codec(std::vector<Codec>& v);
#endif
#ifdef AETHER_LIBPNG
void register_libpng_codec(std::vector<Codec>& v);
#endif
#ifdef AETHER_LIBJPEG
void register_libjpeg_codec(std::vector<Codec>& v);
#endif
#ifdef AETHER_RAW
void register_raw_codec(std::vector<Codec>& v);
#endif
#ifdef AETHER_TIFF
void register_tiff_codec(std::vector<Codec>& v);
#endif
#ifdef AETHER_HEIF
void register_heif_codec(std::vector<Codec>& v);
#endif
#ifdef AETHER_JXL
void register_jxl_codec(std::vector<Codec>& v);
#endif
#ifdef AETHER_RSVG
void register_rsvg_codec(std::vector<Codec>& v);
#endif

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
    } catch (const std::length_error&) {
        stbi_image_free(rgba);
        if (err)
            *err = "image is too large to decode";
        return {};
    } catch (const std::exception& e) {
        stbi_image_free(rgba);
        if (err)
            *err = e.what();
        return {};
    } catch (...) {
        stbi_image_free(rgba);
        if (err)
            *err = "decode failed";
        return {};
    }
}

// stb encodes through a C callback, so exceptions must never cross it. The
// callback records failure instead and the wrapper turns it into an error.
struct StbWriteCtx {
    std::vector<uint8_t>* out = nullptr;
    bool failed = false;
};

void stb_write_cb(void* ctx, void* data, int size) {
    auto* c = static_cast<StbWriteCtx*>(ctx);
    if (!c || !c->out || c->failed)
        return;
    if (size < 0 || (size > 0 && !data)) {
        c->failed = true;
        return;
    }
    if (size == 0)
        return;
    try {
        const auto* bytes = static_cast<const uint8_t*>(data);
        c->out->insert(c->out->end(), bytes, bytes + size);
    } catch (...) {
        c->failed = true;
        c->out->clear();
    }
}

std::vector<uint8_t> encode_png(const Image& img, std::string* err) {
    std::vector<uint8_t> out;
    StbWriteCtx ctx{&out, false};
    const int ok = stbi_write_png_to_func(stb_write_cb, &ctx, img.w, img.h, 4,
                                          img.px.data(), img.w * 4);
    if ((!ok || ctx.failed) && err)
        *err = "png encode failed";
    if (!ok || ctx.failed)
        return {};
    return out;
}

std::vector<uint8_t> encode_bmp(const Image& img, std::string* err) {
    std::vector<uint8_t> out;
    StbWriteCtx ctx{&out, false};
    const int ok = stbi_write_bmp_to_func(stb_write_cb, &ctx, img.w, img.h, 4, img.px.data());
    if ((!ok || ctx.failed) && err)
        *err = "bmp encode failed";
    if (!ok || ctx.failed)
        return {};
    return out;
}

std::vector<uint8_t> encode_tga(const Image& img, std::string* err) {
    std::vector<uint8_t> out;
    StbWriteCtx ctx{&out, false};
    const int ok = stbi_write_tga_to_func(stb_write_cb, &ctx, img.w, img.h, 4, img.px.data());
    if ((!ok || ctx.failed) && err)
        *err = "tga encode failed";
    if (!ok || ctx.failed)
        return {};
    return out;
}

std::vector<uint8_t> encode_jpg(const Image& img, std::string* err) {
    try {
        std::vector<uint8_t> flat(static_cast<size_t>(img.w) * img.h * 3);
        for (size_t i = 0, p = 0; p < flat.size(); i += 4, p += 3) {
            const uint8_t a = img.px[i + 3];
            flat[p] = static_cast<uint8_t>(img.px[i] * a / 255);
            flat[p + 1] = static_cast<uint8_t>(img.px[i + 1] * a / 255);
            flat[p + 2] = static_cast<uint8_t>(img.px[i + 2] * a / 255);
        }
        std::vector<uint8_t> out;
        StbWriteCtx ctx{&out, false};
        const int ok = stbi_write_jpg_to_func(stb_write_cb, &ctx, img.w, img.h, 3,
                                              flat.data(), 92);
        if ((!ok || ctx.failed) && err)
            *err = "jpg encode failed";
        if (!ok || ctx.failed)
            return {};
        return out;
    } catch (const std::bad_alloc&) {
        if (err)
            *err = "not enough memory to encode JPEG image";
        return {};
    } catch (const std::length_error&) {
        if (err)
            *err = "JPEG image is too large to encode";
        return {};
    } catch (const std::exception& e) {
        if (err)
            *err = e.what();
        return {};
    } catch (...) {
        if (err)
            *err = "jpg encode failed";
        return {};
    }
}

void register_stb_codecs(std::vector<Codec>& v) {
    v.push_back({"png", {"png"}, decode_stb, encode_png, open_apng_animation_source});
    v.push_back({"jpeg", {"jpg", "jpeg", "jpe"}, decode_stb, encode_jpg, nullptr});
    v.push_back({"bmp", {"bmp"}, decode_stb, encode_bmp, nullptr});
    v.push_back({"tga", {"tga"}, decode_stb, encode_tga, nullptr});
    v.push_back({"gif", {"gif"}, decode_stb, nullptr, open_gif_animation_source});
    v.push_back({"hdr", {"hdr"}, decode_stb, nullptr, nullptr});
    v.push_back({"psd", {"psd"}, decode_stb, nullptr, nullptr});
    v.push_back({"pnm", {"pnm", "ppm", "pgm", "pbm"}, decode_stb, nullptr, nullptr});
    v.push_back({"pic", {"pic"}, decode_stb, nullptr, nullptr});
}

} // namespace

void register_svg_codec(std::vector<Codec>& v); // codec_svg.cpp

const std::vector<Codec>& codecs() {
    static const std::vector<Codec> all = [] {
        std::vector<Codec> v;
        // System backends are registered before the stb baseline so they are
        // preferred for decoding when present; stb remains the fallback.
#ifdef AETHER_LIBPNG
        register_libpng_codec(v);
#endif
#ifdef AETHER_LIBJPEG
        register_libjpeg_codec(v);
#endif
#ifdef AETHER_RAW
        register_raw_codec(v);
#endif
#ifdef AETHER_TIFF
        register_tiff_codec(v);
#endif
#ifdef AETHER_HEIF
        register_heif_codec(v);
#endif
#ifdef AETHER_JXL
        register_jxl_codec(v);
#endif
#ifdef AETHER_WEBP
        register_webp_codec(v);
#endif
#ifdef AETHER_RSVG
        register_rsvg_codec(v);
#endif
        register_stb_codecs(v);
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
        } catch (const std::exception& e) {
            local = e.what();
        } catch (...) {
            local = "decode failed";
        }
        if (!img.empty()) {
            try {
                const int orientation = exif_orientation(data, size);
                if (orientation > 1)
                    img = orient_image(img, orientation);
            } catch (const std::bad_alloc&) {
                if (err)
                    *err = "not enough memory to orient image";
                return false;
            } catch (const std::length_error&) {
                if (err)
                    *err = "image is too large to orient";
                return false;
            } catch (const std::exception& e) {
                if (err)
                    *err = e.what();
                return false;
            } catch (...) {
                if (err)
                    *err = "could not orient image";
                return false;
            }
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

bool decode_all_frames(AnimationSource* source, std::vector<AnimationFrame>* out,
                       std::string* err) {
    if (!source || !out)
        return false;
    out->clear();
    try {
        for (;;) {
            AnimationFrame f;
            std::string local;
            if (!source->next(&f, &local)) {
                if (!local.empty()) {
                    if (err)
                        *err = local;
                    out->clear();
                    return false;
                }
                break;
            }
            out->push_back(std::move(f));
        }
    } catch (const std::bad_alloc&) {
        out->clear();
        if (err)
            *err = "not enough memory to decode animation";
        return false;
    } catch (const std::length_error&) {
        out->clear();
        if (err)
            *err = "animation is too large to decode";
        return false;
    } catch (const std::exception& e) {
        out->clear();
        if (err)
            *err = e.what();
        return false;
    } catch (...) {
        out->clear();
        if (err)
            *err = "animation decode failed";
        return false;
    }
    if (out->empty()) {
        if (err && err->empty())
            *err = "animation has no frames";
        return false;
    }
    return true;
}

bool open_animation_source(const uint8_t* data, size_t size,
                           std::unique_ptr<AnimationSource>* out,
                           std::string* err) {
    if (!out || !data || size == 0)
        return false;
    out->reset();
    std::string first_err;
    for (const Codec& c : codecs()) {
        if (!c.open_animation)
            continue;
        std::string local;
        std::unique_ptr<AnimationSource> source;
        try {
            source = c.open_animation(data, size, &local);
        } catch (const std::bad_alloc&) {
            local = "not enough memory to decode animation";
        } catch (const std::length_error&) {
            local = "animation is too large to decode";
        } catch (const std::exception& e) {
            local = e.what();
        } catch (...) {
            local = "animation decode failed";
        }
        if (source) {
            *out = std::move(source);
            if (err)
                err->clear();
            return true;
        }
        if (first_err.empty() && !local.empty())
            first_err = local;
    }
    if (err && !first_err.empty())
        *err = first_err;
    return false;
}

bool decode_anim_frames(const uint8_t* data, size_t size,
                        std::vector<AnimationFrame>* out, std::string* err) {
    if (!out)
        return false;
    out->clear();
    std::unique_ptr<AnimationSource> source;
    if (!open_animation_source(data, size, &source, err))
        return false;
    return decode_all_frames(source.get(), out, err);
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

#ifndef AETHER_TIFF
int tiff_page_count(const uint8_t*, size_t) { return 1; }
#endif

bool read_file(const std::string& path, std::vector<uint8_t>* out, std::string* err,
               size_t max_bytes) {
    if (!out) {
        if (err)
            *err = "no output buffer";
        return false;
    }
    // Open once and inspect the descriptor: checking the path first and
    // reopening it later is a TOCTOU race (a regular file can be replaced by
    // a FIFO, which would block the open). O_NONBLOCK makes a FIFO open
    // return immediately; fstat then rejects anything non-regular.
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) {
        if (err)
            *err = "cannot open " + path;
        return false;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        if (err)
            *err = "cannot open " + path;
        return false;
    }
    const uint64_t file_size = static_cast<uint64_t>(st.st_size);
    if (file_size > max_bytes) {
        ::close(fd);
        if (err)
            *err = "file is too large (" + std::to_string(file_size) + " bytes, limit " +
                   std::to_string(max_bytes) + ")";
        return false;
    }

    try {
        out->resize(static_cast<size_t>(file_size));
    } catch (const std::bad_alloc&) {
        ::close(fd);
        if (err)
            *err = "not enough memory to read " + path;
        return false;
    } catch (const std::length_error&) {
        ::close(fd);
        if (err)
            *err = "file is too large";
        return false;
    } catch (...) {
        ::close(fd);
        if (err)
            *err = "not enough memory to read " + path;
        return false;
    }

    size_t done = 0;
    while (done < out->size()) {
        const ssize_t n = ::read(fd, out->data() + done, out->size() - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            const int saved = errno;
            ::close(fd);
            out->clear();
            if (err)
                *err = "read error: " + path + ": " + std::strerror(saved);
            return false;
        }
        if (n == 0)
            break; // the file shrank while reading
        done += static_cast<size_t>(n);
    }
    ::close(fd);
    if (done != out->size()) {
        out->clear();
        if (err)
            *err = "read error: " + path;
        return false;
    }
    return true;
}

} // namespace aether
