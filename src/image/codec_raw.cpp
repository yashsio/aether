#include "image/codecs.hpp"

#include <libraw/libraw.h>

#include <cstring>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>

namespace aether {

namespace {

// Cheap container sniff so arbitrary data does not reach libraw. TIFF-based
// RAW files (DNG, CR2, NEF, ARW, PEF, SRW, ...) are validated by libraw
// itself; this only rejects data that cannot possibly be a RAW container.
bool raw_signature(const uint8_t* data, size_t size) {
    if (!data || size < 8)
        return false;
    const bool tiff =
        (data[0] == 'I' && data[1] == 'I' &&
         ((data[2] == 42 && data[3] == 0) || (data[2] == 'U' && data[3] == 0))) ||
        (data[0] == 'M' && data[1] == 'M' && data[2] == 0 && data[3] == 42);
    if (tiff)
        return true;
    if (size >= 15 && std::memcmp(data, "FUJIFILMCCD-RAW", 15) == 0)
        return true; // RAF
    if (size >= 12 && std::memcmp(data + 4, "ftyp", 4) == 0 &&
        std::memcmp(data + 8, "crx ", 4) == 0)
        return true; // CR3 (ISO-BMFF)
    if (std::memcmp(data, "IIRO", 4) == 0 || std::memcmp(data, "MMOR", 4) == 0)
        return true; // ORF
    if (std::memcmp(data, "MRM", 3) == 0)
        return true; // Minolta
    if (size >= 14 && std::memcmp(data, "II\x1a\x00\x00\x00HEAPCCDR", 14) == 0)
        return true; // CRW
    return false;
}

Image decode_raw(const uint8_t* data, size_t size, std::string* err) {
    if (!raw_signature(data, size))
        return {};

    try {
        LibRaw raw;
        // 8-bit sRGB output: Aether displays 8-bit RGBA and applies no profile.
        raw.imgdata.params.output_bps = 8;
        raw.imgdata.params.output_color = 1;
        const int opened = raw.open_buffer(data, size);
        if (opened != LIBRAW_SUCCESS) {
            if (err)
                *err = std::string("raw: ") + libraw_strerror(opened);
            return {};
        }

        std::string reason;
        if (!check_dimensions(raw.imgdata.sizes.width, raw.imgdata.sizes.height,
                              limits::kMaxImagePixels, &reason, "RAW image")) {
            if (err)
                *err = reason;
            return {};
        }

        const int unpacked = raw.unpack();
        if (unpacked != LIBRAW_SUCCESS) {
            if (err)
                *err = std::string("raw: ") + libraw_strerror(unpacked);
            return {};
        }
        const int processed = raw.dcraw_process();
        if (processed != LIBRAW_SUCCESS) {
            if (err)
                *err = std::string("raw: ") + libraw_strerror(processed);
            return {};
        }

        int mem_err = LIBRAW_SUCCESS;
        libraw_processed_image_t* mem = raw.dcraw_make_mem_image(&mem_err);
        if (!mem || mem_err != LIBRAW_SUCCESS) {
            if (err)
                *err = std::string("raw: ") + libraw_strerror(mem_err);
            if (mem)
                LibRaw::dcraw_clear_mem(mem);
            return {};
        }
        // The processed buffer is released by libraw's own deleter on every
        // path, including exceptions from Image::create below.
        const std::unique_ptr<libraw_processed_image_t, decltype(&LibRaw::dcraw_clear_mem)>
            mem_guard(mem, &LibRaw::dcraw_clear_mem);
        if (mem->type != LIBRAW_IMAGE_BITMAP || mem->bits != 8 ||
            (mem->colors != 3 && mem->colors != 4) || mem->width == 0 ||
            mem->height == 0) {
            if (err)
                *err = "raw: unsupported output image";
            return {};
        }
        // Orientation handling can swap or pad the dimensions slightly, so
        // re-check the final size before allocating.
        if (!check_dimensions(mem->width, mem->height, limits::kMaxImagePixels,
                              &reason, "RAW image")) {
            if (err)
                *err = reason;
            return {};
        }

        const int w = mem->width, h = mem->height;
        const int channels = mem->colors;
        if (static_cast<size_t>(mem->data_size) <
            static_cast<size_t>(w) * static_cast<size_t>(h) *
                static_cast<size_t>(channels)) {
            if (err)
                *err = "raw: decoded image is truncated";
            return {};
        }
        Image img = Image::create(w, h);
        const uint8_t* src = mem->data;
        for (int y = 0; y < h; ++y) {
            uint8_t* dst = img.row(y);
            for (int x = 0; x < w; ++x) {
                dst[x * 4] = src[0];
                dst[x * 4 + 1] = src[1];
                dst[x * 4 + 2] = src[2];
                dst[x * 4 + 3] = channels == 4 ? src[3] : 255;
                src += channels;
            }
        }
        return img;
    } catch (const std::bad_alloc&) {
        if (err)
            *err = "not enough memory to decode RAW image";
        return {};
    } catch (const std::length_error&) {
        if (err)
            *err = "RAW image is too large to decode";
        return {};
    }
}

} // namespace

void register_raw_codec(std::vector<Codec>& v) {
    // No encoder: RAW is camera data, so saving a rotation fails cleanly.
    v.push_back({"raw",
                 {"3fr", "arw", "cr2", "cr3", "crw", "dcr", "dng", "erf", "iiq",
                  "k25", "kdc", "mef", "mos", "mrw", "nef", "nrw", "orf", "pef",
                  "raf", "raw", "rw2", "rwl", "sr2", "srf", "srw", "x3f"},
                 decode_raw, nullptr, nullptr});
}

} // namespace aether
