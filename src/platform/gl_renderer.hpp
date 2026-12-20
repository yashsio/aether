#pragma once

#ifdef AETHER_GL

#include "render/render.hpp"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <wayland-client.h>

#include <cstdint>
#include <string>
#include <vector>

struct wl_egl_window;

namespace aether {

// Optional EGL/GLES2 presentation backend. Uploads the full-resolution image
// and its premultiplied CPU mip levels as textures, draws the viewport and
// blends the CPU-rasterized text overlays in one small extra texture, then
// presents directly to the Wayland surface through an EGL window.
class GlRenderer {
public:
    GlRenderer(wl_display* display, wl_surface* surface, int buffer_w, int buffer_h);
    // Offscreen variant for tests and diagnostics: renders into an EGL pbuffer
    // instead of a Wayland surface. `max_texture_size` > 0 caps the level size
    // so the tiling path can be exercised on drivers with large limits.
    GlRenderer(int width, int height, int max_texture_size = 0);
    ~GlRenderer();
    GlRenderer(const GlRenderer&) = delete;
    GlRenderer& operator=(const GlRenderer&) = delete;

    bool ok() const { return mReady; }
    const std::string& error() const { return mError; }

    // Draw `f` (whose buf_w/buf_h may have changed since construction) and
    // swap. Returns false if the EGL surface/context failed; the caller falls
    // back to the shm path for this and subsequent frames.
    bool render(const Frame& f);

    // Offscreen only: read the last rendered pbuffer back as bottom-up RGBA
    // rows (the OpenGL framebuffer order).
    bool read_pixels(std::vector<uint8_t>* out);

    // The effective per-axis texture size cap after driver probing/override.
    int max_texture_size() const { return mMaxTex; }

private:
    struct Tile {
        GLuint id = 0;
        int x = 0, y = 0;       // inner image-space origin
        int w = 0, h = 0;       // inner dimensions
        int tex_w = 0, tex_h = 0; // uploaded dimensions (inner + border)
        float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
    };
    struct Texture {
        std::vector<Tile> tiles;
        int w = 0, h = 0;
    };

    bool init_gl();
    bool compile_shader(GLenum type, const char* src, GLuint* out);
    bool create_program();
    void cleanup();
    void delete_image_textures();
    void delete_texture(Texture& tex);
    bool image_textures_current(const Frame& f) const;
    bool sync_image_textures(const Frame& f);
    bool upload_tile(Tile* tile, const uint8_t* data, int w, int h);
    bool upload_texture(Texture* tex, const uint8_t* data, int w, int h);
    bool sync_overlay(const Frame& f);
    void draw_tiles(const Texture& tex, double origin_x, double origin_y, double step_x,
                    double step_y, int view_w, int view_h, int rotation);
    void draw_quad(float xl, float yt, float xr, float yb, float u_tl, float v_tl,
                   float u_bl, float v_bl, float u_tr, float v_tr, float u_br,
                   float v_br);

    wl_display* mWlDisplay = nullptr;
    wl_surface* mWlSurface = nullptr;
    wl_egl_window* mEglWindow = nullptr;
    EGLDisplay mDisplay = EGL_NO_DISPLAY;
    EGLConfig mConfig = nullptr;
    EGLContext mContext = EGL_NO_CONTEXT;
    EGLSurface mSurface = EGL_NO_SURFACE;
    int mWidth = 0, mHeight = 0;
    bool mOffscreen = false;
    int mMaxTexOverride = 0;
    bool mReady = false;
    std::string mError;

    GLuint mProgram = 0;
    GLint mPosLoc = -1;
    GLint mUvLoc = -1;
    GLint mTexLoc = -1;
    GLint mPremulLoc = -1;
    GLuint mPosBuf = 0;
    GLuint mUvBuf = 0;
    int mMaxTex = 0;

    // Level 0 is the straight-alpha full resolution image; levels 1.. are the
    // premultiplied CPU mips (matching the CPU renderer's level selection).
    // Levels larger than GL_MAX_TEXTURE_SIZE are split into bordered tiles.
    std::vector<Texture> mLevels;
    const Image* mCachedBase = nullptr;
    const uint8_t* mCachedBaseData = nullptr;
    int mCachedBaseW = 0, mCachedBaseH = 0;
    const std::vector<Image>* mCachedMips = nullptr;
    std::vector<const uint8_t*> mCachedMipData;

    Texture mOverlayTex;
    Image mOverlayImage;
    std::string mOverlayKey;
};

} // namespace aether

#endif // AETHER_GL
