# Rendering

Aether has two presentation backends that consume the same `Frame`
descriptor: a CPU renderer writing XRGB8888 into a `wl_shm` buffer, and an
optional EGL/GLES2 renderer.

## The Frame contract

`src/render/render.hpp`:

```cpp
struct Frame {
    const Image* base;                 // full-res straight-alpha RGBA, may be null
    const std::vector<Image>* mips;     // premultiplied levels, unrotated orientation
    const Font* font;
    int rotation;                      // clockwise quarter turns (0..3)
    int log_w, log_h;                   // logical window size
    double buf_scale;                  // physical pixels per logical pixel
    int buf_w, buf_h;                  // physical buffer size
    double scale;                      // image pixels per logical pixel
    double offx, offy;                 // logical top-left of the image
    std::string meta, help, status;     // overlay text, empty = hidden
};
```

`log_w/log_h`, `offx/offy` and `scale` are logical; `buf_w/buf_h` are physical.
The buffer coordinate of the image origin is `off * buf_scale` and its size is
`display_dimensions(base->w, base->h, rotation) * scale * buf_scale`.

## CPU renderer (`src/render/render.cpp`)

- Computes the clipped destination rectangle. If the image does not cover the
  whole buffer, the buffer is cleared to opaque black first (the surface is
  ARGB8888 with no compositor blur, so every output pixel must be opaque).
- Selects a mip level with `mip_level_for_scale()`: for effective
  magnification `eff = scale * buf_scale` below 1, level `floor(-log2(eff))`,
  clamped to the available levels. This never magnifies a smaller mip (the
  previous `ceil` rule did, by up to 2x, which made fit mode look blurry
  compared with 1:1) and never minifies by more than 2x, where bilinear's 2x2
  footprint still covers the source. Level 0 is the straight-alpha base;
  levels 1.. are premultiplied mips.
- Exact integer-aligned 1:1 copies skip filtering entirely.
- General scaling uses separable bilinear filtering: horizontal taps are
  computed once, source rows are horizontally resampled into planar RGBA row
  caches (two-entry LRU), and vertical blending is SSE2-vectorized where
  available.
- Rotated views use `draw_image_rotated()`: it maps each destination pixel
  back into source space with the inverse quarter-turn transform. The
  destination is walked in 32x32 tiles (transposed for 90/270 degrees) so the
  rotated source reads stay sequential and cache-resident; without that,
  rotation turns sequential source rows into columns and misses the cache on
  nearly every sample. Exact 1:1 rotated views skip filtering entirely and
  permute texels directly. The unrotated fast path's row cache cannot be
  reused because rotation turns scanlines sideways.
- Overlays (metadata, help, status) are drawn last as rounded translucent black
  panels with the embedded font.

`render_overlays_rgba()` produces the same overlays into a transparent
straight-alpha image, which the GPU backend uploads as one texture.

## GPU renderer (`src/platform/gl_renderer.cpp`)

Enabled at build time when `AETHER_GL` is on and the `egl`, `glesv2` and
`wayland-egl` pkg-config modules exist.

- Creates an EGL display (preferring the Wayland platform via
  `eglGetPlatformDisplayEXT`), a GLES2 context and a `wl_egl_window` over the
  app surface, with `eglSwapInterval(1)`.
- Two simple shaders: a pass-through vertex shader and a fragment shader that
  either outputs the sampled color (premultiplied input) or premultiplies it
  (`rgb * a`, straight-alpha level 0 / overlay). Blending is
  `GL_ONE, GL_ONE_MINUS_SRC_ALPHA` for both cases.
- Each image level (base plus every CPU mip) is uploaded as a texture when the
  source data changes, tracked by data pointers and dimensions. Storage is
  reused when the dimensions are unchanged (`glTexSubImage2D`), so animation
  frames only replace texels instead of reallocating every texture.
- The overlay RGBA image is cached by a key of its text, buffer scale and
  buffer dimensions, so it is only re-rasterized and re-uploaded when it
  actually changes.
- Level selection matches the CPU renderer exactly.
- If EGL initialization or a surface/context/swap operation fails, the window
  prints the reason and falls back to the `wl_shm` path for that and later
  frames.

### Mipmap policy

Aether uploads the CPU-generated premultiplied mip chain instead of calling
`glGenerateMipmap()` because:

- GLES2 only allows mipmapped textures with power-of-two dimensions, while
  arbitrary images are common.
- Generating mips from straight-alpha level 0 filters un-premultiplied color
  and leaves dark fringes on transparent edges.
- Sharing the CPU chain keeps GPU and CPU output consistent and keeps mip
  selection identical between backends.

### Texture tiling

`GL_MAX_TEXTURE_SIZE` is queried at init. Levels that fit are a single texture.
Larger levels (up to the 32768-pixel image side limit) are split into tiles of
at most `min(GL_MAX_TEXTURE_SIZE - 2, 2048)` inner pixels, each uploaded with a
one-pixel duplicated border. The UV range excludes the border, so `GL_LINEAR`
sampling at tile edges is identical to sampling the untiled image - no seams at
any zoom or mip level. The overlay is tiled the same way.

### Rotation

Tiles are rotated at draw time by permuting UV corners and transforming tile
rectangles, e.g. for 90° clockwise `(sx, sy) -> (H - sy, sx)`. Nothing is
copied: the same textures are drawn for every rotation.

## Fractional scaling

`Window` honours `wl_surface` scale and, when `wp_fractional_scale_v1` and
`wp_viewporter` are available, sets the viewport destination to the logical
size while the buffer stays at the fractional physical size. `buf_scale` is
exact (`scale/120`), and both renderers work in physical buffer pixels.
