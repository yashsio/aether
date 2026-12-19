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
    ~GlRenderer();
    GlRenderer(const GlRenderer&) = delete;
    GlRenderer& operator=(const GlRenderer&) = delete;

    bool ok() const { return mReady; }
    const std::string& error() const { return mError; }

    // Draw `f` (whose buf_w/buf_h may have changed since construction) and
    // swap. Returns false if the EGL surface/context failed; the caller falls
    // back to the shm path for this and subsequent frames.
    bool render(const Frame& f);

private:
    struct TexLevel {
        GLuint id = 0;
        int w = 0, h = 0;
    };

    bool init_gl();
    bool compile_shader(GLenum type, const char* src, GLuint* out);
    bool create_program();
    void cleanup();
    void delete_image_textures();
    bool image_textures_current(const Frame& f) const;
    bool sync_image_textures(const Frame& f);
    bool upload_level(TexLevel* tex, const uint8_t* data, int w, int h);
    bool sync_overlay(const Frame& f);
    void draw_quad(float xl, float yt, float xr, float yb);

    wl_display* mWlDisplay = nullptr;
    wl_surface* mWlSurface = nullptr;
    wl_egl_window* mEglWindow = nullptr;
    EGLDisplay mDisplay = EGL_NO_DISPLAY;
    EGLConfig mConfig = nullptr;
    EGLContext mContext = EGL_NO_CONTEXT;
    EGLSurface mSurface = EGL_NO_SURFACE;
    int mWidth = 0, mHeight = 0;
    bool mReady = false;
    std::string mError;

    GLuint mProgram = 0;
    GLint mPosLoc = -1;
    GLint mUvLoc = -1;
    GLint mTexLoc = -1;
    GLint mPremulLoc = -1;
    GLuint mPosBuf = 0;
    GLuint mUvBuf = 0;

    // Level 0 is the straight-alpha full resolution image; levels 1.. are the
    // premultiplied CPU mips (matching the CPU renderer's level selection).
    std::vector<TexLevel> mLevels;
    const Image* mCachedBase = nullptr;
    const uint8_t* mCachedBaseData = nullptr;
    int mCachedBaseW = 0, mCachedBaseH = 0;
    const std::vector<Image>* mCachedMips = nullptr;
    std::vector<const uint8_t*> mCachedMipData;

    TexLevel mOverlayTex;
    Image mOverlayImage;
    std::string mOverlayKey;
};

} // namespace aether

#endif // AETHER_GL
