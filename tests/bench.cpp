// Micro-benchmarks for the hot paths: mip generation, CPU composition at
// several scales/rotations, overlay rasterization and codec decode.
//
// This is a development tool, not a test: numbers are machine-dependent and
// nothing here is asserted. Build it with the normal build and run:
//
//   ./aether_bench [--iters N] [--size WxH]
//
// The default is a 4096x3072 image into a 1280x800 buffer.

#include "font_data.hpp" // generated from assets/font-subset.ttf

#include "image/codecs.hpp"
#include "image/image.hpp"
#include "image/ops.hpp"
#include "render/render.hpp"
#include "text/text.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace aether;

namespace {

// Keep benchmarked work observable so the optimizer cannot drop it.
uint64_t g_sink = 0;

struct Stats {
    double min_ms = 0.0;
    double median_ms = 0.0;
    double mean_ms = 0.0;
};

template <typename Fn>
Stats measure(int iters, Fn&& fn) {
    fn(); // warm up caches and lazily allocated scratch space
    std::vector<double> samples;
    samples.reserve(static_cast<size_t>(iters));
    for (int i = 0; i < iters; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        fn();
        const auto t1 = std::chrono::steady_clock::now();
        samples.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
    }
    std::sort(samples.begin(), samples.end());
    Stats s;
    s.min_ms = samples.front();
    s.median_ms = samples[samples.size() / 2];
    double sum = 0.0;
    for (double v : samples)
        sum += v;
    s.mean_ms = sum / static_cast<double>(samples.size());
    return s;
}

// `mpix` > 0 reports throughput in megapixels per second at the median time.
void report(const std::string& name, const Stats& s, double mpix = 0.0) {
    if (mpix > 0.0) {
        const double mps = mpix / (s.median_ms / 1000.0) / 1e6;
        std::printf("%-34s %9.3f ms  min %8.3f  %8.1f MP/s\n", name.c_str(),
                    s.median_ms, s.min_ms, mps);
    } else {
        std::printf("%-34s %9.3f ms  min %8.3f\n", name.c_str(), s.median_ms,
                    s.min_ms);
    }
}

Image make_image(int w, int h) {
    Image img = Image::create(w, h);
    uint32_t state = 0x12345678u;
    for (int y = 0; y < h; ++y) {
        uint8_t* row = img.row(y);
        for (int x = 0; x < w; ++x) {
            state = state * 1664525u + 1013904223u;
            row[x * 4 + 0] = static_cast<uint8_t>(w > 1 ? x * 255 / (w - 1) : 0);
            row[x * 4 + 1] = static_cast<uint8_t>(h > 1 ? y * 255 / (h - 1) : 0);
            row[x * 4 + 2] = static_cast<uint8_t>(state >> 24);
            // Varying alpha exercises the premultiply path without making the
            // image mostly transparent.
            row[x * 4 + 3] = static_cast<uint8_t>(192 + (state >> 16) % 64);
        }
    }
    return img;
}

Frame make_frame(const Image& img, const std::vector<Image>& mips, int buf_w,
                 int buf_h, double scale, int rotation) {
    Frame f;
    f.base = &img;
    f.mips = mips.empty() ? nullptr : &mips;
    f.font = nullptr;
    f.rotation = rotation;
    f.log_w = buf_w;
    f.log_h = buf_h;
    f.buf_scale = 1.0;
    f.buf_w = buf_w;
    f.buf_h = buf_h;
    int dw = 0, dh = 0;
    display_dimensions(img.w, img.h, rotation, &dw, &dh);
    // scale <= 0 means "exact fit" for this rotation.
    if (scale <= 0.0)
        scale = std::min(static_cast<double>(buf_w) / dw,
                         static_cast<double>(buf_h) / dh);
    f.scale = scale;
    f.offx = (buf_w - dw * scale) / 2.0;
    f.offy = (buf_h - dh * scale) / 2.0;
    return f;
}

uint64_t mip_pixels(const Image& img) {
    uint64_t total = 0;
    int w = img.w, h = img.h;
    while (w > 1 || h > 1) {
        w = std::max(1, w / 2);
        h = std::max(1, h / 2);
        total += static_cast<uint64_t>(w) * h;
    }
    return total;
}

} // namespace

int main(int argc, char** argv) {
    int iters = 20;
    int W = 4096, H = 3072;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--iters" && i + 1 < argc) {
            iters = std::max(1, std::atoi(argv[++i]));
        } else if (arg == "--size" && i + 1 < argc) {
            int w = 0, h = 0;
            if (std::sscanf(argv[++i], "%dx%d", &w, &h) != 2 || w <= 0 || h <= 0 ||
                w > 32768 || h > 32768 || static_cast<uint64_t>(w) * h > 100000000ull) {
                std::fprintf(stderr, "aether_bench: invalid --size (1..32768, <= 100 MP)\n");
                return 2;
            }
            W = w;
            H = h;
        } else {
            std::fprintf(stderr, "usage: aether_bench [--iters N] [--size WxH]\n");
            return 2;
        }
    }

    constexpr int kBufW = 1280;
    constexpr int kBufH = 800;
    std::printf("aether benchmark: image %dx%d (%.1f MP), buffer %dx%d, %d iterations\n",
                W, H, static_cast<double>(W) * H / 1e6, kBufW, kBufH, iters);

    const Image img = make_image(W, H);
    const std::vector<Image> mips = build_mip_levels(img);

    // --- CPU composition -----------------------------------------------------
    std::vector<uint32_t> out(static_cast<size_t>(kBufW) * kBufH);
    const double pixels = static_cast<double>(kBufW) * kBufH;
    struct RenderCase {
        const char* name;
        double scale; // <= 0: exact fit for the rotation
        int rotation;
    };
    const RenderCase cases[] = {
        {"render 1:1", 1.0, 0},
        {"render fit (minified)", 0.0, 0},
        {"render upscale 2x", 2.0, 0},
        {"render rot90 fit", 0.0, 1},
        {"render rot90 1:1", 1.0, 1},
        {"render rot180 fit", 0.0, 2},
        {"render rot270 fit", 0.0, 3},
    };
    for (const RenderCase& c : cases) {
        const Frame f = make_frame(img, mips, kBufW, kBufH, c.scale, c.rotation);
        Stats s = measure(iters, [&] {
            render_frame(f, out.data());
            g_sink += out[out.size() / 2];
        });
        report(c.name, s, pixels);
    }

    // --- mip generation ------------------------------------------------------
    const double mip_mp = static_cast<double>(mip_pixels(img));
    report("mip build",
           measure(std::max(3, iters / 4),
                   [&] {
                       const std::vector<Image> levels = build_mip_levels(img);
                       g_sink += levels.size() + levels.back().w;
                   }),
           mip_mp);

    // --- overlays ------------------------------------------------------------
    {
        Font font;
        font.load(kFontData, sizeof(kFontData));
        Frame fo;
        fo.font = &font;
        fo.log_w = kBufW;
        fo.log_h = kBufH;
        fo.buf_scale = 1.0;
        fo.buf_w = kBufW;
        fo.buf_h = kBufH;
        fo.meta = "File: photo.jpg\nPath: /home/user/pictures/photo.jpg\n"
                  "Size: 1234567 bytes\nResolution: 4096 x 3072\n"
                  "Modified: 2026-12-20T10:00:00";
        fo.help = "Keys:\n  F / double-click: fit or 1:1\n  0 / 1: reset 1:1\n"
                  "  +/-: zoom\n  arrows/space: navigate\n  Ctrl+R / Ctrl+L: rotate\n"
                  "  Ctrl+S: save rotation\n  M: metadata\n  ?: help\n  Q/Esc: quit";
        fo.status = "Moved \"photo.jpg\" to Trash";
        Image overlay = Image::create(kBufW, kBufH);
        report("overlays (meta+help+status)",
               measure(iters, [&] {
                   render_overlays_rgba(fo, &overlay);
                   g_sink += overlay.px[0];
               }),
               pixels);
    }

    // --- codec decode --------------------------------------------------------
    {
        const Image mid = make_image(2048, 1536);
        const double mid_mp = static_cast<double>(mid.w) * mid.h;
        for (const char* ext : {"png", "bmp", "tga", "jpg"}) {
            const Codec* codec = codec_for_extension(ext);
            if (!codec || !codec->encode)
                continue;
            std::string err;
            const std::vector<uint8_t> bytes = codec->encode(mid, &err);
            if (bytes.empty())
                continue;
            Image got;
            char name[64];
            std::snprintf(name, sizeof(name), "decode %s (%zu KiB)", ext, bytes.size() / 1024);
            report(name,
                   measure(iters, [&] {
                       got = Image{};
                       decode_image(bytes.data(), bytes.size(), &got, &err);
                       g_sink += got.w;
                   }),
                   mid_mp);
        }
    }

    std::printf("checksum: %llu\n", static_cast<unsigned long long>(g_sink));
    return 0;
}
