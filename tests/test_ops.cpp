#include "font_data.hpp"
#include "image/codecs.hpp"
#include "image/directory.hpp"
#include "image/image.hpp"
#include "image/ops.hpp"
#include "image/exif.hpp"
#include "image/loader.hpp"
#include "render/render.hpp"
#include "text/text.hpp"
#include "image/trash.hpp"
#include "platform/uri_list.hpp"

#ifdef AETHER_LCMS2
#include "image/color.hpp"
#endif

#ifdef AETHER_TIFF
#include <tiffio.h>
#endif

#include <sys/stat.h>

#ifdef AETHER_LCMS2
#include <lcms2.h>
#ifdef AETHER_ZLIB
#include <zlib.h>
#endif
#endif

#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                     \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            ++g_failures;                                                               \
        }                                                                               \
    } while (0)

using aether::Image;

// A pixel with distinct, recognizable channel bytes.
void put(Image& img, int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    uint8_t* p = img.row(y) + x * 4;
    p[0] = r;
    p[1] = g;
    p[2] = b;
    p[3] = a;
}

void get(const Image& img, int x, int y, uint8_t out[4]) {
    std::memcpy(out, img.row(y) + x * 4, 4);
}

bool pixels_equal(const Image& a, const Image& b) {
    return a.w == b.w && a.h == b.h && a.px == b.px;
}

void test_utf8_decode() {
    using aether::utf8_next;
    size_t i = 0;
    CHECK(utf8_next(std::string("\xD0\x96"), i) == 0x416); // Ж
    CHECK(i == 2);
    const std::string cjk = "\xE4\xB8\xAD"; // 中
    i = 0;
    CHECK(utf8_next(cjk, i) == 0x4E2D);
    CHECK(i == cjk.size());
    const std::string emoji = "\xF0\x9F\x98\x80"; // 😀
    i = 0;
    CHECK(utf8_next(emoji, i) == 0x1F600);
    const std::string truncated = "\xD0";
    i = 0;
    CHECK(utf8_next(truncated, i) == 0xD0);
    CHECK(i == 1);
    i = 0;
    CHECK(utf8_next(std::string("A"), i) == 'A');
}

void test_font_wrap_hard_break() {
    aether::Font font;
    CHECK(font.load(kFontData, sizeof(kFontData)));
    const int w = font.advance(16, 'W');
    CHECK(w > 0);
    const std::string word(20, 'W');
    const int max_w = w * 3 + w / 2;
    CHECK(font.text_width(16, word) > max_w);
    const std::vector<std::string> lines = font.wrap(16, word, max_w);
    CHECK(lines.size() >= 2);
    size_t chars = 0;
    for (const std::string& line : lines) {
        CHECK(!line.empty());
        CHECK(font.text_width(16, line) <= max_w || line.size() == 1);
        chars += line.size();
    }
    CHECK(chars == word.size());

    // Explicit newlines still force breaks alongside hard wrapping.
    const std::string mixed = "WWWWWWWWWWWWWWWWWWWW\nend";
    const std::vector<std::string> mixed_lines = font.wrap(16, mixed, max_w);
    CHECK(mixed_lines.size() >= 3);
    CHECK(mixed_lines.back() == "end");
}

void test_uri_list() {
    using aether::parse_file_uri_list;
    const std::string list =
        "# comment\r\n"
        "file:///tmp/a%20b.png\r\n"
        "https://example.com/remote.png\n"
        "file://localhost/tmp/local.png\n"
        "file://otherhost/tmp/remote.png\n"
        "file:///tmp/nul%00byte.png\n"
        "\n";
    const std::vector<std::string> paths = parse_file_uri_list(list);
    CHECK(paths.size() == 2);
    if (paths.size() == 2) {
        CHECK(paths[0] == "/tmp/a b.png");
        CHECK(paths[1] == "/tmp/local.png");
    }
    CHECK(parse_file_uri_list("").empty());
}

void test_natural_less() {
    using aether::natural_less;
    CHECK(natural_less("img2.png", "img10.png"));
    CHECK(!natural_less("img10.png", "img2.png"));
    CHECK(!natural_less("img2.png", "img2.png"));
    CHECK(natural_less("img1.png", "img2.png"));
    // equal numeric runs: fewer leading zeros first
    CHECK(natural_less("img2", "img002"));
    CHECK(!natural_less("img002", "img2"));
    // numeric decision wins before suffixes are compared
    CHECK(natural_less("img2a", "img10b"));
    CHECK(natural_less("a", "ab"));
    CHECK(!natural_less("ab", "a"));
    // case-sensitive tie-break like strcmp
    CHECK(natural_less("A.png", "a.png"));
}

void test_rotate_quarters() {
    // 2x1 row: A B. 90 CW -> column A (top), B (bottom).
    Image row = Image::create(2, 1);
    put(row, 0, 0, 10, 11, 12, 13);
    put(row, 1, 0, 20, 21, 22, 23);

    Image cw = aether::rotate_quarters(row, 1);
    CHECK(cw.w == 1 && cw.h == 2);
    uint8_t p[4];
    get(cw, 0, 0, p);
    CHECK(p[0] == 10 && p[3] == 13);
    get(cw, 0, 1, p);
    CHECK(p[0] == 20 && p[3] == 23);

    // 180 keeps dims, flips both axes.
    Image h = aether::rotate_quarters(row, 2);
    CHECK(h.w == 2 && h.h == 1);
    get(h, 0, 0, p);
    CHECK(p[0] == 20);
    get(h, 1, 0, p);
    CHECK(p[0] == 10);

    // 4x2 rectangle through a full turn: every pixel returns home.
    Image rect = Image::create(4, 2);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 4; ++x)
            put(rect, x, y, static_cast<uint8_t>(x), static_cast<uint8_t>(y + 10), 0, 255);
    CHECK(pixels_equal(aether::rotate_quarters(rect, 4), rect));
    // 270 CW then 90 CW == identity.
    Image back = aether::rotate_quarters(aether::rotate_quarters(rect, 3), 1);
    CHECK(pixels_equal(back, rect));
    // 90 four times == identity (and the intermediate dims swap properly).
    Image r = rect;
    for (int i = 0; i < 4; ++i)
        r = aether::rotate_quarters(r, 1);
    CHECK(pixels_equal(r, rect));

    // Non-square regression: rotation must stay in bounds (90 CW of a
    // 3x1 is a 1x3 column: src(0)->dst top).
    Image wide = Image::create(3, 1);
    put(wide, 0, 0, 1, 0, 0, 255);
    put(wide, 1, 0, 2, 0, 0, 255);
    put(wide, 2, 0, 3, 0, 0, 255);
    Image col = aether::rotate_quarters(wide, 1);
    CHECK(col.w == 1 && col.h == 3);
    get(col, 0, 0, p);
    CHECK(p[0] == 1);
    get(col, 0, 2, p);
    CHECK(p[0] == 3);
}

void test_build_mips() {
    Image src = Image::create(8, 4);
    // Checker-ish known values.
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 8; ++x) {
            const uint8_t v = static_cast<uint8_t>((y * 8 + x) * 4);
            put(src, x, y, v, v, v, 255);
        }

    // Levels are the halved sizes below full resolution: 8x4 -> 4x2 -> 2x1 -> 1x1.
    const std::vector<Image> mips = aether::build_mip_levels(src);
    CHECK(mips.size() == 3);
    CHECK(mips[0].w == 4 && mips[0].h == 2);
    CHECK(mips[1].w == 2 && mips[1].h == 1);
    CHECK(mips[2].w == 1 && mips[2].h == 1);

    // Level 0 pixel (0,0) = average of src 2x2 block (0,0),(1,0),(0,1),(1,1):
    // values 0, 4, 32, 36 -> mean 18; opaque so premultiplication is identity.
    uint8_t p[4];
    get(mips[0], 0, 0, p);
    CHECK(p[0] == 18 && p[3] == 255);

    // Transparent pixels are averaged premultiplied: one opaque red plus three
    // transparent black gives premultiplied (64, 0, 0, 64), not straight red.
    Image alpha = Image::create(2, 2);
    put(alpha, 0, 0, 255, 0, 0, 255);
    put(alpha, 1, 0, 0, 0, 0, 0);
    put(alpha, 0, 1, 0, 0, 0, 0);
    put(alpha, 1, 1, 0, 0, 0, 0);
    const std::vector<Image> amips = aether::build_mip_levels(alpha);
    CHECK(amips.size() == 1);
    get(amips[0], 0, 0, p);
    CHECK(p[0] == 64 && p[1] == 0 && p[2] == 0 && p[3] == 64);

    // Odd dimensions clamp instead of falling off the edge: 5 -> 2 -> 1.
    Image odd = Image::create(5, 3);
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 5; ++x)
            put(odd, x, y, 100, 100, 100, 255);
    const std::vector<Image> omips = aether::build_mip_levels(odd);
    CHECK(omips.size() == 2);
    CHECK(omips[0].w == 2 && omips[0].h == 1);
    CHECK(omips[1].w == 1 && omips[1].h == 1);
    get(omips[0], 1, 0, p);
    CHECK(p[0] == 100); // clamped duplicate columns stay uniform

    CHECK(aether::build_mip_levels(Image{}).empty());
}

void test_codec_roundtrip() {
    Image src = Image::create(16, 9);
    for (int y = 0; y < 9; ++y)
        for (int x = 0; x < 16; ++x)
            put(src, x, y, static_cast<uint8_t>(x * 16), static_cast<uint8_t>(y * 28),
                static_cast<uint8_t>(x ^ y), 255);

    // Lossless formats: exact roundtrip through the codec registry.
    for (const char* ext : {"png", "bmp", "tga"}) {
        const aether::Codec* codec = aether::codec_for_extension(ext);
        CHECK(codec != nullptr);
        if (!codec || !codec->encode)
            continue;
        std::string err;
        const std::vector<uint8_t> bytes = codec->encode(src, &err);
        CHECK(!bytes.empty());
        Image out;
        CHECK(aether::decode_image(bytes.data(), bytes.size(), &out, &err));
        CHECK(pixels_equal(out, src));
    }

    // Extension lookup is case-insensitive.
    CHECK(aether::codec_for_extension("PNG") != nullptr);
    CHECK(aether::codec_for_extension("JpEg") != nullptr);
#ifdef AETHER_WEBP
    CHECK(aether::codec_for_extension("webp") != nullptr);
#else
    CHECK(aether::codec_for_extension("webp") == nullptr); // not compiled in
#endif
    CHECK(aether::codec_for_extension("xyz") == nullptr);

    // JPEG: decode must succeed with matching dims (lossy content).
    {
        const aether::Codec* jpg = aether::codec_for_extension("jpg");
        CHECK(jpg && jpg->encode);
        if (jpg && jpg->encode) {
            std::string err;
            const std::vector<uint8_t> bytes = jpg->encode(src, &err);
            CHECK(!bytes.empty());
            Image out;
            CHECK(aether::decode_image(bytes.data(), bytes.size(), &out, &err));
            CHECK(out.w == src.w && out.h == src.h);
        }
    }

#ifdef AETHER_WEBP
    // WebP is encoded losslessly, so RGBA (including alpha) round-trips exactly.
    {
        const aether::Codec* webp = aether::codec_for_extension("webp");
        CHECK(webp && webp->encode && webp->decode);
        if (webp && webp->encode) {
            Image alpha = Image::create(2, 2);
            put(alpha, 0, 0, 10, 20, 30, 0);
            put(alpha, 1, 0, 200, 100, 50, 64);
            put(alpha, 0, 1, 1, 2, 3, 128);
            put(alpha, 1, 1, 9, 8, 7, 255);

            std::string err;
            for (const Image* in : {&src, &alpha}) {
                const std::vector<uint8_t> bytes = webp->encode(*in, &err);
                CHECK(!bytes.empty());
                Image out;
                CHECK(aether::decode_image(bytes.data(), bytes.size(), &out, &err));
                CHECK(pixels_equal(out, *in));
            }
        }
    }
#endif

    // Garbage input fails cleanly with a message.
    {
        const uint8_t junk[] = {0xde, 0xad, 0xbe, 0xef, 0x00, 0x11, 0x22};
        Image out;
        std::string err;
        CHECK(!aether::decode_image(junk, sizeof(junk), &out, &err));
        CHECK(!err.empty());
        CHECK(out.empty());
    }
}

void test_save_image() {
    Image src = Image::create(4, 4);
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            put(src, x, y, static_cast<uint8_t>(x * 60), static_cast<uint8_t>(y * 60), 7, 255);

    const char* path = "aether_test_roundtrip.png";
    std::string err;
    CHECK(aether::save_image(path, src, &err));

    std::vector<uint8_t> bytes;
    CHECK(aether::read_file(path, &bytes, &err));
    Image back;
    CHECK(aether::decode_image(bytes.data(), bytes.size(), &back, &err));
    CHECK(pixels_equal(back, src));
    std::remove(path);

    // Unknown extension fails with a message, not a crash.
    CHECK(!aether::save_image("nope.xyz", src, &err));
    CHECK(!err.empty());

    // Atomic replace preserves the existing file's mode and leaves no temp file.
    const char* mode_path = "aether_test_mode.png";
    {
        FILE* f = std::fopen(mode_path, "wb");
        CHECK(f != nullptr);
        if (f)
            std::fclose(f);
        ::chmod(mode_path, 0600);
    }
    Image other = Image::create(2, 2);
    for (int i = 0; i < 4; ++i)
        put(other, i % 2, i / 2, 1, 2, 3, 255);
    CHECK(aether::save_image(mode_path, src, &err));
    CHECK(aether::save_image(mode_path, other, &err));
    struct stat st {};
    CHECK(::stat(mode_path, &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);
    std::vector<uint8_t> raw;
    CHECK(aether::read_file(mode_path, &raw, &err));
    Image back2;
    CHECK(aether::decode_image(raw.data(), raw.size(), &back2, &err));
    CHECK(pixels_equal(back2, other));
    std::remove(mode_path);

    // A target filename close to NAME_MAX still gets a valid shorter sibling
    // temp name instead of failing with ENAMETOOLONG.
    const std::string long_name = std::string(250, 'a') + ".png";
    err.clear();
    CHECK(aether::save_image(long_name, src, &err));
    CHECK(std::filesystem::exists(long_name));
    std::remove(long_name.c_str());
}

void test_read_file() {
    std::vector<uint8_t> bytes;
    std::string err;
    CHECK(!aether::read_file("aether_definitely_missing_file.png", &bytes, &err));
    CHECK(!err.empty());

    // A size cap rejects before allocating the whole file.
    const char* path = "aether_test_limits.bin";
    {
        FILE* f = std::fopen(path, "wb");
        CHECK(f != nullptr);
        if (f) {
            const unsigned char data[32] = {};
            std::fwrite(data, 1, sizeof(data), f);
            std::fclose(f);
        }
    }
    err.clear();
    CHECK(!aether::read_file(path, &bytes, &err, 8));
    CHECK(!err.empty() && err.find("too large") != std::string::npos);
    err.clear();
    CHECK(aether::read_file(path, &bytes, &err));
    CHECK(bytes.size() == 32);
    std::remove(path);

    // Directories are rejected cleanly.
    err.clear();
    CHECK(!aether::read_file(".", &bytes, &err));
    CHECK(!err.empty());

    // A FIFO must be rejected without blocking.
    const char* fifo = "aether_test_fifo";
    std::remove(fifo);
    CHECK(::mkfifo(fifo, 0600) == 0);
    err.clear();
    CHECK(!aether::read_file(fifo, &bytes, &err));
    CHECK(!err.empty());
    std::remove(fifo);
}

uint32_t png_crc32(const uint8_t* data, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= data[i];
        for (int k = 0; k < 8; ++k)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

void put_be32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x >> 24));
    v.push_back(static_cast<uint8_t>(x >> 16));
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x));
}

// A PNG header that declares 18000x18000 (324 MP, above the 100 MP limit)
// but is only ~70 bytes on disk.
std::vector<uint8_t> huge_png_header() {
    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    std::vector<uint8_t> ihdr = {'I', 'H', 'D', 'R'};
    put_be32(ihdr, 18000);
    put_be32(ihdr, 18000);
    ihdr.push_back(8); // bit depth
    ihdr.push_back(2); // colour type: truecolour
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    put_be32(png, 13);
    png.insert(png.end(), ihdr.begin(), ihdr.end());
    put_be32(png, png_crc32(ihdr.data(), ihdr.size()));
    const std::vector<uint8_t> idat = {'I', 'D', 'A', 'T'};
    put_be32(png, 0);
    png.insert(png.end(), idat.begin(), idat.end());
    put_be32(png, png_crc32(idat.data(), idat.size()));
    const std::vector<uint8_t> iend = {'I', 'E', 'N', 'D'};
    put_be32(png, 0);
    png.insert(png.end(), iend.begin(), iend.end());
    put_be32(png, png_crc32(iend.data(), iend.size()));
    return png;
}

// Build a TIFF/Exif blob carrying just an Orientation tag (little endian).
std::vector<uint8_t> tiff_orientation(int orientation) {
    return {'I', 'I', 42, 0, 8, 0, 0, 0, 1, 0, 0x12, 0x01, 3, 0,
            1, 0, 0, 0, static_cast<uint8_t>(orientation), 0, 0, 0, 0, 0, 0, 0};
}

void test_exif_orientation() {
    using namespace aether;
    Image row = Image::create(2, 1);
    put(row, 0, 0, 200, 10, 10, 255);
    put(row, 1, 0, 10, 10, 200, 255);
    uint8_t p[4];

    // Direct transforms: 90 CW puts the left pixel on top.
    Image cw = orient_image(row, 6);
    CHECK(cw.w == 1 && cw.h == 2);
    get(cw, 0, 0, p);
    CHECK(p[0] > 150 && p[2] < 100);
    get(cw, 0, 1, p);
    CHECK(p[2] > 150 && p[0] < 100);

    // JPEG with APP1 Exif orientation=6 is decoded upright.
    const Codec* jpg = codec_for_extension("jpg");
    CHECK(jpg && jpg->encode);
    if (jpg && jpg->encode) {
        std::string err;
        const std::vector<uint8_t> raw = jpg->encode(row, &err);
        CHECK(!raw.empty());
        const std::vector<uint8_t> tiff = tiff_orientation(6);
        std::vector<uint8_t> seg = {0xFF, 0xE1, 0, 0};
        const size_t len = 2 + 6 + tiff.size();
        seg[2] = static_cast<uint8_t>(len >> 8);
        seg[3] = static_cast<uint8_t>(len & 0xFF);
        seg.push_back('E'); seg.push_back('x'); seg.push_back('i'); seg.push_back('f');
        seg.push_back(0); seg.push_back(0);
        seg.insert(seg.end(), tiff.begin(), tiff.end());
        std::vector<uint8_t> with_exif;
        with_exif.push_back(raw[0]);
        with_exif.push_back(raw[1]);
        with_exif.insert(with_exif.end(), seg.begin(), seg.end());
        with_exif.insert(with_exif.end(), raw.begin() + 2, raw.end());

        CHECK(exif_orientation(with_exif.data(), with_exif.size()) == 6);
        CHECK(exif_orientation(raw.data(), raw.size()) == 1);
        Image out;
        err.clear();
        CHECK(decode_image(with_exif.data(), with_exif.size(), &out, &err));
        CHECK(out.w == 1 && out.h == 2);
        if (out.w == 1 && out.h == 2) {
            get(out, 0, 0, p);
            CHECK(p[0] > p[2]);
            get(out, 0, 1, p);
            CHECK(p[2] > p[0]);
        }
    }

    // PNG eXIf chunk after IHDR is honoured too.
    const Codec* png = codec_for_extension("png");
    CHECK(png && png->encode);
    if (png && png->encode) {
        std::string err;
        const std::vector<uint8_t> raw = png->encode(row, &err);
        CHECK(raw.size() > 33);
        const std::vector<uint8_t> tiff = tiff_orientation(6);
        std::vector<uint8_t> chunk;
        put_be32(chunk, static_cast<uint32_t>(tiff.size()));
        const char type[4] = {'e', 'X', 'I', 'f'};
        chunk.insert(chunk.end(), type, type + 4);
        chunk.insert(chunk.end(), tiff.begin(), tiff.end());
        put_be32(chunk, png_crc32(chunk.data() + 4, 4 + tiff.size()));
        std::vector<uint8_t> with_exif;
        with_exif.insert(with_exif.end(), raw.begin(), raw.begin() + 33); // sig + IHDR
        with_exif.insert(with_exif.end(), chunk.begin(), chunk.end());
        with_exif.insert(with_exif.end(), raw.begin() + 33, raw.end());
        CHECK(exif_orientation(with_exif.data(), with_exif.size()) == 6);
        Image out;
        err.clear();
        CHECK(decode_image(with_exif.data(), with_exif.size(), &out, &err));
        CHECK(out.w == 1 && out.h == 2);
        if (out.w == 1 && out.h == 2) {
            get(out, 0, 0, p);
            CHECK(p[0] > 150 && p[2] < 100);
            get(out, 0, 1, p);
            CHECK(p[2] > 150 && p[0] < 100);
        }
    }

#ifdef AETHER_WEBP
    // WebP EXIF chunk (wrapped in a VP8X container) is parsed and applied.
    {
        const Codec* webp = codec_for_extension("webp");
        CHECK(webp && webp->encode);
        if (webp && webp->encode) {
            std::string err;
            const std::vector<uint8_t> raw = webp->encode(row, &err);
            CHECK(raw.size() > 12 && std::memcmp(raw.data(), "RIFF", 4) == 0 &&
                  std::memcmp(raw.data() + 8, "WEBP", 4) == 0);
            if (raw.size() > 12) {
                // Wrap the existing image chunks in VP8X with the EXIF flag.
                std::vector<uint8_t> wp = {'R', 'I', 'F', 'F', 0, 0, 0, 0,
                                           'W', 'E', 'B', 'P'};
                std::vector<uint8_t> vp8x;
                vp8x.insert(vp8x.end(), {'V', 'P', '8', 'X'});
                vp8x.insert(vp8x.end(), {10, 0, 0, 0}); // RIFF sizes are little-endian
                vp8x.push_back(0x08); // EXIF present
                vp8x.push_back(0); vp8x.push_back(0); vp8x.push_back(0);
                const uint32_t wm1 = static_cast<uint32_t>(row.w - 1);
                const uint32_t hm1 = static_cast<uint32_t>(row.h - 1);
                vp8x.insert(vp8x.end(), {static_cast<uint8_t>(wm1),
                                         static_cast<uint8_t>(wm1 >> 8),
                                         static_cast<uint8_t>(wm1 >> 16),
                                         static_cast<uint8_t>(hm1),
                                         static_cast<uint8_t>(hm1 >> 8),
                                         static_cast<uint8_t>(hm1 >> 16)});
                wp.insert(wp.end(), vp8x.begin(), vp8x.end());
                wp.insert(wp.end(), raw.begin() + 12, raw.end());
                const std::vector<uint8_t> tiff = tiff_orientation(6);
                const std::vector<uint8_t> exif = {'E', 'X', 'I', 'F'};
                wp.insert(wp.end(), exif.begin(), exif.end());
                const uint32_t tlen = static_cast<uint32_t>(tiff.size());
                wp.insert(wp.end(), {static_cast<uint8_t>(tlen),
                                     static_cast<uint8_t>(tlen >> 8),
                                     static_cast<uint8_t>(tlen >> 16),
                                     static_cast<uint8_t>(tlen >> 24)});
                wp.insert(wp.end(), tiff.begin(), tiff.end());
                if ((tiff.size() & 1u) != 0)
                    wp.push_back(0);
                const uint32_t riff_size = static_cast<uint32_t>(wp.size() - 8);
                wp[4] = static_cast<uint8_t>(riff_size);
                wp[5] = static_cast<uint8_t>(riff_size >> 8);
                wp[6] = static_cast<uint8_t>(riff_size >> 16);
                wp[7] = static_cast<uint8_t>(riff_size >> 24);

                CHECK(exif_orientation(wp.data(), wp.size()) == 6);
                Image out;
                err.clear();
                CHECK(decode_image(wp.data(), wp.size(), &out, &err));
                CHECK(out.w == 1 && out.h == 2);
                if (out.w == 1 && out.h == 2) {
                    get(out, 0, 0, p);
                    CHECK(p[0] > 150 && p[2] < 100);
                    get(out, 0, 1, p);
                    CHECK(p[2] > 150 && p[0] < 100);
                }
            }
        }
    }
#endif
}

void test_trash() {
    namespace fs = std::filesystem;
    const fs::path data_home = fs::absolute("aether_test_trash_data");
    fs::remove_all(data_home);
    std::string old_env;
    const char* prev = std::getenv("XDG_DATA_HOME");
    const bool had_env = prev != nullptr;
    if (had_env)
        old_env = prev;
    ::setenv("XDG_DATA_HOME", data_home.c_str(), 1);

    const char* src_path = "aether_test_trash_src.png";
    {
        FILE* f = std::fopen(src_path, "wb");
        CHECK(f != nullptr);
        if (f) {
            std::fwrite("trash-me", 1, 8, f);
            std::fclose(f);
        }
    }
    std::string err;
    CHECK(aether::move_to_trash(src_path, &err));
    CHECK(!fs::exists(src_path));
    const fs::path trashed = data_home / "Trash" / "files" / "aether_test_trash_src.png";
    CHECK(fs::exists(trashed));
    const fs::path info = data_home / "Trash" / "info" / "aether_test_trash_src.png.trashinfo";
    CHECK(fs::exists(info));
    std::vector<uint8_t> info_bytes;
    CHECK(aether::read_file(info.string(), &info_bytes, &err));
    const std::string info_text(info_bytes.begin(), info_bytes.end());
    CHECK(info_text.find("[Trash Info]") == 0);
    CHECK(info_text.find("Path=") != std::string::npos);
    CHECK(info_text.find("DeletionDate=") != std::string::npos);
    std::vector<uint8_t> trashed_bytes;
    CHECK(aether::read_file(trashed.string(), &trashed_bytes, &err));
    CHECK(std::string(trashed_bytes.begin(), trashed_bytes.end()) == "trash-me");

    // Missing source fails without creating anything and reports an error.
    err.clear();
    CHECK(!aether::move_to_trash("aether_definitely_missing_src.png", &err));
    CHECK(!err.empty());

    // A same-named file gets a suffixed trash entry without overwriting the
    // existing payload.
    {
        FILE* f = std::fopen(src_path, "wb");
        CHECK(f != nullptr);
        if (f) {
            std::fwrite("second", 1, 6, f);
            std::fclose(f);
        }
    }
    err.clear();
    CHECK(aether::move_to_trash(src_path, &err));
    const fs::path trashed2 = data_home / "Trash" / "files" / "aether_test_trash_src.png.1";
    CHECK(fs::exists(trashed2));
    CHECK(fs::exists(trashed));
    std::vector<uint8_t> second_bytes;
    CHECK(aether::read_file(trashed2.string(), &second_bytes, &err));
    CHECK(std::string(second_bytes.begin(), second_bytes.end()) == "second");
    std::vector<uint8_t> first_bytes;
    CHECK(aether::read_file(trashed.string(), &first_bytes, &err));
    CHECK(std::string(first_bytes.begin(), first_bytes.end()) == "trash-me");

    // Existing directory modes are tightened to private permissions.
    fs::remove_all(data_home);
    fs::create_directories(data_home / "Trash" / "files");
    fs::create_directories(data_home / "Trash" / "info");
    ::chmod((data_home / "Trash").c_str(), 0755);
    ::chmod((data_home / "Trash" / "files").c_str(), 0755);
    ::chmod((data_home / "Trash" / "info").c_str(), 0755);
    {
        FILE* f = std::fopen(src_path, "wb");
        CHECK(f != nullptr);
        if (f) {
            std::fwrite("mode", 1, 4, f);
            std::fclose(f);
        }
    }
    err.clear();
    CHECK(aether::move_to_trash(src_path, &err));
    struct stat st {};
    CHECK(::stat((data_home / "Trash").c_str(), &st) == 0 &&
          (st.st_mode & 07777) == 0700);
    CHECK(::stat((data_home / "Trash" / "files").c_str(), &st) == 0 &&
          (st.st_mode & 07777) == 0700);
    CHECK(::stat((data_home / "Trash" / "info").c_str(), &st) == 0 &&
          (st.st_mode & 07777) == 0700);

    // A symlinked trash directory is refused and the source stays put.
    fs::remove_all(data_home);
    fs::create_directories(data_home);
    const fs::path elsewhere = fs::absolute("aether_test_trash_elsewhere");
    fs::remove_all(elsewhere);
    fs::create_directories(elsewhere);
    fs::create_directory_symlink(elsewhere, data_home / "Trash");
    {
        FILE* f = std::fopen(src_path, "wb");
        CHECK(f != nullptr);
        if (f) {
            std::fwrite("keep", 1, 4, f);
            std::fclose(f);
        }
    }
    err.clear();
    CHECK(!aether::move_to_trash(src_path, &err));
    CHECK(!err.empty());
    CHECK(fs::exists(src_path));
    std::remove(src_path);
    fs::remove_all(elsewhere);

    fs::remove_all(data_home);
    if (had_env)
        ::setenv("XDG_DATA_HOME", old_env.c_str(), 1);
    else
        ::unsetenv("XDG_DATA_HOME");
}

void test_decode_limits() {
    using namespace aether;
    std::string err;
    CHECK(aether::check_dimensions(100, 100, 10000, &err));
    CHECK(!aether::check_dimensions(0, 100, 10000, &err));
    CHECK(!aether::check_dimensions(-1, 100, 10000, &err));
    CHECK(!aether::check_dimensions(100, 100, 9999, &err));
    CHECK(!aether::check_dimensions(40000, 1, 1000000000ull, &err));
    err.clear();
    CHECK(err.empty());

    // PNG header declaring an absurd size is rejected before allocation.
    const std::vector<uint8_t> png = huge_png_header();
    Image img;
    err.clear();
    CHECK(!aether::decode_image(png.data(), png.size(), &img, &err));
    if (err.find("too large") == std::string::npos)
        std::fprintf(stderr, "unexpected png error: %s\n", err.c_str());
    CHECK(err.find("too large") != std::string::npos);
    CHECK(img.empty());

    // GIF with absurd logical screen dimensions is rejected.
    std::vector<uint8_t> gif = {'G', 'I', 'F', '8', '9', 'a'};
    gif.push_back(0x60); // 60000 low
    gif.push_back(0xEA); // 60000 high
    gif.push_back(0x60);
    gif.push_back(0xEA);
    gif.push_back(0x00); // packed flags: no global table
    gif.push_back(0x00);
    gif.push_back(0x00);
    gif.push_back(0x3B);
    std::vector<AnimationFrame> frames;
    err.clear();
    CHECK(!aether::decode_gif_frames(gif.data(), gif.size(), &frames, &err));
    CHECK(err.find("too large") != std::string::npos);

    // More frames than the animation budget allows.
    std::vector<uint8_t> many = {'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0, 0, 0};
    for (size_t i = 0; i <= limits::kMaxAnimFrames; ++i) {
        many.push_back(0x2C); // image descriptor
        for (int k = 0; k < 9; ++k)
            many.push_back(0);
        many.push_back(2); // LZW min code size
        many.push_back(0); // empty sub-block terminator
    }
    many.push_back(0x3B);
    err.clear();
    CHECK(!aether::decode_gif_frames(many.data(), many.size(), &frames, &err));
    CHECK(err.find("too many frames") != std::string::npos);
}

void test_svg_decode() {
    const aether::Codec* codec = aether::codec_for_extension("svg");
    CHECK(codec != nullptr);
    CHECK(codec && codec->decode != nullptr);
    CHECK(codec && codec->encode == nullptr); // vector source, no writer

    const std::string svg =
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"8\" height=\"4\">"
        "<rect width=\"8\" height=\"4\" fill=\"#ff0000\"/></svg>";
    Image img;
    std::string err;
    CHECK(aether::decode_image(reinterpret_cast<const uint8_t*>(svg.data()), svg.size(),
                               &img, &err));
    CHECK(img.w == 8 && img.h == 4);
    if (img.w == 8 && img.h == 4) {
        uint8_t p[4];
        get(img, 4, 2, p);
        CHECK(p[0] == 255 && p[1] == 0 && p[2] == 0 && p[3] == 255);
    }

    // A hostile declared size is clamped instead of allocated at face value.
    const std::string huge =
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100000\" height=\"2\">"
        "<rect width=\"100000\" height=\"2\" fill=\"#00ff00\"/></svg>";
    Image big;
    err.clear();
    CHECK(aether::decode_image(reinterpret_cast<const uint8_t*>(huge.data()), huge.size(),
                               &big, &err));
    CHECK(big.w == 4096 && big.h == 1);
    Image capped;
    err.clear();
    CHECK(aether::rasterize_svg(reinterpret_cast<const uint8_t*>(huge.data()), huge.size(),
                                8.0, &capped, &err));
    CHECK(capped.w == 4096 && capped.h == 1);

    // Explicit re-rasterization scales the vector beyond its natural size
    // (and is still bounded by the 4096 px raster cap).
    CHECK(aether::is_svg_data(reinterpret_cast<const uint8_t*>(svg.data()), svg.size()));
    Image sharp;
    err.clear();
    CHECK(aether::rasterize_svg(reinterpret_cast<const uint8_t*>(svg.data()), svg.size(), 4.0,
                                &sharp, &err));
    CHECK(sharp.w == 32 && sharp.h == 16);
    // Non-SVG text is rejected by the sniff, not misparsed into a blank image.
    const std::string html = "<html><body>hello</body></html>";
    Image out;
    err.clear();
    CHECK(!aether::decode_image(reinterpret_cast<const uint8_t*>(html.data()), html.size(),
                                &out, &err));
    CHECK(!err.empty());

    // The loader retains the vector source for later re-rasterization.
    const char* path = "aether_test_vector.svg";
    {
        FILE* f = std::fopen(path, "wb");
        CHECK(f != nullptr);
        if (f) {
            std::fwrite(svg.data(), 1, svg.size(), f);
            std::fclose(f);
        }
    }
    aether::LoadedImage loaded;
    err.clear();
    CHECK(aether::load_image_file(path, &loaded, &err));
    CHECK(loaded.svg.size() == svg.size());
    CHECK(loaded.still.w == 8 && loaded.still.h == 4);
    std::remove(path);
}

void test_decode_gif_frames() {
    // Minimal 1x1 two-frame GIF89a (red, then blue).
    static const unsigned char kAnimGif[] = {
        0x47,0x49,0x46,0x38,0x39,0x61,0x01,0x00,0x01,0x00,0xf0,0x00,0x00,0xff,0x00,0x00,
        0x00,0x00,0x00,0x21,0xff,0x0b,0x4e,0x45,0x54,0x53,0x43,0x41,0x50,0x45,0x32,0x2e,
        0x30,0x03,0x01,0x00,0x00,0x00,0x21,0xf9,0x04,0x00,0x00,0x00,0x00,0x00,0x2c,0x00,
        0x00,0x00,0x00,0x01,0x00,0x01,0x00,0x00,0x02,0x02,0x44,0x01,0x00,0x21,0xf9,0x04,
        0x00,0x00,0x00,0x00,0x00,0x2c,0x00,0x00,0x00,0x00,0x01,0x00,0x01,0x00,0x80,0x00,
        0x00,0xff,0x00,0x00,0x00,0x02,0x02,0x44,0x01,0x00,0x3b
    };

    std::vector<aether::AnimationFrame> frames;
    std::string err;
    CHECK(aether::decode_gif_frames(kAnimGif, sizeof(kAnimGif), &frames, &err));
    CHECK(frames.size() == 2);
    if (frames.size() == 2) {
        CHECK(frames[0].img.w == 1 && frames[0].img.h == 1);
        CHECK(frames[1].img.w == 1 && frames[1].img.h == 1);
        CHECK(frames[0].delay_ms >= 10);
        CHECK(frames[1].delay_ms >= 10);
        CHECK(frames[0].img.px.size() == 4);
        // first frame is red
        CHECK(frames[0].img.px[0] == 255 && frames[0].img.px[1] == 0 &&
              frames[0].img.px[2] == 0 && frames[0].img.px[3] == 255);
    }

    // Non-GIF data fails cleanly.
    const uint8_t not_gif[] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a};
    CHECK(!aether::decode_gif_frames(not_gif, sizeof(not_gif), &frames, &err));
    CHECK(!err.empty());
}

void test_streaming_gif_source() {
    // Same two-frame 1x1 GIF as test_decode_gif_frames.
    static const unsigned char kAnimGif[] = {
        0x47,0x49,0x46,0x38,0x39,0x61,0x01,0x00,0x01,0x00,0xf0,0x00,0x00,0xff,0x00,0x00,
        0x00,0x00,0x00,0x21,0xff,0x0b,0x4e,0x45,0x54,0x53,0x43,0x41,0x50,0x45,0x32,0x2e,
        0x30,0x03,0x01,0x00,0x00,0x00,0x21,0xf9,0x04,0x00,0x00,0x00,0x00,0x00,0x2c,0x00,
        0x00,0x00,0x00,0x01,0x00,0x01,0x00,0x00,0x02,0x02,0x44,0x01,0x00,0x21,0xf9,0x04,
        0x00,0x00,0x00,0x00,0x00,0x2c,0x00,0x00,0x00,0x00,0x01,0x00,0x01,0x00,0x80,0x00,
        0x00,0xff,0x00,0x00,0x00,0x02,0x02,0x44,0x01,0x00,0x3b
    };
    std::unique_ptr<aether::AnimationSource> source;
    std::string err;
    CHECK(aether::open_animation_source(kAnimGif, sizeof(kAnimGif), &source, &err));
    CHECK(source && source->frame_count() == 2);
    if (source) {
        aether::AnimationFrame f;
        CHECK(source->next(&f, &err));
        CHECK(f.img.w == 1 && f.img.h == 1 && f.img.px[0] == 255);
        CHECK(source->next(&f, &err));
        CHECK(f.img.px[0] == 0 && f.img.px[1] == 0 && f.img.px[2] == 255);
        err.clear();
        CHECK(!source->next(&f, &err));
        CHECK(err.empty());
        CHECK(source->restart());
        CHECK(source->next(&f, &err));
        CHECK(f.img.px[0] == 255 && f.img.px[1] == 0);
    }

    // A still PNG has no animation source.
    Image img = Image::create(1, 1);
    put(img, 0, 0, 1, 2, 3, 255);
    const aether::Codec* png = aether::codec_for_extension("png");
    CHECK(png && png->encode);
    if (png && png->encode) {
        const std::vector<uint8_t> bytes = png->encode(img, &err);
        std::unique_ptr<aether::AnimationSource> still;
        err.clear();
        CHECK(!aether::open_animation_source(bytes.data(), bytes.size(), &still, &err));
        CHECK(still == nullptr);
        CHECK(err.empty());
    }
}

void append_png_chunk(std::vector<uint8_t>& out, const char* type,
                      const std::vector<uint8_t>& data) {
    put_be32(out, static_cast<uint32_t>(data.size()));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    put_be32(out, png_crc32(out.data() + start, 4 + data.size()));
}

std::vector<uint8_t> png_chunk_data(const std::vector<uint8_t>& png, const char* type) {
    std::vector<uint8_t> out;
    size_t p = 8;
    while (p + 12 <= png.size()) {
        const uint8_t* h = png.data() + p;
        const size_t len = (static_cast<size_t>(h[0]) << 24) |
                           (static_cast<size_t>(h[1]) << 16) |
                           (static_cast<size_t>(h[2]) << 8) | h[3];
        if (len > png.size() - p - 12)
            break;
        if (std::memcmp(h + 4, type, 4) == 0)
            out.insert(out.end(), h + 8, h + 8 + len);
        p += 12 + len;
    }
    return out;
}

void test_apng_and_animation_loader() {
    using namespace aether;
    const Codec* png = codec_for_extension("png");
    CHECK(png && png->encode);
    if (!png || !png->encode)
        return;
    std::string err;
    Image f0 = Image::create(2, 1);
    put(f0, 0, 0, 255, 0, 0, 255);
    put(f0, 1, 0, 255, 0, 0, 255);
    Image f1 = Image::create(1, 1);
    put(f1, 0, 0, 0, 255, 0, 255);
    const std::vector<uint8_t> p0 = png->encode(f0, &err);
    const std::vector<uint8_t> p1 = png->encode(f1, &err);
    CHECK(!p0.empty() && !p1.empty());
    if (p0.empty() || p1.empty())
        return;
    const std::vector<uint8_t> ihdr = png_chunk_data(p0, "IHDR");
    const std::vector<uint8_t> idat0 = png_chunk_data(p0, "IDAT");
    const std::vector<uint8_t> idat1 = png_chunk_data(p1, "IDAT");
    CHECK(ihdr.size() == 13 && !idat0.empty() && !idat1.empty());

    std::vector<uint8_t> apng = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    append_png_chunk(apng, "IHDR", ihdr);
    std::vector<uint8_t> actl;
    put_be32(actl, 2); // frames
    put_be32(actl, 0); // plays
    append_png_chunk(apng, "acTL", actl);
    auto append_fctl = [&](uint32_t seq, uint32_t w, uint32_t h, uint32_t x, uint32_t y,
                           uint16_t dn, uint16_t dd, uint8_t dispose, uint8_t blend) {
        std::vector<uint8_t> c;
        put_be32(c, seq);
        put_be32(c, w);
        put_be32(c, h);
        put_be32(c, x);
        put_be32(c, y);
        c.push_back(static_cast<uint8_t>(dn >> 8));
        c.push_back(static_cast<uint8_t>(dn));
        c.push_back(static_cast<uint8_t>(dd >> 8));
        c.push_back(static_cast<uint8_t>(dd));
        c.push_back(dispose);
        c.push_back(blend);
        append_png_chunk(apng, "fcTL", c);
    };
    append_fctl(0, 2, 1, 0, 0, 1, 10, 0, 0); // 100 ms
    append_png_chunk(apng, "IDAT", idat0);
    append_fctl(1, 1, 1, 1, 0, 1, 2, 0, 0); // 500 ms, right pixel
    std::vector<uint8_t> fdat;
    put_be32(fdat, 2); // sequence number
    fdat.insert(fdat.end(), idat1.begin(), idat1.end());
    append_png_chunk(apng, "fdAT", fdat);
    append_png_chunk(apng, "IEND", {});

    std::vector<AnimationFrame> frames;
    err.clear();
    CHECK(decode_anim_frames(apng.data(), apng.size(), &frames, &err));
    CHECK(frames.size() == 2);
    if (frames.size() == 2) {
        CHECK(frames[0].delay_ms == 100);
        CHECK(frames[1].delay_ms == 500);
        CHECK(frames[0].img.w == 2 && frames[0].img.h == 1);
        uint8_t px[4];
        get(frames[0].img, 1, 0, px);
        CHECK(px[0] == 255 && px[1] == 0 && px[3] == 255);
        // Second frame replaces the right pixel, leaving the left red.
        get(frames[1].img, 0, 0, px);
        CHECK(px[0] == 255 && px[1] == 0 && px[3] == 255);
        get(frames[1].img, 1, 0, px);
        CHECK(px[0] == 0 && px[1] == 255 && px[3] == 255);
    }

    // The shared loader routes APNGs through the animation decoder.
    const char* path = "aether_test_anim.png";
    {
        FILE* f = std::fopen(path, "wb");
        CHECK(f != nullptr);
        if (f) {
            std::fwrite(apng.data(), 1, apng.size(), f);
            std::fclose(f);
        }
    }
    LoadedImage loaded;
    err.clear();
    CHECK(load_image_file(path, &loaded, &err));
    CHECK(loaded.animated());
    CHECK(loaded.anim != nullptr);
    CHECK(loaded.still.w == 2 && loaded.still.h == 1);
    CHECK(loaded.anim && loaded.anim->frame_count() == 2);
    if (loaded.anim) {
        // The loader consumed frame 0; the source continues with frame 1.
        AnimationFrame second;
        err.clear();
        CHECK(loaded.anim->next(&second, &err));
        CHECK(err.empty());
        CHECK(second.delay_ms == 500);
        uint8_t px[4];
        get(second.img, 0, 0, px);
        CHECK(px[0] == 255 && px[1] == 0 && px[3] == 255);
        get(second.img, 1, 0, px);
        CHECK(px[0] == 0 && px[1] == 255 && px[3] == 255);
        AnimationFrame end;
        err.clear();
        CHECK(!loaded.anim->next(&end, &err));
        CHECK(err.empty());
    }
    std::remove(path);

    // An animated PNG carrying EXIF orientation has both its first frame and
    // later streamed frames oriented consistently.
    {
        std::vector<uint8_t> oriented = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
        append_png_chunk(oriented, "IHDR", ihdr);
        const std::vector<uint8_t> tiff = tiff_orientation(6);
        append_png_chunk(oriented, "eXIf", tiff);
        const size_t after_ihdr = 8 + 12 + ihdr.size();
        oriented.insert(oriented.end(), apng.begin() + after_ihdr, apng.end());
        const char* opath = "aether_test_anim_oriented.png";
        {
            FILE* f = std::fopen(opath, "wb");
            CHECK(f != nullptr);
            if (f) {
                std::fwrite(oriented.data(), 1, oriented.size(), f);
                std::fclose(f);
            }
        }
        LoadedImage oloaded;
        err.clear();
        CHECK(load_image_file(opath, &oloaded, &err));
        CHECK(oloaded.still.w == 1 && oloaded.still.h == 2);
        if (oloaded.still.w == 1 && oloaded.still.h == 2) {
            uint8_t px[4];
            get(oloaded.still, 0, 0, px);
            CHECK(px[0] == 255 && px[1] == 0);
            get(oloaded.still, 0, 1, px);
            CHECK(px[0] == 255 && px[1] == 0);
        }
        CHECK(oloaded.anim != nullptr);
        if (oloaded.anim) {
            AnimationFrame second;
            err.clear();
            CHECK(oloaded.anim->next(&second, &err));
            CHECK(second.img.w == 1 && second.img.h == 2);
            if (second.img.w == 1 && second.img.h == 2) {
                uint8_t px[4];
                get(second.img, 0, 0, px);
                CHECK(px[0] == 255 && px[1] == 0);
                get(second.img, 0, 1, px);
                CHECK(px[0] == 0 && px[1] == 255);
            }
        }
        std::remove(opath);
    }

    // A late second IHDR must not shrink the canvas under validated frames.
    std::vector<uint8_t> late_ihdr(apng.begin(), apng.end() - 12); // drop IEND
    std::vector<uint8_t> small_ihdr = ihdr;
    small_ihdr[3] = 1; // width
    small_ihdr[7] = 1; // height
    append_png_chunk(late_ihdr, "IHDR", small_ihdr);
    append_png_chunk(late_ihdr, "IEND", {});
    std::vector<AnimationFrame> bad_frames;
    err.clear();
    CHECK(!decode_anim_frames(late_ihdr.data(), late_ihdr.size(), &bad_frames, &err));
    CHECK(!err.empty());

    // x + w must not overflow the frame-rectangle validation.
    std::vector<uint8_t> overflow_apng = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    append_png_chunk(overflow_apng, "IHDR", ihdr);
    append_png_chunk(overflow_apng, "acTL", actl);
    auto fctl_data = [](uint32_t seq, uint32_t w, uint32_t h, uint32_t x, uint32_t y) {
        std::vector<uint8_t> c;
        put_be32(c, seq);
        put_be32(c, w);
        put_be32(c, h);
        put_be32(c, x);
        put_be32(c, y);
        c.push_back(0);
        c.push_back(1); // delay numerator
        c.push_back(0);
        c.push_back(10); // delay denominator
        c.push_back(0);  // dispose
        c.push_back(0);  // blend
        return c;
    };
    append_png_chunk(overflow_apng, "fcTL", fctl_data(0, 1, 1, 0x7FFFFFFFu, 0));
    append_png_chunk(overflow_apng, "IDAT", idat1);
    append_png_chunk(overflow_apng, "fcTL", fctl_data(1, 1, 1, 0, 0));
    fdat.clear();
    put_be32(fdat, 2);
    fdat.insert(fdat.end(), idat1.begin(), idat1.end());
    append_png_chunk(overflow_apng, "fdAT", fdat);
    append_png_chunk(overflow_apng, "IEND", {});
    err.clear();
    CHECK(!decode_anim_frames(overflow_apng.data(), overflow_apng.size(), &bad_frames, &err));
    CHECK(!err.empty());

    // Still PNGs are not misclassified as animations.
    std::vector<AnimationFrame> still;
    CHECK(!decode_anim_frames(p0.data(), p0.size(), &still, &err));
}

#ifdef AETHER_TIFF
void test_tiff_orientation() {
    using namespace aether;
    const char* path = "aether_test_oriented.tiff";
    TIFF* tif = TIFFOpen(path, "w");
    CHECK(tif != nullptr);
    if (!tif)
        return;
    TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 2);
    TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1);
    TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 4);
    TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
    TIFFSetField(tif, TIFFTAG_ORIENTATION, ORIENTATION_RIGHTTOP); // EXIF 6
    TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    uint16_t extra = EXTRASAMPLE_UNASSALPHA;
    TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 1, &extra);
    TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1);
    uint8_t row[8] = {200, 10, 10, 255, 10, 10, 200, 255};
    CHECK(TIFFWriteScanline(tif, row, 0, 0) >= 0);
    TIFFClose(tif);

    std::vector<uint8_t> bytes;
    std::string err;
    CHECK(read_file(path, &bytes, &err));
    Image out;
    CHECK(decode_image(bytes.data(), bytes.size(), &out, &err));
    CHECK(out.w == 1 && out.h == 2);
    if (out.w == 1 && out.h == 2) {
        uint8_t p[4];
        get(out, 0, 0, p);
        CHECK(p[0] > 150 && p[2] < 100);
        get(out, 0, 1, p);
        CHECK(p[2] > 150 && p[0] < 100);
    }
    std::remove(path);
}

void test_tiff_page_count() {
    using namespace aether;
    const char* path = "aether_test_multipage.tiff";
    TIFF* tif = TIFFOpen(path, "w");
    CHECK(tif != nullptr);
    if (tif) {
        for (int page = 0; page < 2; ++page) {
            TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 2);
            TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1);
            TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 4);
            TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8);
            TIFFSetField(tif, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
            TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
            TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
            uint16_t extra = EXTRASAMPLE_UNASSALPHA;
            TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 1, &extra);
            TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1);
            uint8_t row[8] = {255, 0, 0, 255, 0, 255, 0, 255};
            CHECK(TIFFWriteScanline(tif, row, 0, 0) >= 0);
            CHECK(TIFFWriteDirectory(tif) == 1);
        }
        TIFFClose(tif);
    }
    std::vector<uint8_t> bytes;
    std::string err;
    CHECK(read_file(path, &bytes, &err));
    CHECK(tiff_page_count(bytes.data(), bytes.size()) == 2);

    // A single-page encode still reports one page.
    Image img = Image::create(1, 1);
    put(img, 0, 0, 1, 2, 3, 255);
    CHECK(save_image(path, img, &err));
    CHECK(read_file(path, &bytes, &err));
    CHECK(tiff_page_count(bytes.data(), bytes.size()) == 1);
    std::remove(path);
}
#endif

void test_optional_animations() {
    using namespace aether;
    const std::string dir = AETHER_FIXTURE_DIR;
    std::string err;
    (void)dir;
    (void)err;

#ifdef AETHER_HEIF
    {
        std::vector<uint8_t> bytes;
        CHECK(read_file(dir + "/anim.heic", &bytes, &err));
        std::unique_ptr<AnimationSource> source;
        err.clear();
        CHECK(open_animation_source(bytes.data(), bytes.size(), &source, &err));
        CHECK(source != nullptr);
        if (source) {
            // libheif does not expose the sequence frame count up front.
            CHECK(source->frame_count() == 0);
            AnimationFrame f;
            CHECK(source->next(&f, &err) && !f.img.empty());
            CHECK(f.img.w == 64 && f.img.h == 64);
            CHECK(f.delay_ms == 100);
            CHECK(source->next(&f, &err) && !f.img.empty());
            CHECK(source->restart());
            CHECK(source->next(&f, &err) && !f.img.empty());
        }
    }
#endif

#ifdef AETHER_JXL
    {
        std::vector<uint8_t> bytes;
        CHECK(read_file(dir + "/anim.jxl", &bytes, &err));
        std::unique_ptr<AnimationSource> source;
        err.clear();
        CHECK(open_animation_source(bytes.data(), bytes.size(), &source, &err));
        CHECK(source != nullptr);
        if (source) {
            CHECK(source->frame_count() == 0); // not exposed in the JXL header
            AnimationFrame f;
            CHECK(source->next(&f, &err) && f.img.w == 8 && f.img.h == 8);
            CHECK(f.delay_ms == 100);
            CHECK(f.img.px[0] > 200 && f.img.px[1] < 60 && f.img.px[3] == 255);
            CHECK(source->next(&f, &err) && f.img.w == 8 && f.img.h == 8);
            CHECK(f.img.px[2] > 200 && f.img.px[0] < 60 && f.img.px[3] == 255);
            CHECK(source->next(&f, &err) == false && err.empty());
            CHECK(source->restart());
            CHECK(source->next(&f, &err) && f.img.px[0] > 200);
        }
        // Through the loader the source becomes the active animation.
        LoadedImage loaded;
        err.clear();
        CHECK(load_image_file(dir + "/anim.jxl", &loaded, &err));
        CHECK(loaded.animated());
        CHECK(loaded.anim_data.empty() == false);
    }
#endif
}

#ifdef AETHER_WEBP
void test_animated_webp() {
    using namespace aether;
    // 2x2 lossless animated WebP: red frame for 100 ms, then green for 200 ms.
    static const unsigned char kAnimWebp[] = {
        0x52, 0x49, 0x46, 0x46, 0x84, 0x00, 0x00, 0x00, 0x57, 0x45, 0x42, 0x50, 0x56, 0x50, 0x38, 0x58,
        0x0a, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x41, 0x4e,
        0x49, 0x4d, 0x06, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x41, 0x4e, 0x4d, 0x46,
        0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00,
        0x64, 0x00, 0x00, 0x02, 0x56, 0x50, 0x38, 0x4c, 0x0f, 0x00, 0x00, 0x00, 0x2f, 0x01, 0x40, 0x00,
        0x00, 0x07, 0x10, 0xfd, 0x8f, 0xfe, 0x07, 0x22, 0xa2, 0xff, 0x01, 0x00, 0x41, 0x4e, 0x4d, 0x46,
        0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00,
        0xc8, 0x00, 0x00, 0x00, 0x56, 0x50, 0x38, 0x4c, 0x0f, 0x00, 0x00, 0x00, 0x2f, 0x01, 0x40, 0x00,
        0x00, 0x07, 0xd0, 0xff, 0x88, 0xfe, 0x07, 0x22, 0xa2, 0xff, 0x01, 0x00,
    };
    std::vector<AnimationFrame> frames;
    std::string err;
    CHECK(decode_anim_frames(kAnimWebp, sizeof(kAnimWebp), &frames, &err));
    CHECK(frames.size() == 2);
    if (frames.size() == 2) {
        CHECK(frames[0].img.w == 2 && frames[0].img.h == 2);
        CHECK(frames[0].delay_ms == 100);
        CHECK(frames[1].delay_ms == 200);
        uint8_t px[4];
        get(frames[0].img, 1, 1, px);
        CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0 && px[3] == 255);
        get(frames[1].img, 1, 1, px);
        CHECK(px[0] == 0 && px[1] == 255 && px[2] == 0 && px[3] == 255);
    }
}
#endif


void test_optional_codecs() {
    using namespace aether;
    std::string err;
    Image out;

#ifdef AETHER_LIBPNG
    CHECK(codec_for_extension("png") && codec_for_extension("png")->decode);
#endif
#ifdef AETHER_LIBJPEG
    CHECK(codec_for_extension("jpg") && codec_for_extension("jpg")->decode);
#endif

#ifdef AETHER_TIFF
    {
        const Codec* tiff = codec_for_extension("tiff");
        CHECK(tiff && tiff->decode && tiff->encode);
        if (tiff && tiff->encode) {
            Image src = Image::create(3, 2);
            for (int y = 0; y < 2; ++y)
                for (int x = 0; x < 3; ++x)
                    put(src, x, y, static_cast<uint8_t>(x * 80), static_cast<uint8_t>(y * 120),
                        static_cast<uint8_t>(40 + x + y), 255);
            err.clear();
            const std::vector<uint8_t> bytes = tiff->encode(src, &err);
            CHECK(!bytes.empty());
            out = Image{};
            err.clear();
            CHECK(decode_image(bytes.data(), bytes.size(), &out, &err));
            CHECK(pixels_equal(out, src));

            // Patch the IFD image-width entry to an oversized value: the
            // decoder must reject it before allocating the raster.
            std::vector<uint8_t> huge = bytes;
            if (huge.size() >= 8 && huge[0] == 'I' && huge[1] == 'I' && huge[2] == 42) {
                auto rd16 = [&](size_t o) {
                    return static_cast<uint16_t>(huge[o] | (huge[o + 1] << 8));
                };
                auto rd32 = [&](size_t o) {
                    return static_cast<uint32_t>(huge[o]) |
                           (static_cast<uint32_t>(huge[o + 1]) << 8) |
                           (static_cast<uint32_t>(huge[o + 2]) << 16) |
                           (static_cast<uint32_t>(huge[o + 3]) << 24);
                };
                const uint32_t ifd = rd32(4);
                if (ifd + 2 <= huge.size()) {
                    const uint16_t count = rd16(ifd);
                    for (uint16_t i = 0; i < count; ++i) {
                        const size_t e = ifd + 2 + static_cast<size_t>(i) * 12;
                        if (e + 12 > huge.size())
                            break;
                        if (rd16(e) == 256) {
                            huge[e + 2] = 4; // LONG
                            huge[e + 3] = 0;
                            const uint32_t big = 40000;
                            huge[e + 8] = static_cast<uint8_t>(big);
                            huge[e + 9] = static_cast<uint8_t>(big >> 8);
                            huge[e + 10] = static_cast<uint8_t>(big >> 16);
                            huge[e + 11] = static_cast<uint8_t>(big >> 24);
                            break;
                        }
                    }
                    // Call the TIFF codec directly: the registry may try
                    // other backends (libraw) first and keep their message.
                    Image bad;
                    err.clear();
                    CHECK(tiff->decode(huge.data(), huge.size(), &err).empty());
                    CHECK(err.find("too large") != std::string::npos);
                }
            }
        }
    }
#endif

#ifdef AETHER_HEIF
    {
        CHECK(codec_for_extension("heic") != nullptr);
        CHECK(codec_for_extension("avif") != nullptr);
    static const unsigned char kHeicFixture[] = {
        0x00, 0x00, 0x00, 0x1c, 0x66, 0x74, 0x79, 0x70, 0x68, 0x65, 0x69, 0x78,
        0x00, 0x00, 0x00, 0x00, 0x6d, 0x69, 0x66, 0x31, 0x68, 0x65, 0x69, 0x78,
        0x6d, 0x69, 0x61, 0x66, 0x00, 0x00, 0x01, 0x7e, 0x6d, 0x65, 0x74, 0x61,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0x68, 0x64, 0x6c, 0x72,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x70, 0x69, 0x63, 0x74,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x22, 0x69, 0x6c, 0x6f, 0x63, 0x00, 0x00, 0x00,
        0x00, 0x44, 0x40, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01,
        0xa2, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x8e, 0x00,
        0x00, 0x00, 0x23, 0x69, 0x69, 0x6e, 0x66, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x01, 0x00, 0x00, 0x00, 0x15, 0x69, 0x6e, 0x66, 0x65, 0x02, 0x00, 0x00,
        0x00, 0x00, 0x01, 0x00, 0x00, 0x68, 0x76, 0x63, 0x31, 0x00, 0x00, 0x00,
        0x00, 0x0e, 0x70, 0x69, 0x74, 0x6d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x00, 0x00, 0xfe, 0x69, 0x70, 0x72, 0x70, 0x00, 0x00, 0x00, 0xde,
        0x69, 0x70, 0x63, 0x6f, 0x00, 0x00, 0x00, 0x77, 0x68, 0x76, 0x63, 0x43,
        0x01, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xff, 0xf0, 0x00, 0xfc, 0xff, 0xf8, 0xf8, 0x00, 0x00, 0x0f, 0x03, 0x60,
        0x00, 0x01, 0x00, 0x17, 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x04, 0x08,
        0x00, 0x00, 0x03, 0x00, 0x9e, 0x38, 0x00, 0x00, 0x03, 0x00, 0x00, 0xff,
        0xba, 0x02, 0x40, 0x61, 0x00, 0x01, 0x00, 0x2a, 0x42, 0x01, 0x01, 0x04,
        0x08, 0x00, 0x00, 0x03, 0x00, 0x9e, 0x38, 0x00, 0x00, 0x03, 0x00, 0x00,
        0xff, 0x90, 0x04, 0x10, 0x20, 0xb2, 0xdd, 0x55, 0xd3, 0x5c, 0xdc, 0x04,
        0x34, 0x00, 0x10, 0x00, 0x00, 0x03, 0x01, 0x90, 0x00, 0x00, 0x03, 0x00,
        0x10, 0x80, 0x62, 0x00, 0x01, 0x00, 0x08, 0x44, 0x01, 0xc1, 0x70, 0x30,
        0x60, 0xb1, 0x20, 0x00, 0x00, 0x00, 0x13, 0x63, 0x6f, 0x6c, 0x72, 0x6e,
        0x63, 0x6c, 0x78, 0x00, 0x01, 0x00, 0x0d, 0x00, 0x00, 0x80, 0x00, 0x00,
        0x00, 0x14, 0x69, 0x73, 0x70, 0x65, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x40, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x28, 0x63, 0x6c,
        0x61, 0x70, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
        0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0xff, 0xff, 0xff, 0xc2, 0x00, 0x00,
        0x00, 0x02, 0xff, 0xff, 0xff, 0xc1, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00,
        0x00, 0x10, 0x70, 0x69, 0x78, 0x69, 0x00, 0x00, 0x00, 0x00, 0x03, 0x08,
        0x08, 0x08, 0x00, 0x00, 0x00, 0x18, 0x69, 0x70, 0x6d, 0x61, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x05, 0x81, 0x02, 0x03,
        0x05, 0x84, 0x00, 0x00, 0x00, 0x96, 0x6d, 0x64, 0x61, 0x74, 0x00, 0x00,
        0x00, 0x8a, 0x28, 0x01, 0xaf, 0x05, 0xb2, 0x1f, 0x58, 0x70, 0xd0, 0x2f,
        0x65, 0x04, 0xb3, 0xff, 0xff, 0x77, 0xfe, 0xeb, 0xfb, 0x6f, 0xd7, 0x7c,
        0xf7, 0xcf, 0x7c, 0xf7, 0xcf, 0x7c, 0xff, 0xcf, 0xfc, 0xff, 0xcf, 0xfc,
        0xff, 0xcf, 0xfc, 0xff, 0xcf, 0x95, 0x0f, 0xff, 0xfe, 0xc2, 0x5d, 0x55,
        0xad, 0xe6, 0x64, 0xcc, 0x0b, 0x24, 0x48, 0x7b, 0xae, 0x7e, 0xe7, 0xee,
        0x7e, 0xff, 0xaf, 0xfa, 0xff, 0xaf, 0xfb, 0x17, 0x6f, 0xfa, 0xff, 0xaf,
        0xfb, 0x04, 0xe7, 0xff, 0xf2, 0x48, 0x37, 0x78, 0xba, 0xe2, 0xf5, 0x9f,
        0x54, 0x14, 0x75, 0x42, 0xd1, 0x2d, 0x12, 0xd1, 0x28, 0x43, 0x1e, 0x31,
        0xe3, 0x1e, 0x2d, 0x13, 0x1e, 0x31, 0xe3, 0x1e, 0x2c, 0x20, 0x26, 0x62,
        0xb6, 0x2a, 0xb0, 0x59, 0x2e, 0x35, 0xc0, 0x64, 0x9b, 0xb3, 0xa0, 0x60,
        0x63, 0xe1, 0xa2, 0xd8, 0x5a, 0x63, 0x40, 0x64, 0x99, 0x05, 0xff, 0x20,
        0x0b, 0x60, 0x52, 0x2e, 0xeb, 0xf2, 0x27, 0x0c,
    };
        Image img;
        err.clear();
        CHECK(decode_image(kHeicFixture, sizeof(kHeicFixture), &img, &err));
        CHECK(img.w == 2 && img.h == 1);
        if (img.w == 2 && img.h == 1) {
            uint8_t p[4];
            get(img, 0, 0, p);
            CHECK(p[0] > 180 && p[2] < 80 && p[3] == 255);
            get(img, 1, 0, p);
            CHECK(p[2] > 180 && p[0] < 80 && p[3] == 255);
        }
        // Truncated input fails cleanly.
        Image bad;
        err.clear();
        CHECK(!decode_image(kHeicFixture, 20, &bad, &err));
        CHECK(!err.empty());
    }
#endif

#ifdef AETHER_JXL
    {
        CHECK(codec_for_extension("jxl") != nullptr);
    static const unsigned char kJxlFixture[] = {
        0xff, 0x0a, 0x00, 0x70, 0xb0, 0x12, 0x08, 0x08, 0x10, 0x00, 0xac, 0x02,
        0x4b, 0x18, 0x9b, 0x9c, 0x71, 0x84, 0x03, 0x38, 0x80, 0x03, 0x38, 0x20,
        0x4a, 0xc0, 0x39, 0x05, 0x01, 0x00, 0x20, 0x44, 0x80, 0x08, 0x10, 0x01,
        0x22, 0x40, 0xe4, 0x79, 0xe4, 0x9e, 0xbe, 0xa0, 0x73, 0xef, 0xad, 0xaa,
        0xaa, 0x7a, 0x49, 0x92, 0x24, 0x04, 0xd4, 0xdd, 0xdd, 0xdd, 0xdd, 0xdd,
        0x33, 0x33, 0xf3, 0xaa, 0xfe, 0xee, 0xee, 0xee, 0x2e, 0xfc, 0xbf, 0x7f,
        0xcf, 0x7f, 0x0f, 0x8d, 0x39, 0xe7, 0x5c, 0x6b, 0x9f, 0x7b, 0x93, 0x24,
        0x49, 0x08, 0xa8, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xfe, 0xff, 0xff, 0x9f,
        0x7b, 0x5f, 0x77, 0x77, 0x77, 0x37, 0xfc, 0xbf, 0x7f, 0xcf, 0x7f, 0x0f,
        0x8d, 0x39, 0xe7, 0x5c, 0x6b, 0x9f, 0x7b, 0x93, 0x24, 0x49, 0x08, 0xa8,
        0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xfe, 0xff, 0xff, 0x9f, 0x7b, 0x5f, 0x77,
        0x77, 0x77, 0x37, 0xfc, 0xbf, 0x7f, 0xcf, 0x7f, 0x0f, 0x8d, 0x39, 0xe7,
        0x5c, 0x6b, 0x9f, 0x7b, 0x93, 0x24, 0x49, 0x08, 0xa8, 0xaa, 0xaa, 0xaa,
        0xaa, 0xaa, 0xfe, 0xff, 0xff, 0x9f, 0x7b, 0x5f, 0x77, 0x77, 0x77, 0xf7,
        0x05, 0x64, 0x00, 0xe0, 0xe9, 0xcf, 0xb3, 0xdf, 0xd3, 0xff, 0xd9, 0xcf,
        0xd3, 0x3f, 0x08,
    };
        Image img;
        err.clear();
        CHECK(decode_image(kJxlFixture, sizeof(kJxlFixture), &img, &err));
        CHECK(img.w == 2 && img.h == 1);
        if (img.w == 2 && img.h == 1) {
            uint8_t p[4];
            get(img, 0, 0, p);
            CHECK(p[0] > 200 && p[2] < 60 && p[3] == 255);
            get(img, 1, 0, p);
            CHECK(p[2] > 200 && p[0] < 60 && p[3] == 255);
        }
        Image bad;
        err.clear();
        CHECK(!decode_image(kJxlFixture, 12, &bad, &err));
        CHECK(!err.empty());
    }
#endif

#ifdef AETHER_RSVG
    {
        // CSS class styling is handled by librsvg (the nanosvg fallback does
        // not parse <style> blocks), verifying the system renderer is used.
        const std::string svg =
            "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"4\" height=\"4\">"
            "<style>.c{fill:#00ff00}</style>"
            "<rect class=\"c\" width=\"4\" height=\"4\"/></svg>";
        Image img;
        err.clear();
        CHECK(decode_image(reinterpret_cast<const uint8_t*>(svg.data()), svg.size(),
                           &img, &err));
        CHECK(img.w == 4 && img.h == 4);
        if (img.w == 4 && img.h == 4) {
            uint8_t p[4];
            get(img, 2, 2, p);
            CHECK(p[1] > 200 && p[0] < 60 && p[3] == 255);
        }

        // Straight-alpha output from Cairo's premultiplied surface.
        const std::string half =
            "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"4\" height=\"4\">"
            "<rect width=\"4\" height=\"4\" fill=\"#ff0000\" fill-opacity=\"0.5\"/>"
            "</svg>";
        Image soft;
        err.clear();
        CHECK(decode_image(reinterpret_cast<const uint8_t*>(half.data()), half.size(),
                           &soft, &err));
        CHECK(soft.w == 4 && soft.h == 4);
        if (soft.w == 4 && soft.h == 4) {
            uint8_t p[4];
            get(soft, 1, 1, p);
            CHECK(p[0] > 220 && p[1] < 40 && p[2] < 40);
            CHECK(p[3] >= 120 && p[3] <= 136);
        }
    }
#endif

#ifdef AETHER_RAW
    {
        CHECK(aether::codec_for_extension("dng") != nullptr);
        std::vector<uint8_t> bytes;
        const std::string path = std::string(AETHER_FIXTURE_DIR) + "/tiny.dng";
        CHECK(aether::read_file(path, &bytes, &err));
        Image img;
        err.clear();
        CHECK(aether::decode_image(bytes.data(), bytes.size(), &img, &err));
        CHECK(img.w == 32 && img.h == 32);
        if (img.w == 32 && img.h == 32) {
            uint8_t p[4];
            get(img, 16, 16, p);
            CHECK(p[3] == 255);
            CHECK(p[0] + p[1] + p[2] > 0);
        }
        // Truncated RAW data fails cleanly (and still falls through to TIFF).
        Image bad;
        err.clear();
        CHECK(!aether::decode_image(bytes.data(), 40, &bad, &err));
        CHECK(!err.empty());
    }
#endif
}

void test_mip_selection() {
    using aether::mip_level_for_scale;
    // Magnification (or 1:1) always uses the full-resolution level.
    CHECK(mip_level_for_scale(4.0, 5) == 0);
    CHECK(mip_level_for_scale(1.0, 5) == 0);
    // Just below 1:1 must stay at full resolution instead of jumping to a
    // half-size mip that would be magnified (the old ceil() rule's blur).
    CHECK(mip_level_for_scale(0.99, 5) == 0);
    CHECK(mip_level_for_scale(0.75, 5) == 0);
    // Exact powers pick that level; in between, the larger mip is used so it
    // is never magnified.
    CHECK(mip_level_for_scale(0.5, 5) == 1);
    CHECK(mip_level_for_scale(0.49, 5) == 1);
    CHECK(mip_level_for_scale(0.26, 5) == 1);
    CHECK(mip_level_for_scale(0.25, 5) == 2);
    CHECK(mip_level_for_scale(0.1, 5) == 3);
    // Clamped to the available levels and safe for degenerate input.
    CHECK(mip_level_for_scale(0.001, 5) == 5);
    CHECK(mip_level_for_scale(0.5, 0) == 0);
    CHECK(mip_level_for_scale(0.0, 5) == 0);
    CHECK(mip_level_for_scale(-1.0, 5) == 0);
}

#ifdef AETHER_LCMS2
// Display-P3-like RGB profile used as a wide-gamut reference.
std::vector<uint8_t> make_p3_profile() {
    cmsCIExyY white{0.3127, 0.3290, 1.0};
    cmsCIExyYTRIPLE prim{{0.680, 0.320, 1.0}, {0.265, 0.690, 1.0}, {0.150, 0.060, 1.0}};
    cmsToneCurve* gamma = cmsBuildGamma(nullptr, 2.2);
    cmsToneCurve* curves[3] = {gamma, gamma, gamma};
    cmsHPROFILE profile = cmsCreateRGBProfile(&white, &prim, curves);
    std::vector<uint8_t> out;
    if (profile) {
        cmsUInt32Number len = 0;
        cmsSaveProfileToMem(profile, nullptr, &len);
        out.resize(len);
        cmsSaveProfileToMem(profile, out.data(), &len);
        out.resize(len);
        cmsCloseProfile(profile);
    }
    cmsFreeToneCurve(gamma);
    return out;
}

void test_color_management() {
    using namespace aether;
    const std::vector<uint8_t> p3 = make_p3_profile();
    CHECK(!p3.empty());

    Image img = Image::create(2, 1);
    put(img, 0, 0, 200, 100, 50, 255);
    put(img, 1, 0, 200, 100, 50, 128);
    std::string err;
    CHECK(color_manage_image(p3, &img, &err));
    uint8_t p[4];
    get(img, 0, 0, p);
    // Display-P3 (200,100,50) -> sRGB, cross-checked with ImageMagick.
    CHECK(std::abs(static_cast<int>(p[0]) - 216) <= 1);
    CHECK(std::abs(static_cast<int>(p[1]) - 93) <= 1);
    CHECK(std::abs(static_cast<int>(p[2]) - 24) <= 1);
    CHECK(p[3] == 255);
    get(img, 1, 0, p);
    CHECK(p[3] == 128); // alpha is preserved

    // An invalid profile is a best-effort failure: pixels stay untouched.
    const Image untouched = img;
    const std::vector<uint8_t> junk(32, 0xAB);
    CHECK(!color_manage_image(junk, &img, &err));
    CHECK(img.px == untouched.px);
}

void test_icc_extraction() {
    using namespace aether;
    const std::vector<uint8_t> profile = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

    // JPEG APP2 segments, split and out of order: they must be reassembled.
    {
        std::vector<uint8_t> jpg = {0xFF, 0xD8};
        const auto app2 = [&](int seq, int count, const std::vector<uint8_t>& part) {
            const size_t len = 2 + 12 + 2 + part.size();
            jpg.insert(jpg.end(), {0xFF, 0xE2, static_cast<uint8_t>(len >> 8),
                                   static_cast<uint8_t>(len)});
            const char tag[12] = {'I', 'C', 'C', '_', 'P', 'R', 'O', 'F', 'I', 'L', 'E', 0};
            jpg.insert(jpg.end(), tag, tag + 12);
            jpg.push_back(static_cast<uint8_t>(seq));
            jpg.push_back(static_cast<uint8_t>(count));
            jpg.insert(jpg.end(), part.begin(), part.end());
        };
        app2(2, 2, {9, 10, 11, 12, 13, 14, 15, 16});
        app2(1, 2, {1, 2, 3, 4, 5, 6, 7, 8});
        jpg.insert(jpg.end(), {0xFF, 0xD9});
        CHECK(extract_icc_profile(jpg.data(), jpg.size()) == profile);
    }

#ifdef AETHER_ZLIB
    // PNG iCCP (name, compression method, zlib stream) with a chunk CRC.
    {
        uLongf bound = compressBound(static_cast<uLong>(profile.size()));
        std::vector<uint8_t> z(bound);
        CHECK(compress(z.data(), &bound, profile.data(), static_cast<uLong>(profile.size())) == Z_OK);
        z.resize(bound);
        std::vector<uint8_t> chunk = {'t', 'e', 's', 't', 0, 0};
        chunk.insert(chunk.end(), z.begin(), z.end());

        std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
        const auto push_be = [&](uint32_t v) {
            png.insert(png.end(), {static_cast<uint8_t>(v >> 24),
                                   static_cast<uint8_t>(v >> 16),
                                   static_cast<uint8_t>(v >> 8),
                                   static_cast<uint8_t>(v)});
        };
        push_be(static_cast<uint32_t>(chunk.size()));
        const size_t type_at = png.size();
        png.insert(png.end(), {'i', 'C', 'C', 'P'});
        png.insert(png.end(), chunk.begin(), chunk.end());
        push_be(static_cast<uint32_t>(crc32(0, png.data() + type_at, 4 + chunk.size())));
        png.insert(png.end(), {'I', 'E', 'N', 'D'});
        CHECK(extract_icc_profile(png.data(), png.size()) == profile);
    }
#endif

    // WebP ICCP chunk.
    {
        std::vector<uint8_t> webp = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'E', 'B', 'P',
                                    'I', 'C', 'C', 'P'};
        const uint32_t len = static_cast<uint32_t>(profile.size());
        webp.insert(webp.end(), {static_cast<uint8_t>(len), static_cast<uint8_t>(len >> 8),
                                 static_cast<uint8_t>(len >> 16),
                                 static_cast<uint8_t>(len >> 24)});
        webp.insert(webp.end(), profile.begin(), profile.end());
        if (len & 1)
            webp.push_back(0);
        CHECK(extract_icc_profile(webp.data(), webp.size()) == profile);
    }

    // HEIF/AVIF: ftyp + meta (FullBox) -> iprp -> ipco -> colr('prof').
    {
        const auto box = [](const char* type, const std::vector<uint8_t>& payload) {
            std::vector<uint8_t> b;
            const uint32_t sz = static_cast<uint32_t>(8 + payload.size());
            b.insert(b.end(), {static_cast<uint8_t>(sz >> 24),
                               static_cast<uint8_t>(sz >> 16),
                               static_cast<uint8_t>(sz >> 8), static_cast<uint8_t>(sz)});
            b.insert(b.end(), type, type + 4);
            b.insert(b.end(), payload.begin(), payload.end());
            return b;
        };
        std::vector<uint8_t> colr_payload = {'p', 'r', 'o', 'f'};
        colr_payload.insert(colr_payload.end(), profile.begin(), profile.end());
        const std::vector<uint8_t> ipco = box("ipco", box("colr", colr_payload));
        const std::vector<uint8_t> iprp = box("iprp", ipco);
        std::vector<uint8_t> meta_payload = {0, 0, 0, 0}; // FullBox version/flags
        meta_payload.insert(meta_payload.end(), iprp.begin(), iprp.end());
        std::vector<uint8_t> file = box("ftyp", {'h', 'e', 'i', 'c', 0, 0, 0, 0});
        const std::vector<uint8_t> meta = box("meta", meta_payload);
        file.insert(file.end(), meta.begin(), meta.end());
        CHECK(extract_icc_profile(file.data(), file.size()) == profile);
    }

    // No profile, and unsupported containers.
    CHECK(extract_icc_profile(nullptr, 0).empty());
    const uint8_t plain[] = {'I', 'I', 42, 0, 8, 0, 0, 0, 0, 0, 0, 0};
    CHECK(extract_icc_profile(plain, sizeof(plain)).empty());

    // End to end: a JPEG tagged with a real wide-gamut profile is converted
    // on load instead of being shown as if it were sRGB.
    const Codec* jpg = codec_for_extension("jpg");
    if (jpg && jpg->encode) {
        Image src = Image::create(4, 4);
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
                put(src, x, y, 200, 100, 50, 255);
        std::string e;
        const std::vector<uint8_t> bytes = jpg->encode(src, &e);
        CHECK(!bytes.empty());
        CHECK(extract_icc_profile(bytes.data(), bytes.size()).empty());

        const std::vector<uint8_t> p3 = make_p3_profile();
        const size_t len = 2 + 12 + 2 + p3.size();
        std::vector<uint8_t> tagged(bytes.begin(), bytes.begin() + 2);
        tagged.insert(tagged.end(), {0xFF, 0xE2, static_cast<uint8_t>(len >> 8),
                                     static_cast<uint8_t>(len)});
        const char tag[12] = {'I', 'C', 'C', '_', 'P', 'R', 'O', 'F', 'I', 'L', 'E', 0};
        tagged.insert(tagged.end(), tag, tag + 12);
        tagged.insert(tagged.end(), {1, 1});
        tagged.insert(tagged.end(), p3.begin(), p3.end());
        tagged.insert(tagged.end(), bytes.begin() + 2, bytes.end());

        const std::string path = "aether_icc_test.jpg";
        FILE* fp = std::fopen(path.c_str(), "wb");
        CHECK(fp != nullptr);
        if (fp) {
            std::fwrite(tagged.data(), 1, tagged.size(), fp);
            std::fclose(fp);
        }
        LoadedImage loaded;
        CHECK(load_image_file(path, &loaded, &e));
        uint8_t px[4];
        get(loaded.still, 2, 2, px);
        CHECK(std::abs(static_cast<int>(px[0]) - 216) <= 3);
        CHECK(std::abs(static_cast<int>(px[1]) - 93) <= 3);
        CHECK(std::abs(static_cast<int>(px[2]) - 24) <= 3);
        std::remove(path.c_str());
    }
}
#endif

void test_png16() {
    using namespace aether;
    std::vector<uint8_t> bytes;
    std::string err;
    CHECK(read_file(std::string(AETHER_FIXTURE_DIR) + "/png16.png", &bytes, &err));
    Image img;
    CHECK(decode_image(bytes.data(), bytes.size(), &img, &err));
    CHECK(img.w == 2 && img.h == 2);
    if (img.w == 2 && img.h == 2) {
        // 16-bit samples are reduced to 8 bits by taking the high byte, with
        // no implicit gamma conversion (same for the libpng and stb backends).
        const uint8_t expected[2][2][3] = {
            {{0x12, 0x56, 0x9A}, {0xFF, 0x80, 0x01}},
            {{0x00, 0xFF, 0x80}, {0x11, 0x22, 0x33}},
        };
        for (int y = 0; y < 2; ++y) {
            for (int x = 0; x < 2; ++x) {
                uint8_t p[4];
                get(img, x, y, p);
                for (int c = 0; c < 3; ++c)
                    CHECK(p[c] == expected[y][x][c]);
                CHECK(p[3] == 255);
            }
        }
    }
}

void test_render_rotation() {
    using namespace aether;
    Image src = Image::create(3, 2);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 3; ++x)
            put(src, x, y, static_cast<uint8_t>(20 + x * 70), static_cast<uint8_t>(30 + y * 90),
                static_cast<uint8_t>(40 + x * 11 + y * 7),
                static_cast<uint8_t>((x == 1 && y == 1) ? 128 : 255));
    for (int rot = 1; rot < 4; ++rot) {
        int dw = 0, dh = 0;
        display_dimensions(src.w, src.h, rot, &dw, &dh);
        Frame f;
        f.base = &src;
        f.mips = nullptr;
        f.font = nullptr;
        f.rotation = rot;
        f.buf_scale = 1.0;
        f.buf_w = dw;
        f.buf_h = dh;
        f.log_w = dw;
        f.log_h = dh;
        f.scale = 1.0;
        f.offx = 0.0;
        f.offy = 0.0;
        std::vector<uint32_t> out(static_cast<size_t>(dw) * dh, 0);
        render_frame(f, out.data());

        const Image expected = rotate_quarters(src, rot);
        CHECK(expected.w == dw && expected.h == dh);
        bool ok = true;
        for (int y = 0; y < dh && ok; ++y) {
            for (int x = 0; x < dw; ++x) {
                uint8_t p[4];
                get(expected, x, y, p);
                const uint32_t r = (p[0] * p[3] + 127) / 255;
                const uint32_t g = (p[1] * p[3] + 127) / 255;
                const uint32_t b = (p[2] * p[3] + 127) / 255;
                const uint32_t want = 0xFF000000u | (r << 16) | (g << 8) | b;
                if (out[static_cast<size_t>(y) * dw + x] != want) {
                    ok = false;
                    break;
                }
            }
        }
        CHECK(ok);
    }

    // Scaled, offset presentation of a rotated frame must match rendering the
    // pre-rotated image without a presentation transform (up to rounding).
    const double scale = 1.5;
    const int W = 40, H = 40;
    const int offx = -2, offy = -3;
    for (int rot = 1; rot < 4; ++rot) {
        int dw = 0, dh = 0;
        display_dimensions(src.w, src.h, rot, &dw, &dh);
        Frame f;
        f.base = &src;
        f.font = nullptr;
        f.rotation = rot;
        f.buf_scale = 1.0;
        f.buf_w = W;
        f.buf_h = H;
        f.log_w = W;
        f.log_h = H;
        f.scale = scale;
        f.offx = offx;
        f.offy = offy;
        std::vector<uint32_t> got(static_cast<size_t>(W) * H, 0);
        render_frame(f, got.data());

        const Image pre = rotate_quarters(src, rot);
        Frame ref = f;
        ref.base = &pre;
        ref.rotation = 0;
        std::vector<uint32_t> want(static_cast<size_t>(W) * H, 0);
        render_frame(ref, want.data());

        bool close = true;
        for (int y = 0; y < H && close; ++y) {
            for (int x = 0; x < W; ++x) {
                const uint32_t a = got[static_cast<size_t>(y) * W + x];
                const uint32_t b = want[static_cast<size_t>(y) * W + x];
                CHECK((a >> 24) == 0xFFu);
                for (int shift = 0; shift <= 16; shift += 8) {
                    const int ca = static_cast<int>((a >> shift) & 0xFF);
                    const int cb = static_cast<int>((b >> shift) & 0xFF);
                    if (std::abs(ca - cb) > 2) {
                        close = false;
                        break;
                    }
                }
                if (!close)
                    break;
            }
        }
        CHECK(close);
    }
}

// The window surface is ARGB8888 with no compositor blur; every pixel we
// emit must be fully opaque (alpha byte 0xFF) or the window shows through.
void test_render_is_opaque() {
    const int W = 320, H = 200;
    std::vector<uint32_t> px(static_cast<size_t>(W) * H, 0xDEADBEEFu); // poison

    Image img = Image::create(64, 48);
    for (int y = 0; y < 48; ++y)
        for (int x = 0; x < 64; ++x)
            put(img, x, y, 200, 100, 50, 255); // opaque source
    const std::vector<Image> mips = aether::build_mip_levels(img);

    aether::Font font;
    font.load(kFontData, sizeof(kFontData));

    aether::Frame f;
    f.base = &img;
    f.mips = &mips;
    f.font = &font;
    f.log_w = W;
    f.log_h = H;
    f.buf_scale = 1;
    f.buf_w = W;
    f.buf_h = H;
    f.scale = 2.0; // image larger than window: covers everything
    f.offx = -10;
    f.offy = -10;
    f.meta = "File: a.png\nResolution: 64 x 48";
    f.help = "Keys:\n  F: fit";
    f.status = "saved";

    aether::render_frame(f, px.data());

    size_t transparent = 0;
    for (uint32_t p : px)
        if ((p >> 24) != 0xFFu)
            ++transparent;
    CHECK(transparent == 0);

    // A smaller-than-window image must still produce an opaque backdrop
    // (the letterbox area is background black, not transparent).
    std::vector<uint32_t> px2(static_cast<size_t>(W) * H, 0);
    aether::Frame f2 = f;
    f2.scale = 0.5;
    f2.offx = W / 4.0;
    f2.offy = H / 4.0;
    f2.meta.clear();
    f2.help.clear();
    f2.status.clear();
    aether::render_frame(f2, px2.data());
    for (uint32_t p : px2)
        CHECK((p >> 24) == 0xFFu);

    // The GPU path renders overlays into a straight-alpha RGBA image and
    // blends it over the image. Over a black backdrop it must match the CPU
    // overlay result pixel for pixel (same geometry, text layout and alpha).
    std::vector<uint32_t> cpu(static_cast<size_t>(W) * H, 0);
    aether::Frame fo = f;
    fo.base = nullptr;
    fo.mips = nullptr;
    aether::render_frame(fo, cpu.data());
    Image overlay = Image::create(W, H);
    aether::render_overlays_rgba(fo, &overlay);
    bool saw_overlay = false;
    int max_diff = 0;
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const uint8_t* o = overlay.row(y) + x * 4;
            if (o[3] != 0)
                saw_overlay = true;
            const uint32_t p = cpu[static_cast<size_t>(y) * W + x];
            for (int c = 0; c < 3; ++c) {
                const int got = (o[c] * o[3] + 127) / 255;
                const int want = static_cast<int>((p >> (16 - c * 8)) & 0xFF);
                max_diff = std::max(max_diff, std::abs(got - want));
            }
        }
    }
    CHECK(saw_overlay);
    CHECK(max_diff <= 2);
}

} // namespace

int main() {
    test_utf8_decode();
    test_font_wrap_hard_break();
    test_uri_list();
    test_natural_less();
    test_rotate_quarters();
    test_build_mips();
    test_codec_roundtrip();
    test_save_image();
    test_decode_gif_frames();
    test_streaming_gif_source();
    test_apng_and_animation_loader();
    test_optional_animations();
#ifdef AETHER_TIFF
    test_tiff_orientation();
    test_tiff_page_count();
#endif
#ifdef AETHER_WEBP
    test_animated_webp();
#endif
    test_optional_codecs();
    test_svg_decode();
    test_read_file();
    test_exif_orientation();
    test_trash();
    test_decode_limits();
    test_mip_selection();
    test_png16();
#ifdef AETHER_LCMS2
    test_color_management();
    test_icc_extraction();
#endif
    test_render_rotation();
    test_render_is_opaque();
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all checks passed\n");
    return 0;
}
