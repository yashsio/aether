#include "image/codecs.hpp"

#include "image/ops.hpp"

#include <tiffio.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

namespace aether {

namespace {

struct TiffReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;
};

tmsize_t read_proc(thandle_t handle, void* buf, tmsize_t n) {
    auto* r = static_cast<TiffReader*>(handle);
    if (!r || n <= 0 || r->pos >= r->size)
        return 0;
    const size_t avail = r->size - r->pos;
    const size_t take = std::min(static_cast<size_t>(n), avail);
    std::memcpy(buf, r->data + r->pos, take);
    r->pos += take;
    return static_cast<tmsize_t>(take);
}

toff_t seek_proc(thandle_t handle, toff_t off, int whence) {
    auto* r = static_cast<TiffReader*>(handle);
    if (!r)
        return static_cast<toff_t>(-1);
    int64_t base = 0;
    if (whence == SEEK_CUR)
        base = static_cast<int64_t>(r->pos);
    else if (whence == SEEK_END)
        base = static_cast<int64_t>(r->size);
    if (off > static_cast<toff_t>(INT64_MAX))
        return static_cast<toff_t>(-1);
    const int64_t target = base + static_cast<int64_t>(off);
    if (target < 0 || static_cast<size_t>(target) > r->size)
        return static_cast<toff_t>(-1);
    r->pos = static_cast<size_t>(target);
    return static_cast<toff_t>(r->pos);
}

int close_proc(thandle_t) { return 0; }

tmsize_t null_write_proc(thandle_t, void*, tmsize_t) { return -1; }

toff_t size_proc(thandle_t handle) {
    auto* r = static_cast<TiffReader*>(handle);
    return r ? static_cast<toff_t>(r->size) : 0;
}

int map_proc(thandle_t handle, void** base, toff_t* size) {
    auto* r = static_cast<TiffReader*>(handle);
    if (!r || !base || !size)
        return 0;
    *base = const_cast<uint8_t*>(r->data);
    *size = static_cast<toff_t>(r->size);
    return 1;
}

void unmap_proc(thandle_t, void*, toff_t) {}

bool tiff_signature(const uint8_t* data, size_t size) {
    return size >= 8 &&
           ((data[0] == 'I' && data[1] == 'I' && data[2] == 42 && data[3] == 0) ||
            (data[0] == 'M' && data[1] == 'M' && data[2] == 0 && data[3] == 42));
}

Image decode_tiff(const uint8_t* data, size_t size, std::string* err) {
    if (!tiff_signature(data, size))
        return {};

    TiffReader reader{data, size, 0};
    TIFF* tif = TIFFClientOpen("aether-memory", "rm", &reader, read_proc,
                               null_write_proc, seek_proc, close_proc, size_proc,
                               map_proc, unmap_proc);
    if (!tif) {
        if (err && err->empty())
            *err = "tiff open failed";
        return {};
    }

    uint32_t w = 0, h = 0;
    if (!TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w) ||
        !TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h)) {
        TIFFClose(tif);
        if (err && err->empty())
            *err = "tiff has no image dimensions";
        return {};
    }
    if (w > static_cast<uint32_t>(limits::kMaxImageSide) ||
        h > static_cast<uint32_t>(limits::kMaxImageSide)) {
        TIFFClose(tif);
        if (err) {
            *err = "TIFF image is too large (" + std::to_string(w) + "x" +
                   std::to_string(h) + " exceeds the decode limit)";
        }
        return {};
    }
    std::string reason;
    if (!check_dimensions(static_cast<int>(w), static_cast<int>(h),
                          limits::kMaxImagePixels, &reason, "TIFF image")) {
        TIFFClose(tif);
        if (err)
            *err = reason;
        return {};
    }

    try {
        // libtiff's RGBA reader transforms the stored raster to the requested
        // orientation, but only supports flips and would distort rotated
        // images. Request the stored orientation to get the raw raster, then
        // apply the EXIF/TIFF orientation ourselves.
        uint16_t stored_orientation = ORIENTATION_TOPLEFT;
        if (!TIFFGetField(tif, TIFFTAG_ORIENTATION, &stored_orientation))
            stored_orientation = ORIENTATION_TOPLEFT;
        const int orientation =
            (stored_orientation >= 1 && stored_orientation <= 8)
                ? static_cast<int>(stored_orientation)
                : 1;
        std::vector<uint32_t> raster(static_cast<size_t>(w) * h);
        const int read_ok = TIFFReadRGBAImageOriented(
            tif, w, h, raster.data(), static_cast<int>(orientation), 0);
        TIFFClose(tif);
        tif = nullptr;
        if (!read_ok) {
            if (err && err->empty())
                *err = "tiff decode failed";
            return {};
        }

        Image img = Image::create(static_cast<int>(w), static_cast<int>(h));
        for (int y = 0; y < img.h; ++y) {
            uint8_t* dst = img.row(y);
            const uint32_t* src = raster.data() + static_cast<size_t>(y) * w;
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t p = src[x];
                dst[x * 4] = TIFFGetR(p);
                dst[x * 4 + 1] = TIFFGetG(p);
                dst[x * 4 + 2] = TIFFGetB(p);
                dst[x * 4 + 3] = TIFFGetA(p);
            }
        }
        if (orientation > 1)
            img = orient_image(img, orientation);
        return img;
    } catch (const std::bad_alloc&) {
        if (tif)
            TIFFClose(tif);
        if (err)
            *err = "not enough memory to decode TIFF image";
        return {};
    } catch (const std::length_error&) {
        if (tif)
            TIFFClose(tif);
        if (err)
            *err = "TIFF image is too large to decode";
        return {};
    } catch (const std::exception& e) {
        if (tif)
            TIFFClose(tif);
        if (err)
            *err = e.what();
        return {};
    } catch (...) {
        if (tif)
            TIFFClose(tif);
        if (err)
            *err = "tiff decode failed";
        return {};
    }
}

struct TiffWriter {
    std::vector<uint8_t> data;
    size_t pos = 0;
};

tmsize_t write_proc(thandle_t handle, void* buf, tmsize_t n) {
    auto* w = static_cast<TiffWriter*>(handle);
    if (!w || n < 0)
        return -1;
    const size_t count = static_cast<size_t>(n);
    if (count > SIZE_MAX - w->pos)
        return -1;
    const size_t end = w->pos + count;
    if (end > w->data.size()) {
        try {
            w->data.resize(end, 0);
        } catch (...) {
            return -1;
        }
    }
    if (count > 0)
        std::memcpy(w->data.data() + w->pos, buf, count);
    w->pos = end;
    return n;
}

tmsize_t write_read_proc(thandle_t, void*, tmsize_t) { return 0; }

toff_t write_seek_proc(thandle_t handle, toff_t off, int whence) {
    auto* w = static_cast<TiffWriter*>(handle);
    if (!w)
        return static_cast<toff_t>(-1);
    int64_t base = 0;
    if (whence == SEEK_CUR)
        base = static_cast<int64_t>(w->pos);
    else if (whence == SEEK_END)
        base = static_cast<int64_t>(w->data.size());
    if (off > static_cast<toff_t>(INT64_MAX))
        return static_cast<toff_t>(-1);
    const int64_t target = base + static_cast<int64_t>(off);
    if (target < 0)
        return static_cast<toff_t>(-1);
    w->pos = static_cast<size_t>(target);
    return static_cast<toff_t>(w->pos);
}

toff_t write_size_proc(thandle_t handle) {
    auto* w = static_cast<TiffWriter*>(handle);
    return w ? static_cast<toff_t>(w->data.size()) : 0;
}

int write_map_proc(thandle_t, void**, toff_t*) { return 0; }
void write_unmap_proc(thandle_t, void*, toff_t) {}

std::vector<uint8_t> encode_tiff(const Image& img, std::string* err) {
    if (img.empty())
        return {};

    TiffWriter writer;
    TIFF* tif = TIFFClientOpen("aether-memory", "w", &writer, write_read_proc,
                               write_proc, write_seek_proc, close_proc, write_size_proc,
                               write_map_proc, write_unmap_proc);
    if (!tif) {
        if (err && err->empty())
            *err = "tiff writer init failed";
        return {};
    }

    uint16_t extra = EXTRASAMPLE_UNASSALPHA;
    const bool fields_ok =
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, static_cast<uint32_t>(img.w)) == 1 &&
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, static_cast<uint32_t>(img.h)) == 1 &&
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 4) == 1 &&
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8) == 1 &&
        TIFFSetField(tif, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT) == 1 &&
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) == 1 &&
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB) == 1 &&
        TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 1, &extra) == 1 &&
        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE) == 1 &&
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, TIFFDefaultStripSize(tif, 0)) == 1;
    if (!fields_ok) {
        TIFFClose(tif);
        if (err && err->empty())
            *err = "tiff writer field setup failed";
        return {};
    }

    for (int y = 0; y < img.h; ++y) {
        if (TIFFWriteScanline(tif, const_cast<uint8_t*>(img.row(y)), y, 0) < 0) {
            TIFFClose(tif);
            if (err && err->empty())
                *err = "tiff write failed";
            return {};
        }
    }
    TIFFClose(tif);
    if (writer.data.empty()) {
        if (err && err->empty())
            *err = "tiff encode failed";
        return {};
    }
    return std::move(writer.data);
}

} // namespace

int tiff_page_count(const uint8_t* data, size_t size) {
    if (!tiff_signature(data, size))
        return 1;
    TiffReader reader{data, size, 0};
    TIFF* tif = TIFFClientOpen("aether-memory", "rm", &reader, read_proc,
                               null_write_proc, seek_proc, close_proc, size_proc,
                               map_proc, unmap_proc);
    if (!tif)
        return 0; // malformed TIFF: callers must treat it as unsafe to replace
    const int pages = static_cast<int>(TIFFNumberOfDirectories(tif));
    TIFFClose(tif);
    return pages > 0 ? pages : 0;
}

void register_tiff_codec(std::vector<Codec>& v) {
    v.push_back({"tiff", {"tif", "tiff"}, decode_tiff, encode_tiff, nullptr});
}

} // namespace aether
