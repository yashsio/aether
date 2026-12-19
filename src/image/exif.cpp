#include "image/exif.hpp"

#include <cstring>

namespace aether {

namespace {

uint16_t rd16(const uint8_t* p, bool little) {
    return little ? static_cast<uint16_t>(p[0] | (p[1] << 8))
                  : static_cast<uint16_t>((p[0] << 8) | p[1]);
}

uint32_t rd32(const uint8_t* p, bool little) {
    return little ? (static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
                     (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24))
                  : ((static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                     (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]));
}

// Parse a TIFF header + IFD0 looking only for tag 0x0112 (Orientation).
int parse_tiff_orientation(const uint8_t* d, size_t n) {
    if (n < 8)
        return 1;
    bool little;
    if (d[0] == 'I' && d[1] == 'I')
        little = true;
    else if (d[0] == 'M' && d[1] == 'M')
        little = false;
    else
        return 1;
    if (rd16(d + 2, little) != 42)
        return 1;
    const uint32_t ifd = rd32(d + 4, little);
    if (ifd > n || n - ifd < 2)
        return 1;
    uint16_t count = rd16(d + ifd, little);
    if (count > 4096)
        count = 4096; // sanity bound; IFD0 never needs that many entries
    for (uint32_t i = 0; i < count; ++i) {
        const size_t entry = static_cast<size_t>(ifd) + 2 + static_cast<size_t>(i) * 12;
        if (entry + 12 > n)
            break;
        const uint16_t tag = rd16(d + entry, little);
        if (tag != 0x0112)
            continue;
        const uint16_t type = rd16(d + entry + 2, little);
        const uint32_t cnt = rd32(d + entry + 4, little);
        if (type != 3 || cnt < 1) // SHORT
            return 1;
        const uint16_t value = rd16(d + entry + 8, little);
        return (value >= 1 && value <= 8) ? static_cast<int>(value) : 1;
    }
    return 1;
}

int jpeg_orientation(const uint8_t* d, size_t n) {
    if (n < 4)
        return 1;
    size_t pos = 2;
    while (pos + 2 <= n) {
        if (d[pos] != 0xFF)
            break;
        while (pos < n && d[pos] == 0xFF)
            ++pos;
        if (pos >= n)
            break;
        const uint8_t marker = d[pos++];
        if (marker == 0xD9 || marker == 0xDA) // EOI / start of scan
            break;
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) // standalone
            continue;
        if (pos + 2 > n)
            break;
        const size_t len = static_cast<size_t>((d[pos] << 8) | d[pos + 1]);
        if (len < 2 || pos + len > n)
            break;
        const uint8_t* payload = d + pos + 2;
        const size_t payload_len = len - 2;
        if (marker == 0xE1 && payload_len > 6 && std::memcmp(payload, "Exif\0\0", 6) == 0) {
            const int o = parse_tiff_orientation(payload + 6, payload_len - 6);
            if (o != 1)
                return o;
        }
        pos += len;
    }
    return 1;
}

int png_orientation(const uint8_t* d, size_t n) {
    static const uint8_t kSig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    if (n < 8 || std::memcmp(d, kSig, 8) != 0)
        return 1;
    size_t pos = 8;
    while (pos + 12 <= n) {
        const uint32_t len = (static_cast<uint32_t>(d[pos]) << 24) |
                             (static_cast<uint32_t>(d[pos + 1]) << 16) |
                             (static_cast<uint32_t>(d[pos + 2]) << 8) |
                             static_cast<uint32_t>(d[pos + 3]);
        if (len > n - pos - 12)
            break;
        const uint8_t* type = d + pos + 4;
        const uint8_t* data = d + pos + 8;
        if (std::memcmp(type, "eXIf", 4) == 0) {
            const int o = parse_tiff_orientation(data, len);
            if (o != 1)
                return o;
        }
        if (std::memcmp(type, "IEND", 4) == 0)
            break;
        pos += 12 + static_cast<size_t>(len);
    }
    return 1;
}

} // namespace

int exif_orientation(const uint8_t* data, size_t size) {
    if (!data || size == 0)
        return 1;
    if (size >= 2 && data[0] == 0xFF && data[1] == 0xD8)
        return jpeg_orientation(data, size);
    if (size >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G')
        return png_orientation(data, size);
    return 1;
}

} // namespace aether
