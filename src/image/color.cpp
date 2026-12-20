#include "image/color.hpp"

#include <lcms2.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>

#ifdef AETHER_ZLIB
#include <zlib.h>
#endif

namespace aether {

namespace {

uint32_t be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

uint32_t le32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[3]) << 24) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[1]) << 8) | p[0];
}

// --- JPEG: APP2 segments carrying "ICC_PROFILE\0" + seq + count -------------

std::vector<uint8_t> jpeg_icc(const uint8_t* data, size_t size) {
    if (size < 4 || data[0] != 0xFF || data[1] != 0xD8)
        return {};
    std::vector<std::vector<uint8_t>> chunks;
    int expected = 0;
    size_t i = 2; // after SOI
    while (i + 4 <= size) {
        if (data[i] != 0xFF) {
            ++i;
            continue;
        }
        size_t j = i + 1;
        while (j < size && data[j] == 0xFF)
            ++j; // fill bytes
        if (j >= size)
            break;
        const uint8_t marker = data[j];
        if (marker == 0x00) { // stuffed byte
            i = j + 1;
            continue;
        }
        if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
            i = j + 1;
            continue;
        }
        if (marker == 0xD9 || marker == 0xDA) // EOI / start of scan
            break;
        if (j + 3 > size)
            break;
        const size_t len = (static_cast<size_t>(data[j + 1]) << 8) | data[j + 2];
        if (len < 2 || j + 1 + len > size)
            break;
        const uint8_t* payload = data + j + 3;
        const size_t payload_len = len - 2;
        if (marker == 0xE2 && payload_len >= 14 &&
            std::memcmp(payload, "ICC_PROFILE\0", 12) == 0) {
            const int seq = payload[12];
            const int count = payload[13];
            if (seq >= 1 && seq <= count && count > 0) {
                if (expected == 0)
                    expected = count;
                if (count == expected) {
                    if (chunks.size() < static_cast<size_t>(count))
                        chunks.resize(static_cast<size_t>(count));
                    chunks[static_cast<size_t>(seq - 1)]
                        .assign(payload + 14, payload + payload_len);
                }
            }
        }
        i = j + 1 + len;
    }
    std::vector<uint8_t> out;
    if (expected <= 0)
        return out;
    for (const auto& c : chunks) {
        if (c.empty())
            return {};
        out.insert(out.end(), c.begin(), c.end());
    }
    return out;
}

// --- PNG: iCCP chunk (name NUL, compression method, zlib stream) ------------

std::vector<uint8_t> png_icc(const uint8_t* data, size_t size) {
#ifdef AETHER_ZLIB
    static const uint8_t signature[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (size < 8 || std::memcmp(data, signature, 8) != 0)
        return {};
    constexpr size_t kMaxProfile = 4u << 20;
    size_t i = 8;
    while (i + 12 <= size) {
        const uint32_t len = be32(data + i);
        if (len > size - i - 12)
            break;
        const uint8_t* type = data + i + 4;
        const uint8_t* payload = data + i + 8;
        if (std::memcmp(type, "iCCP", 4) == 0) {
            size_t n = 0;
            while (n < len && payload[n] != 0)
                ++n;
            if (n + 2 > len || payload[n + 1] != 0)
                return {};
            z_stream z{};
            if (inflateInit(&z) != Z_OK)
                return {};
            z.next_in = const_cast<Bytef*>(payload + n + 2);
            z.avail_in = static_cast<uInt>(std::min<size_t>(len - n - 2, UINT_MAX));
            std::vector<uint8_t> out;
            uint8_t buf[4096];
            int ret = Z_OK;
            while (ret == Z_OK) {
                z.next_out = buf;
                z.avail_out = sizeof(buf);
                ret = inflate(&z, Z_NO_FLUSH);
                if (ret != Z_OK && ret != Z_STREAM_END)
                    break;
                out.insert(out.end(), buf, buf + (sizeof(buf) - z.avail_out));
                if (out.size() > kMaxProfile) {
                    ret = Z_DATA_ERROR;
                    break;
                }
                if (z.avail_in == 0 && ret == Z_OK)
                    break;
            }
            inflateEnd(&z);
            if (ret != Z_STREAM_END)
                return {};
            return out;
        }
        if (std::memcmp(type, "IDAT", 4) == 0) // iCCP must precede the pixels
            break;
        i += 12 + len;
    }
#endif
    return {};
}

// --- WebP: RIFF chunks, ICCP ------------------------------------------------

std::vector<uint8_t> webp_icc(const uint8_t* data, size_t size) {
    if (size < 12 || std::memcmp(data, "RIFF", 4) != 0 ||
        std::memcmp(data + 8, "WEBP", 4) != 0)
        return {};
    size_t i = 12;
    while (i + 8 <= size) {
        const uint32_t len = le32(data + i + 4);
        if (len > size - i - 8)
            break;
        if (std::memcmp(data + i, "ICCP", 4) == 0)
            return std::vector<uint8_t>(data + i + 8, data + i + 8 + len);
        i += 8 + len + (len & 1);
    }
    return {};
}

// --- HEIF/AVIF: ISO-BMFF, colr box of type prof/rICC in the item properties -

std::vector<uint8_t> heif_boxes(const uint8_t* data, size_t size, int depth) {
    if (depth > 6)
        return {};
    size_t i = 0;
    while (i + 8 <= size) {
        uint64_t len = be32(data + i);
        const uint8_t* type = data + i + 4;
        size_t header = 8;
        if (len == 1) {
            if (i + 16 > size)
                break;
            len = (static_cast<uint64_t>(be32(data + i + 8)) << 32) | be32(data + i + 12);
            header = 16;
        } else if (len == 0) {
            len = size - i;
        }
        if (len < header || len > size - i)
            break;
        const uint8_t* payload = data + i + header;
        const size_t payload_len = static_cast<size_t>(len) - header;

        if (std::memcmp(type, "colr", 4) == 0 && payload_len >= 4 &&
            (std::memcmp(payload, "prof", 4) == 0 ||
             std::memcmp(payload, "rICC", 4) == 0)) {
            return std::vector<uint8_t>(payload + 4, payload + payload_len);
        }
        // Only descend into the metadata property containers. Parsing other
        // boxes (media data, free space) risks mistaking payload bytes for a
        // color profile.
        if (std::memcmp(type, "meta", 4) == 0 && payload_len >= 4) {
            auto found = heif_boxes(payload + 4, payload_len - 4, depth + 1);
            if (!found.empty())
                return found;
        } else if (std::memcmp(type, "iprp", 4) == 0 ||
                   std::memcmp(type, "ipco", 4) == 0) {
            auto found = heif_boxes(payload, payload_len, depth + 1);
            if (!found.empty())
                return found;
        }
        i += static_cast<size_t>(len);
    }
    return {};
}

std::vector<uint8_t> heif_icc(const uint8_t* data, size_t size) {
    if (size < 12 || std::memcmp(data + 4, "ftyp", 4) != 0)
        return {};
    return heif_boxes(data, size, 0);
}

} // namespace

std::vector<uint8_t> extract_icc_profile(const uint8_t* data, size_t size) {
    if (!data || size < 12)
        return {};
    // Dispatch on the container signature so a large file is never scanned
    // byte by byte and an embedded thumbnail cannot provide a false profile.
    if (data[0] == 0xFF && data[1] == 0xD8)
        return jpeg_icc(data, size);
    static const uint8_t png_sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (std::memcmp(data, png_sig, 8) == 0)
        return png_icc(data, size);
    if (std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0)
        return webp_icc(data, size);
    if (std::memcmp(data + 4, "ftyp", 4) == 0)
        return heif_icc(data, size);
    return {};
}

bool color_manage_image(const std::vector<uint8_t>& icc, Image* img, std::string* err) {
    if (!img || img->empty() || icc.empty()) {
        if (err)
            *err = "nothing to color manage";
        return false;
    }
    if (icc.size() > std::numeric_limits<cmsUInt32Number>::max()) {
        if (err)
            *err = "ICC profile is too large";
        return false;
    }
    cmsHPROFILE src = cmsOpenProfileFromMem(icc.data(), static_cast<cmsUInt32Number>(icc.size()));
    if (!src) {
        if (err)
            *err = "invalid ICC profile";
        return false;
    }
    if (cmsGetColorSpace(src) != cmsSigRgbData) {
        // The decoded image is always RGB(A); a gray or CMYK profile cannot
        // be applied to it meaningfully.
        cmsCloseProfile(src);
        if (err)
            *err = "unsupported ICC profile color space";
        return false;
    }
    cmsHPROFILE dst = cmsCreate_sRGBProfile();
    if (!dst) {
        cmsCloseProfile(src);
        if (err)
            *err = "cannot create sRGB profile";
        return false;
    }
    cmsHTRANSFORM transform =
        // COPY_ALPHA keeps the RGBA alpha byte; without it lcms zeroes the
        // extra channel.
        cmsCreateTransform(src, TYPE_RGBA_8, dst, TYPE_RGBA_8, INTENT_PERCEPTUAL,
                           cmsFLAGS_BLACKPOINTCOMPENSATION | cmsFLAGS_COPY_ALPHA);
    cmsCloseProfile(src);
    cmsCloseProfile(dst);
    if (!transform) {
        if (err)
            *err = "unsupported ICC profile";
        return false;
    }

    bool ok = false;
    try {
        std::vector<uint8_t> tmp(img->px.size());
        cmsDoTransform(transform, img->px.data(), tmp.data(),
                       static_cast<cmsUInt32Number>(img->px.size() / 4));
        img->px.swap(tmp);
        ok = true;
    } catch (const std::bad_alloc&) {
        if (err)
            *err = "not enough memory to apply the ICC profile";
    } catch (const std::length_error&) {
        if (err)
            *err = "image is too large to apply the ICC profile";
    }
    cmsDeleteTransform(transform);
    return ok;
}

} // namespace aether
