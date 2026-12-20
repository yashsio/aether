// Offscreen GPU renderer tests: render through GlRenderer into an EGL
// pbuffer and compare the readback against the CPU renderer. Requires a
// working EGL/GLES2 driver; the test skips (passes) when none is available.

#include "image/image.hpp"
#include "image/ops.hpp"
#include "platform/gl_renderer.hpp"
#include "render/render.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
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

using namespace aether;

constexpr int kWidth = 64;
constexpr int kHeight = 64;

void put(Image& img, int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    uint8_t* p = img.row(y) + static_cast<size_t>(x) * 4;
    p[0] = r;
    p[1] = g;
    p[2] = b;
    p[3] = a;
}

Image make_source() {
    Image img = Image::create(20, 12);
    for (int y = 0; y < img.h; ++y)
        for (int x = 0; x < img.w; ++x)
            put(img, x, y, static_cast<uint8_t>(x * 13 + y * 7),
                static_cast<uint8_t>(x * 5 + y * 29),
                static_cast<uint8_t>(x * 31 + y * 3), 255);
    return img;
}

struct Case {
    int rotation;
    double scale;
    double offx, offy;
    int tolerance;
    const char* name;
};

bool compare_case(GlRenderer& gl, const Image& img, const std::vector<Image>& mips,
                  const Case& c) {
    Frame f;
    f.base = &img;
    f.mips = mips.empty() ? nullptr : &mips;
    f.font = nullptr;
    f.rotation = c.rotation;
    f.buf_scale = 1.0;
    f.buf_w = kWidth;
    f.buf_h = kHeight;
    f.log_w = kWidth;
    f.log_h = kHeight;
    f.scale = c.scale;
    f.offx = c.offx;
    f.offy = c.offy;

    std::vector<uint32_t> cpu(static_cast<size_t>(kWidth) * kHeight, 0);
    render_frame(f, cpu.data());

    if (!gl.render(f)) {
        std::fprintf(stderr, "%s: gl render failed: %s\n", c.name, gl.error().c_str());
        return false;
    }
    std::vector<uint8_t> rgba;
    if (!gl.read_pixels(&rgba) || rgba.size() != static_cast<size_t>(kWidth) * kHeight * 4) {
        std::fprintf(stderr, "%s: gl readback failed: %s\n", c.name, gl.error().c_str());
        return false;
    }

    int max_diff = 0;
    long over = 0;
    int worst_x = 0, worst_y = 0, worst_channel = 0;
    int printed = 0;
    for (int y = 0; y < kHeight; ++y) {
        // glReadPixels returns bottom-up rows; the CPU buffer is top-down.
        const uint8_t* row =
            rgba.data() + static_cast<size_t>(kHeight - 1 - y) * kWidth * 4;
        for (int x = 0; x < kWidth; ++x) {
            const uint32_t p = cpu[static_cast<size_t>(y) * kWidth + x];
            const uint8_t* g = row + static_cast<size_t>(x) * 4;
            for (int k = 0; k < 3; ++k) {
                const int a = static_cast<int>((p >> (16 - k * 8)) & 0xFF);
                const int d = std::abs(a - static_cast<int>(g[k]));
                if (d > max_diff) {
                    max_diff = d;
                    worst_x = x;
                    worst_y = y;
                    worst_channel = k;
                }
                if (d > c.tolerance) {
                    ++over;
                    if (printed < 16) {
                        std::fprintf(stderr, "  %s mismatch %d,%d ch%d cpu=%d gpu=%d\n",
                                     c.name, x, y, k, a, static_cast<int>(g[k]));
                        ++printed;
                    }
                }
            }
        }
    }
    if (over) {
        std::fprintf(stderr,
                     "%s: %ld channel(s) over tolerance %d (max diff %d at %d,%d ch%d)\n",
                     c.name, over, c.tolerance, max_diff, worst_x, worst_y,
                     worst_channel);
        return false;
    }
    return true;
}

void run(int max_tex) {
    GlRenderer gl(kWidth, kHeight, max_tex);
    if (!gl.ok()) {
        std::printf("gl tests skipped (max_tex=%d): %s\n", max_tex, gl.error().c_str());
        return;
    }
    if (max_tex > 0)
        CHECK(gl.max_texture_size() == max_tex);

    const Image img = make_source();
    const std::vector<Image> mips = build_mip_levels(img);

    // Rotations at 2x. Integer origins keep the CPU and GPU coverage
    // identical: the CPU renderer also paints partially covered boundary
    // pixels (with clamped sampling) while GL rasterization clips them.
    for (int rot = 0; rot < 4; ++rot) {
        const Case c{rot, 2.0, 6.0, 8.0, 4, "rotate-2x"};
        CHECK(compare_case(gl, img, mips, c));
    }
    // 1:1 integer-aligned: exercises the exact copy path.
    {
        const Case c{0, 1.0, 10.0, 20.0, 1, "exact-1to1"};
        CHECK(compare_case(gl, img, mips, c));
    }
    // Minification selects a premultiplied mip (0.4 -> level 2).
    {
        const Case c{0, 0.4, 6.0, 8.0, 4, "mip-0.4x"};
        CHECK(compare_case(gl, img, mips, c));
    }
    // Rotated minification: mip selection combined with UV rotation.
    {
        const Case c{1, 0.4, 6.0, 8.0, 4, "mip-rotate"};
        CHECK(compare_case(gl, img, mips, c));
    }
    // Rendering the same frame twice must reuse the cached textures and still
    // produce identical output.
    {
        const Case c{3, 1.5, -3.0, 2.0, 4, "cached-repeat"};
        CHECK(compare_case(gl, img, mips, c));
        CHECK(compare_case(gl, img, mips, c));
    }
    // Same dimensions, different pixels: texture storage is reused through
    // glTexSubImage2D, and switching back must also work.
    {
        Image img2 = img;
        for (int y = 0; y < img2.h; ++y)
            for (int x = 0; x < img2.w; ++x)
                put(img2, x, y, static_cast<uint8_t>(255 - x * 9 - y * 3),
                    static_cast<uint8_t>(x * 17 + y * 5),
                    static_cast<uint8_t>(x * 2 + y * 23), 255);
        const std::vector<Image> mips2 = build_mip_levels(img2);
        CHECK(compare_case(gl, img2, mips2, Case{2, 2.0, 6.0, 8.0, 4, "reuse-same-size"}));
        CHECK(compare_case(gl, img, mips, Case{0, 2.0, 6.0, 8.0, 4, "reuse-back"}));
    }
}

} // namespace

int main() {
    run(8); // force the tiled path (20x12 source splits into 6x6 inner tiles)
    run(0); // driver default limit (usually a single texture)
    if (g_failures) {
        std::fprintf(stderr, "%d gl check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all gl checks passed\n");
    return 0;
}
