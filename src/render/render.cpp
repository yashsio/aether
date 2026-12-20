#include "render/render.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace aether {

namespace {

struct Bounds {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    double tx = 0.0, ty = 0.0, tw = 0.0, th = 0.0;
    bool valid() const { return x1 > x0 && y1 > y0; }
};

Bounds image_bounds(const Frame& f) {
    Bounds b;
    if (!f.base || f.base->empty())
        return b;
    int dw = 0, dh = 0;
    display_dimensions(f.base->w, f.base->h, f.rotation, &dw, &dh);
    const double s = f.buf_scale;
    b.tx = f.offx * s;
    b.ty = f.offy * s;
    b.tw = dw * f.scale * s;
    b.th = dh * f.scale * s;
    if (!(b.tw > 0.0) || !(b.th > 0.0))
        return b;
    b.x0 = std::max(0, static_cast<int>(b.tx));
    b.x1 = std::min(f.buf_w, static_cast<int>(std::ceil(b.tx + b.tw)));
    b.y0 = std::max(0, static_cast<int>(b.ty));
    b.y1 = std::min(f.buf_h, static_cast<int>(std::ceil(b.ty + b.th)));
    return b;
}

// Bilinear sampling for rotated views. The unrotated fast path below works
// in source scanline order; rotation would turn its row cache sideways, so
// this path maps each destination pixel back into source space instead.
//
// Rotation also turns sequential source rows into columns (or vice versa),
// which misses the cache on nearly every sample. The destination is walked
// in small tiles instead: a tile maps to a small source rectangle, so both
// the source reads and the destination writes stay resident. Inside a tile
// the axis that maps to source rows is iterated in the outer loop, keeping
// the inner loop's reads sequential.
void draw_image_rotated(const Frame& f, const Image& lvl, const Bounds& b,
                        uint32_t* px, bool premultiplied) {
    const int rot = normalized_rotation(f.rotation);
    const int lw = lvl.w, lh = lvl.h;
    int dw = 0, dh = 0;
    display_dimensions(lw, lh, rot, &dw, &dh);
    const double du = static_cast<double>(dw) / b.tw;
    const double dv = static_cast<double>(dh) / b.th;
    const uint32_t kBlack = 0xFF000000u;
    // A quarter turn swaps the axes: iterate x outermost so consecutive inner
    // iterations walk a source row rather than a source column.
    const bool transpose = rot == 1 || rot == 3;

    // Exact 1:1: the destination grid maps onto source texels, so no
    // filtering is needed - just permute and premultiply.
    if (du == 1.0 && dv == 1.0 && b.tx == std::floor(b.tx) &&
        b.ty == std::floor(b.ty)) {
        const int ox = static_cast<int>(b.tx);
        const int oy = static_cast<int>(b.ty);
        const auto copy = [&](int x, int y) {
            const int xd = x - ox;
            const int yd = y - oy;
            int sx = xd, sy = yd;
            switch (rot) {
            case 1: // 90 CW
                sx = yd;
                sy = (lh - 1) - xd;
                break;
            case 2: // 180
                sx = (lw - 1) - xd;
                sy = (lh - 1) - yd;
                break;
            case 3: // 270 CW
                sx = (lw - 1) - yd;
                sy = xd;
                break;
            default:
                break;
            }
            sx = std::clamp(sx, 0, lw - 1);
            sy = std::clamp(sy, 0, lh - 1);
            const uint8_t* p = lvl.row(sy) + static_cast<size_t>(sx) * 4;
            uint32_t r = p[0], g = p[1], bl = p[2];
            if (!premultiplied) {
                const uint32_t a = p[3];
                r = (r * a + 127) / 255;
                g = (g * a + 127) / 255;
                bl = (bl * a + 127) / 255;
            }
            px[static_cast<size_t>(y) * f.buf_w + x] = kBlack | (r << 16) | (g << 8) | bl;
        };
        if (transpose) {
            for (int x = b.x0; x < b.x1; ++x)
                for (int y = b.y0; y < b.y1; ++y)
                    copy(x, y);
        } else {
            for (int y = b.y0; y < b.y1; ++y)
                for (int x = b.x0; x < b.x1; ++x)
                    copy(x, y);
        }
        return;
    }

    const auto sample = [&](int x, int y) {
        const double xd = (x + 0.5 - b.tx) * du - 0.5;
        const double yd = (y + 0.5 - b.ty) * dv - 0.5;
        double sx = xd, sy = yd;
        switch (rot) {
        case 1: // 90 CW
            sx = yd;
            sy = (lh - 1.0) - xd;
            break;
        case 2: // 180
            sx = (lw - 1.0) - xd;
            sy = (lh - 1.0) - yd;
            break;
        case 3: // 270 CW
            sx = (lw - 1.0) - yd;
            sy = xd;
            break;
        default:
            break;
        }
        sx = std::clamp(sx, 0.0, static_cast<double>(lw - 1));
        sy = std::clamp(sy, 0.0, static_cast<double>(lh - 1));
        int x0 = std::min(static_cast<int>(sx), lw - 1);
        int y0 = std::min(static_cast<int>(sy), lh - 1);
        const int x1 = std::min(x0 + 1, lw - 1);
        const int y1 = std::min(y0 + 1, lh - 1);
        // NOLINTNEXTLINE(bugprone-incorrect-roundings): weights are >= 0
        uint32_t fx = static_cast<uint32_t>((sx - x0) * 128.0 + 0.5);
        // NOLINTNEXTLINE(bugprone-incorrect-roundings): weights are >= 0
        uint32_t fy = static_cast<uint32_t>((sy - y0) * 128.0 + 0.5);
        if (fx > 128)
            fx = 128;
        if (fy > 128)
            fy = 128;
        const uint32_t fx0 = 128 - fx;
        const uint32_t fy0 = 128 - fy;
        const uint8_t* row0 = lvl.row(y0);
        const uint8_t* row1 = lvl.row(y1);
        const auto channel = [&](int c) -> uint32_t {
            const uint32_t h0 = (row0[x0 * 4 + c] * fx0 + row0[x1 * 4 + c] * fx + 64) >> 7;
            const uint32_t h1 = (row1[x0 * 4 + c] * fx0 + row1[x1 * 4 + c] * fx + 64) >> 7;
            return (h0 * fy0 + h1 * fy + 64) >> 7;
        };
        uint32_t r = channel(0), g = channel(1), bl = channel(2);
        const uint32_t a = channel(3);
        if (!premultiplied) {
            r = (r * a + 127) / 255;
            g = (g * a + 127) / 255;
            bl = (bl * a + 127) / 255;
        }
        px[static_cast<size_t>(y) * f.buf_w + x] = kBlack | (r << 16) | (g << 8) | bl;
    };

    constexpr int kTile = 32;
    for (int ty = b.y0; ty < b.y1; ty += kTile) {
        const int ty_end = std::min(ty + kTile, b.y1);
        for (int tx = b.x0; tx < b.x1; tx += kTile) {
            const int tx_end = std::min(tx + kTile, b.x1);
            if (transpose) {
                for (int x = tx; x < tx_end; ++x)
                    for (int y = ty; y < ty_end; ++y)
                        sample(x, y);
            } else {
                for (int y = ty; y < ty_end; ++y)
                    for (int x = tx; x < tx_end; ++x)
                        sample(x, y);
            }
        }
    }
}

// Select the source level for the current magnification. Level 0 is the full
// resolution straight-alpha image; levels 1.. are premultiplied mips.
void draw_image(const Frame& f, uint32_t* px, const Bounds& b) {
    if (!f.base || !b.valid())
        return;
    const double eff = f.scale * f.buf_scale; // source pixels per destination pixel
    int idx = 0;
    if (eff < 1.0 && eff > 0.0) {
        // Pick the smallest mip that still covers the target resolution:
        // sampling it magnifies by <=2x, which keeps the filter in a
        // cache-friendly source range and avoids minification aliasing.
        idx = static_cast<int>(std::ceil(-std::log2(eff) - 1e-9));
    }
    const int max_level = f.mips ? static_cast<int>(f.mips->size()) : 0;
    idx = std::clamp(idx, 0, max_level);
    const bool premultiplied = idx > 0;
    const Image& lvl = premultiplied ? (*f.mips)[idx - 1] : *f.base;
    if (normalized_rotation(f.rotation) != 0) {
        draw_image_rotated(f, lvl, b, px, premultiplied);
        return;
    }

    const double du = lvl.w / b.tw; // source pixels per destination pixel
    const double dv = lvl.h / b.th;
    const int dest_w = b.x1 - b.x0;

    // Exact 1:1 integer-aligned copy: skip filtering entirely.
    if (du == 1.0 && dv == 1.0 && b.tx == std::floor(b.tx) &&
        b.ty == std::floor(b.ty)) {
        const int tx = static_cast<int>(b.tx);
        const int ty = static_cast<int>(b.ty);
        for (int y = b.y0; y < b.y1; ++y) {
            const int sy = std::clamp(y - ty, 0, lvl.h - 1);
            const uint8_t* row = lvl.row(sy);
            uint32_t* o = px + static_cast<size_t>(y) * f.buf_w;
            for (int x = b.x0; x < b.x1; ++x) {
                const int sx = std::clamp(x - tx, 0, lvl.w - 1);
                const uint8_t* p = row + static_cast<size_t>(sx) * 4;
                uint32_t r = p[0], g = p[1], bl = p[2];
                if (!premultiplied) {
                    const uint32_t a = p[3];
                    if (a != 255) {
                        r = (r * a + 127) / 255;
                        g = (g * a + 127) / 255;
                        bl = (bl * a + 127) / 255;
                    }
                }
                o[x] = 0xFF000000u | (r << 16) | (g << 8) | bl;
            }
        }
        return;
    }

    // Precompute horizontal taps once per frame, then resample each needed
    // source row horizontally once into planar 8-bit rows and reuse them
    // across scanlines. Vertical blending reads two pre-interpolated rows
    // and is vectorised (SSE2) for the common 8-pixel chunks. Both stages
    // use 7-bit fractional weights so products fit in signed 16-bit lanes.
    struct Tap {
        int x0, x1;
        uint32_t fx;
    };
    struct RowCache {
        int row = -1;
        std::vector<uint8_t> data; // 4 planes of dest_w bytes: R,G,B,A
    };
    thread_local std::vector<Tap> taps;
    thread_local RowCache cache[2];
    taps.resize(static_cast<size_t>(dest_w));
    const double max_u = lvl.w - 1;
    for (int i = 0; i < dest_w; ++i) {
        double u = (b.x0 + i + 0.5 - b.tx) * du - 0.5;
        u = std::clamp(u, 0.0, max_u);
        int ux0 = static_cast<int>(u);
        if (ux0 >= lvl.w)
            ux0 = lvl.w - 1;
        // NOLINTNEXTLINE(bugprone-incorrect-roundings): weights are >= 0
        uint32_t fx = static_cast<uint32_t>((u - ux0) * 128.0 + 0.5);
        if (fx > 128)
            fx = 128;
        taps[static_cast<size_t>(i)] = {ux0, std::min(ux0 + 1, lvl.w - 1), fx};
    }
    const size_t plane = static_cast<size_t>(dest_w);
    const size_t row_bytes = plane * 4;
    for (RowCache& c : cache) {
        if (c.data.size() < row_bytes)
            c.data.resize(row_bytes);
        c.row = -1;
    }
    int lru = 0;
    const auto get_row = [&](int r) -> const uint8_t* {
        for (int i = 0; i < 2; ++i) {
            if (cache[i].row == r) {
                lru = 1 - i;
                return cache[i].data.data();
            }
        }
        const int slot = lru;
        lru = 1 - slot;
        RowCache& c = cache[slot];
        c.row = r;
        const uint8_t* src = lvl.row(r);
        uint8_t* dr = c.data.data();
        uint8_t* dg = dr + plane;
        uint8_t* db = dg + plane;
        uint8_t* da = db + plane;
        int i = 0;
#if defined(__SSE2__)
        {
            const __m128i zero = _mm_setzero_si128();
            const __m128i round = _mm_set1_epi16(64);
            for (; i < dest_w; ++i) {
                const Tap& t = taps[static_cast<size_t>(i)];
                const uint8_t* p0 = src + static_cast<size_t>(t.x0) * 4;
                const uint8_t* p1 = src + static_cast<size_t>(t.x1) * 4;
                uint32_t q0, q1;
                std::memcpy(&q0, p0, 4);
                std::memcpy(&q1, p1, 4);
                const __m128i v0 =
                    _mm_unpacklo_epi8(_mm_cvtsi32_si128(static_cast<int>(q0)), zero);
                const __m128i v1 =
                    _mm_unpacklo_epi8(_mm_cvtsi32_si128(static_cast<int>(q1)), zero);
                const __m128i w0 = _mm_set1_epi16(static_cast<short>(128 - t.fx));
                const __m128i w1 = _mm_set1_epi16(static_cast<short>(t.fx));
                __m128i m = _mm_add_epi16(_mm_mullo_epi16(v0, w0), _mm_mullo_epi16(v1, w1));
                m = _mm_srli_epi16(_mm_add_epi16(m, round), 7);
                const uint32_t v = static_cast<uint32_t>(
                    _mm_cvtsi128_si32(_mm_packus_epi16(m, m)));
                dr[i] = static_cast<uint8_t>(v);
                dg[i] = static_cast<uint8_t>(v >> 8);
                db[i] = static_cast<uint8_t>(v >> 16);
                da[i] = static_cast<uint8_t>(v >> 24);
            }
        }
#endif
        for (; i < dest_w; ++i) {
            const Tap& t = taps[static_cast<size_t>(i)];
            const uint32_t fx0 = 128 - t.fx;
            const uint8_t* p0 = src + static_cast<size_t>(t.x0) * 4;
            const uint8_t* p1 = src + static_cast<size_t>(t.x1) * 4;
            dr[i] = static_cast<uint8_t>((p0[0] * fx0 + p1[0] * t.fx + 64) >> 7);
            dg[i] = static_cast<uint8_t>((p0[1] * fx0 + p1[1] * t.fx + 64) >> 7);
            db[i] = static_cast<uint8_t>((p0[2] * fx0 + p1[2] * t.fx + 64) >> 7);
            da[i] = static_cast<uint8_t>((p0[3] * fx0 + p1[3] * t.fx + 64) >> 7);
        }
        return c.data.data();
    };

    const double max_v = lvl.h - 1;
    const uint32_t kBlack = 0xFF000000u;
    for (int y = b.y0; y < b.y1; ++y) {
        double v = (y + 0.5 - b.ty) * dv - 0.5;
        v = std::clamp(v, 0.0, max_v);
        int vy0 = static_cast<int>(v);
        if (vy0 >= lvl.h)
            vy0 = lvl.h - 1;
        const int vy1 = std::min(vy0 + 1, lvl.h - 1);
        // NOLINTNEXTLINE(bugprone-incorrect-roundings): weights are >= 0
        uint32_t fy = static_cast<uint32_t>((v - vy0) * 128.0 + 0.5);
        if (fy > 128)
            fy = 128;
        const uint32_t fy0 = 128 - fy;
        const uint8_t* h0 = get_row(vy0);
        const uint8_t* h1 = get_row(vy1);
        uint32_t* o = px + static_cast<size_t>(y) * f.buf_w + b.x0;
        const uint8_t* r0 = h0;
        const uint8_t* g0 = h0 + plane;
        const uint8_t* bl0 = g0 + plane;
        const uint8_t* a0 = bl0 + plane;
        const uint8_t* r1 = h1;
        const uint8_t* g1 = h1 + plane;
        const uint8_t* bl1 = g1 + plane;
        const uint8_t* a1 = bl1 + plane;

        int i = 0;
#if defined(__SSE2__)
        {
            const __m128i zero = _mm_setzero_si128();
            const __m128i w0 = _mm_set1_epi16(static_cast<short>(fy0));
            const __m128i w1 = _mm_set1_epi16(static_cast<short>(fy));
            const __m128i round = _mm_set1_epi16(64);
            const __m128i ff = _mm_set1_epi8(static_cast<char>(0xFF));
            for (; i + 8 <= dest_w; i += 8) {
                const auto blend = [&](const uint8_t* x, const uint8_t* yv) -> __m128i {
                    const __m128i vx = _mm_unpacklo_epi8(
                        _mm_loadl_epi64(reinterpret_cast<const __m128i*>(x + i)), zero);
                    const __m128i vy = _mm_unpacklo_epi8(
                        _mm_loadl_epi64(reinterpret_cast<const __m128i*>(yv + i)), zero);
                    __m128i m = _mm_mullo_epi16(vx, w0);
                    m = _mm_add_epi16(m, _mm_mullo_epi16(vy, w1));
                    m = _mm_add_epi16(m, round);
                    return _mm_srli_epi16(m, 7);
                };
                __m128i rv = blend(r0, r1);
                __m128i gv = blend(g0, g1);
                __m128i bv = blend(bl0, bl1);
                if (!premultiplied) {
                    const __m128i av = blend(a0, a1);
                    const auto mul_alpha = [&](__m128i c) -> __m128i {
                        // c * a / 255 (rounded) for c, a in 0..255.
                        __m128i m = _mm_mullo_epi16(c, av);
                        m = _mm_add_epi16(m, _mm_set1_epi16(128));
                        m = _mm_add_epi16(m, _mm_srli_epi16(m, 8));
                        return _mm_srli_epi16(m, 8);
                    };
                    rv = mul_alpha(rv);
                    gv = mul_alpha(gv);
                    bv = mul_alpha(bv);
                }
                const __m128i r8 = _mm_packus_epi16(rv, rv);
                const __m128i g8 = _mm_packus_epi16(gv, gv);
                const __m128i b8 = _mm_packus_epi16(bv, bv);
                const __m128i bg = _mm_unpacklo_epi8(b8, g8);
                const __m128i ra = _mm_unpacklo_epi8(r8, ff);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(o + i),
                                 _mm_unpacklo_epi16(bg, ra));
                _mm_storeu_si128(reinterpret_cast<__m128i*>(o + i + 4),
                                 _mm_unpackhi_epi16(bg, ra));
            }
        }
#endif
        for (; i < dest_w; ++i) {
            uint32_t r = (r0[i] * fy0 + r1[i] * fy + 64) >> 7;
            uint32_t g = (g0[i] * fy0 + g1[i] * fy + 64) >> 7;
            uint32_t bl = (bl0[i] * fy0 + bl1[i] * fy + 64) >> 7;
            if (!premultiplied) {
                const uint32_t al = (a0[i] * fy0 + a1[i] * fy + 64) >> 7;
                r = (r * al + 127) / 255;
                g = (g * al + 127) / 255;
                bl = (bl * al + 127) / 255;
            }
            o[i] = kBlack | (r << 16) | (g << 8) | bl;
        }
    }
}

struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
};

// Black rounded rectangle, source-over onto the opaque backdrop.
void fill_rounded(uint32_t* px, int W, int H, Rect r, int radius, int alpha) {
    if (alpha <= 0 || r.w <= 0 || r.h <= 0)
        return;
    const int x0 = std::max(0, r.x), x1 = std::min(W, r.x + r.w);
    const int y0 = std::max(0, r.y), y1 = std::min(H, r.y + r.h);
    if (x1 <= x0 || y1 <= y0)
        return;
    radius = std::min({radius, r.w / 2, r.h / 2});
    const int keep = 255 - alpha;
    const long r2 = static_cast<long>(radius) * radius;
    for (int y = y0; y < y1; ++y) {
        uint32_t* o = px + static_cast<size_t>(y) * W;
        for (int x = x0; x < x1; ++x) {
            if (radius > 0) {
                const int cx = (x < r.x + radius)   ? r.x + radius - x
                               : (x >= r.x + r.w - radius) ? x - (r.x + r.w - radius - 1)
                                                           : 0;
                const int cy = (y < r.y + radius)   ? r.y + radius - y
                               : (y >= r.y + r.h - radius) ? y - (r.y + r.h - radius - 1)
                                                           : 0;
                if (cx > 0 && cy > 0 &&
                    static_cast<long>(cx) * cx + static_cast<long>(cy) * cy > r2)
                    continue;
            }
            const uint32_t p = o[x];
            const int r_ = static_cast<int>(p >> 16 & 0xFF) * keep / 255;
            const int g_ = static_cast<int>(p >> 8 & 0xFF) * keep / 255;
            const int b_ = static_cast<int>(p & 0xFF) * keep / 255;
            o[x] = 0xFF000000u | (static_cast<uint32_t>(r_) << 16) |
                   (static_cast<uint32_t>(g_) << 8) | static_cast<uint32_t>(b_);
        }
    }
}

void draw_line(uint32_t* px, int W, int H, const Font& font, int fpx, int pen_x, int y,
               const std::string& line) {
    const int base = y + font.ascent(fpx);
    size_t i = 0;
    int x = pen_x;
    while (i < line.size()) {
        const unsigned char c = static_cast<unsigned char>(line[i]);
        size_t len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (i + len > line.size())
            len = 1;
        uint32_t cp = c;
        if (len > 1) {
            cp = c & (0x7F >> (len + 1));
            for (size_t k = 1; k < len; ++k)
                cp = (cp << 6) | (static_cast<unsigned char>(line[i + k]) & 0x3F);
        }
        i += len;

        const Font::Glyph* g = font.glyph(fpx, cp);
        if (!g)
            continue;
        if (g->w > 0 && g->h > 0) {
            const int gx0 = x + g->xoff;
            const int gy0 = base + g->yoff;
            for (int yy = 0; yy < g->h; ++yy) {
                const int dy = gy0 + yy;
                if (dy < 0 || dy >= H)
                    continue;
                uint32_t* o = px + static_cast<size_t>(dy) * W;
                const uint8_t* arow = g->alpha.data() + static_cast<size_t>(yy) * g->w;
                for (int xx = 0; xx < g->w; ++xx) {
                    const int dx = gx0 + xx;
                    if (dx < 0 || dx >= W)
                        continue;
                    const int a = arow[xx];
                    if (a == 0)
                        continue;
                    const uint32_t p = o[dx];
                    const int r = static_cast<int>(p >> 16 & 0xFF) + ((255 - static_cast<int>(p >> 16 & 0xFF)) * a + 127) / 255;
                    const int g_ = static_cast<int>(p >> 8 & 0xFF) + ((255 - static_cast<int>(p >> 8 & 0xFF)) * a + 127) / 255;
                    const int b = static_cast<int>(p & 0xFF) + ((255 - static_cast<int>(p & 0xFF)) * a + 127) / 255;
                    o[dx] = 0xFF000000u | (static_cast<uint32_t>(r) << 16) |
                            (static_cast<uint32_t>(g_) << 8) | static_cast<uint32_t>(b);
                }
            }
        }
        x += g->advance;
    }
}

// Draws wrapped text in a rounded black panel. anchor: 0 = top-left,
// 1 = centered, 2 = bottom-left.
void draw_overlay(const Frame& f, uint32_t* px, const std::string& text, int base_px,
                  int anchor, int margin, int pad_x, int pad_y, int radius, int alpha) {
    if (text.empty() || !f.font || f.buf_w <= 0 || f.buf_h <= 0)
        return;
    const double s = f.buf_scale;
    const auto spx = [s](int v) { return static_cast<int>(std::lround(v * s)); };
    const int fpx = std::max(1, spx(base_px));
    const int margin_px = spx(margin);
    const int padx = spx(pad_x);
    const int pady = spx(pad_y);
    const int max_text_w = std::max(1, f.buf_w - 2 * (margin_px + padx));
    const std::vector<std::string> lines = f.font->wrap(fpx, text, max_text_w);
    if (lines.empty())
        return;

    int text_w = 0;
    for (const auto& l : lines)
        text_w = std::max(text_w, f.font->text_width(fpx, l));
    const int line_h = f.font->line_height(fpx);

    Rect bg;
    bg.w = std::min(text_w + 2 * padx, f.buf_w);
    bg.h = std::min(static_cast<int>(lines.size()) * line_h + 2 * pady, f.buf_h);
    switch (anchor) {
    case 1: // centered
        bg.x = (f.buf_w - bg.w) / 2;
        bg.y = (f.buf_h - bg.h) / 2;
        break;
    case 2: // bottom-left
        bg.x = margin_px;
        bg.y = f.buf_h - margin_px - bg.h;
        break;
    default: // top-left
        bg.x = margin_px;
        bg.y = margin_px;
        break;
    }

    fill_rounded(px, f.buf_w, f.buf_h, bg, std::max(0, spx(radius)), alpha);
    int y = bg.y + pady;
    for (const auto& l : lines) {
        draw_line(px, f.buf_w, f.buf_h, *f.font, fpx, bg.x + padx, y, l);
        y += line_h;
    }
}

// --- overlays into a transparent straight-alpha RGBA image (GPU path) -----

inline void blend_overlay_pixel(uint8_t* d, int r, int g, int b, int sa) {
    if (sa <= 0)
        return;
    if (sa >= 255) {
        d[0] = static_cast<uint8_t>(r);
        d[1] = static_cast<uint8_t>(g);
        d[2] = static_cast<uint8_t>(b);
        d[3] = 255;
        return;
    }
    const int da = d[3];
    if (da == 0) {
        d[0] = static_cast<uint8_t>(r);
        d[1] = static_cast<uint8_t>(g);
        d[2] = static_cast<uint8_t>(b);
        d[3] = static_cast<uint8_t>(sa);
        return;
    }
    const int outa = sa + (da * (255 - sa) + 127) / 255;
    if (outa <= 0) {
        std::memset(d, 0, 4);
        return;
    }
    const int dst_weight = da * (255 - sa);
    const int src_weight = sa * 255;
    const int denom = outa * 255;
    const auto mix = [&](int sc, int dc) {
        const int v = (sc * src_weight + dc * dst_weight + denom / 2) / denom;
        return static_cast<uint8_t>(std::clamp(v, 0, 255));
    };
    d[0] = mix(r, d[0]);
    d[1] = mix(g, d[1]);
    d[2] = mix(b, d[2]);
    d[3] = static_cast<uint8_t>(std::clamp(outa, 0, 255));
}

void fill_rounded_rgba(Image& img, Rect r, int radius, int alpha) {
    if (alpha <= 0 || r.w <= 0 || r.h <= 0)
        return;
    const int x0 = std::max(0, r.x), x1 = std::min(img.w, r.x + r.w);
    const int y0 = std::max(0, r.y), y1 = std::min(img.h, r.y + r.h);
    if (x1 <= x0 || y1 <= y0)
        return;
    radius = std::min({radius, r.w / 2, r.h / 2});
    const long r2 = static_cast<long>(radius) * radius;
    for (int y = y0; y < y1; ++y) {
        uint8_t* row = img.row(y);
        for (int x = x0; x < x1; ++x) {
            if (radius > 0) {
                const int cx = (x < r.x + radius)   ? r.x + radius - x
                               : (x >= r.x + r.w - radius) ? x - (r.x + r.w - radius - 1)
                                                           : 0;
                const int cy = (y < r.y + radius)   ? r.y + radius - y
                               : (y >= r.y + r.h - radius) ? y - (r.y + r.h - radius - 1)
                                                           : 0;
                if (cx > 0 && cy > 0 &&
                    static_cast<long>(cx) * cx + static_cast<long>(cy) * cy > r2)
                    continue;
            }
            blend_overlay_pixel(row + static_cast<size_t>(x) * 4, 0, 0, 0, alpha);
        }
    }
}

void draw_line_rgba(Image& img, const Font& font, int fpx, int pen_x, int y,
                    const std::string& line) {
    const int base = y + font.ascent(fpx);
    size_t i = 0;
    int x = pen_x;
    while (i < line.size()) {
        const unsigned char c = static_cast<unsigned char>(line[i]);
        size_t len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
        if (i + len > line.size())
            len = 1;
        uint32_t cp = c;
        if (len > 1) {
            cp = c & (0x7F >> (len + 1));
            for (size_t k = 1; k < len; ++k)
                cp = (cp << 6) | (static_cast<unsigned char>(line[i + k]) & 0x3F);
        }
        i += len;

        const Font::Glyph* g = font.glyph(fpx, cp);
        if (!g)
            continue;
        if (g->w > 0 && g->h > 0) {
            const int gx0 = x + g->xoff;
            const int gy0 = base + g->yoff;
            for (int yy = 0; yy < g->h; ++yy) {
                const int dy = gy0 + yy;
                if (dy < 0 || dy >= img.h)
                    continue;
                uint8_t* row = img.row(dy);
                const uint8_t* arow = g->alpha.data() + static_cast<size_t>(yy) * g->w;
                for (int xx = 0; xx < g->w; ++xx) {
                    const int dx = gx0 + xx;
                    if (dx < 0 || dx >= img.w)
                        continue;
                    const int a = arow[xx];
                    if (a == 0)
                        continue;
                    blend_overlay_pixel(row + static_cast<size_t>(dx) * 4, 255, 255, 255, a);
                }
            }
        }
        x += g->advance;
    }
}

void draw_overlay_rgba(Image& img, const Frame& f, const std::string& text, int base_px,
                       int anchor, int margin, int pad_x, int pad_y, int radius, int alpha) {
    if (text.empty() || !f.font)
        return;
    const double s = f.buf_scale;
    const auto spx = [s](int v) { return static_cast<int>(std::lround(v * s)); };
    const int fpx = std::max(1, spx(base_px));
    const int margin_px = spx(margin);
    const int padx = spx(pad_x);
    const int pady = spx(pad_y);
    const int max_text_w = std::max(1, img.w - 2 * (margin_px + padx));
    const std::vector<std::string> lines = f.font->wrap(fpx, text, max_text_w);
    if (lines.empty())
        return;

    int text_w = 0;
    for (const auto& l : lines)
        text_w = std::max(text_w, f.font->text_width(fpx, l));
    const int line_h = f.font->line_height(fpx);

    Rect bg;
    bg.w = std::min(text_w + 2 * padx, img.w);
    bg.h = std::min(static_cast<int>(lines.size()) * line_h + 2 * pady, img.h);
    switch (anchor) {
    case 1:
        bg.x = (img.w - bg.w) / 2;
        bg.y = (img.h - bg.h) / 2;
        break;
    case 2:
        bg.x = margin_px;
        bg.y = img.h - margin_px - bg.h;
        break;
    default:
        bg.x = margin_px;
        bg.y = margin_px;
        break;
    }

    fill_rounded_rgba(img, bg, std::max(0, spx(radius)), alpha);
    int y = bg.y + pady;
    for (const auto& l : lines) {
        draw_line_rgba(img, *f.font, fpx, bg.x + padx, y, l);
        y += line_h;
    }
}

} // namespace

void render_overlays_rgba(const Frame& f, Image* out) {
    if (!out || out->w <= 0 || out->h <= 0 ||
        out->px.size() != static_cast<size_t>(out->w) * out->h * 4)
        return;
    std::fill(out->px.begin(), out->px.end(), 0);
    if (!f.font)
        return;
    if (!f.meta.empty())
        draw_overlay_rgba(*out, f, f.meta, 13, 0, 8, 6, 4, 4, 180);
    if (!f.help.empty())
        draw_overlay_rgba(*out, f, f.help, 15, 1, 20, 10, 8, 6, 200);
    if (!f.status.empty())
        draw_overlay_rgba(*out, f, f.status, 13, 2, 8, 6, 4, 4, 200);
}

void render_frame(const Frame& f, uint32_t* px) {
    if (f.buf_w <= 0 || f.buf_h <= 0)
        return;
    const Bounds b = image_bounds(f);
    const bool covers = b.valid() && b.x0 == 0 && b.y0 == 0 && b.x1 == f.buf_w &&
                        b.y1 == f.buf_h;
    if (!covers) {
        const size_t n = static_cast<size_t>(f.buf_w) * f.buf_h;
        std::fill(px, px + n, 0xFF000000u);
    }

    draw_image(f, px, b);

    if (!f.meta.empty())
        draw_overlay(f, px, f.meta, 13, 0, 8, 6, 4, 4, 180);
    if (!f.help.empty())
        draw_overlay(f, px, f.help, 15, 1, 20, 10, 8, 6, 200);
    if (!f.status.empty())
        draw_overlay(f, px, f.status, 13, 2, 8, 6, 4, 4, 200);
}

} // namespace aether
