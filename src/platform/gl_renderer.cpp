#include "platform/gl_renderer.hpp"

#ifdef AETHER_GL

#include <wayland-egl.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>
#include <stdexcept>

namespace aether {

namespace {

const char* kVertexShader =
    "attribute vec2 a_pos;\n"
    "attribute vec2 a_uv;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "    gl_Position = vec4(a_pos, 0.0, 1.0);\n"
    "    v_uv = a_uv;\n"
    "}\n";

// Output is always premultiplied so the blend state is GL_ONE /
// GL_ONE_MINUS_SRC_ALPHA for both straight image/overlay inputs and mips.
const char* kFragmentShader =
    "precision mediump float;\n"
    "uniform sampler2D u_tex;\n"
    "uniform float u_premul;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "    vec4 c = texture2D(u_tex, v_uv);\n"
    "    if (u_premul > 0.5) {\n"
    "        gl_FragColor = c;\n"
    "    } else {\n"
    "        gl_FragColor = vec4(c.rgb * c.a, c.a);\n"
    "    }\n"
    "}\n";

} // namespace

GlRenderer::GlRenderer(wl_display* display, wl_surface* surface, int buffer_w,
                       int buffer_h)
    : mWlDisplay(display), mWlSurface(surface) {
    if (!mWlDisplay || !mWlSurface || buffer_w <= 0 || buffer_h <= 0) {
        mError = "no Wayland surface";
        return;
    }

    // Prefer the Wayland platform explicitly; older libglvnd may only expose
    // the EXT entry point.
    auto getPlatform = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
        eglGetProcAddress("eglGetPlatformDisplayEXT"));
    if (getPlatform)
        mDisplay = getPlatform(EGL_PLATFORM_WAYLAND_KHR, mWlDisplay, nullptr);
    else
        mDisplay = eglGetDisplay(reinterpret_cast<EGLNativeDisplayType>(mWlDisplay));
    if (mDisplay == EGL_NO_DISPLAY) {
        mError = "eglGetDisplay failed";
        return;
    }

    EGLint major = 0, minor = 0;
    if (!eglInitialize(mDisplay, &major, &minor)) {
        mError = "eglInitialize failed";
        mDisplay = EGL_NO_DISPLAY;
        return;
    }
    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
        mError = "EGL OpenGL ES API unavailable";
        cleanup();
        return;
    }

    const EGLint config_attrs[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE,
    };
    EGLint configs = 0;
    if (!eglChooseConfig(mDisplay, config_attrs, &mConfig, 1, &configs) ||
        configs < 1) {
        const EGLint fallback_attrs[] = {
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
            EGL_NONE,
        };
        if (!eglChooseConfig(mDisplay, fallback_attrs, &mConfig, 1, &configs) ||
            configs < 1) {
            mError = "no EGL window config with GLES2";
            cleanup();
            return;
        }
    }

    const EGLint context_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    mContext = eglCreateContext(mDisplay, mConfig, EGL_NO_CONTEXT, context_attrs);
    if (mContext == EGL_NO_CONTEXT) {
        mError = "eglCreateContext failed";
        cleanup();
        return;
    }

    mEglWindow = wl_egl_window_create(mWlSurface, buffer_w, buffer_h);
    if (!mEglWindow) {
        mError = "wl_egl_window_create failed";
        cleanup();
        return;
    }
    mWidth = buffer_w;
    mHeight = buffer_h;
    mSurface = eglCreateWindowSurface(
        mDisplay, mConfig, reinterpret_cast<EGLNativeWindowType>(mEglWindow), nullptr);
    if (mSurface == EGL_NO_SURFACE) {
        mError = "eglCreateWindowSurface failed";
        cleanup();
        return;
    }
    if (!eglMakeCurrent(mDisplay, mSurface, mSurface, mContext)) {
        mError = "eglMakeCurrent failed";
        cleanup();
        return;
    }
    eglSwapInterval(mDisplay, 1);

    if (!init_gl()) {
        cleanup();
        return;
    }
    mReady = true;
}

// Offscreen/testing path: an EGL pbuffer instead of a Wayland window.
GlRenderer::GlRenderer(int width, int height, int max_texture_size)
    : mOffscreen(true), mMaxTexOverride(max_texture_size) {
    if (width <= 0 || height <= 0) {
        mError = "invalid offscreen size";
        return;
    }

    // Prefer the surfaceless platform so no display server is needed; fall
    // back to whatever EGL_DEFAULT_DISPLAY resolves to.
#ifdef EGL_PLATFORM_SURFACELESS_MESA
    auto getPlatform = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
        eglGetProcAddress("eglGetPlatformDisplayEXT"));
    if (getPlatform)
        mDisplay = getPlatform(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
#endif
    if (mDisplay == EGL_NO_DISPLAY)
        mDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (mDisplay == EGL_NO_DISPLAY) {
        mError = "eglGetDisplay failed";
        return;
    }

    EGLint major = 0, minor = 0;
    if (!eglInitialize(mDisplay, &major, &minor)) {
        mError = "eglInitialize failed";
        mDisplay = EGL_NO_DISPLAY;
        return;
    }
    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
        mError = "EGL OpenGL ES API unavailable";
        cleanup();
        return;
    }

    const EGLint config_attrs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_NONE,
    };
    EGLint configs = 0;
    if (!eglChooseConfig(mDisplay, config_attrs, &mConfig, 1, &configs) ||
        configs < 1) {
        const EGLint fallback_attrs[] = {
            EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
            EGL_NONE,
        };
        if (!eglChooseConfig(mDisplay, fallback_attrs, &mConfig, 1, &configs) ||
            configs < 1) {
            mError = "no EGL pbuffer config with GLES2";
            cleanup();
            return;
        }
    }

    const EGLint context_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    mContext = eglCreateContext(mDisplay, mConfig, EGL_NO_CONTEXT, context_attrs);
    if (mContext == EGL_NO_CONTEXT) {
        mError = "eglCreateContext failed";
        cleanup();
        return;
    }

    const EGLint pbuffer_attrs[] = {EGL_WIDTH, width, EGL_HEIGHT, height, EGL_NONE};
    mSurface = eglCreatePbufferSurface(mDisplay, mConfig, pbuffer_attrs);
    if (mSurface == EGL_NO_SURFACE) {
        mError = "eglCreatePbufferSurface failed";
        cleanup();
        return;
    }
    if (!eglMakeCurrent(mDisplay, mSurface, mSurface, mContext)) {
        mError = "eglMakeCurrent failed";
        cleanup();
        return;
    }
    mWidth = width;
    mHeight = height;

    if (!init_gl()) {
        cleanup();
        return;
    }
    mReady = true;
}

GlRenderer::~GlRenderer() {
    cleanup();
}

void GlRenderer::cleanup() {
    if (mDisplay != EGL_NO_DISPLAY && mContext != EGL_NO_CONTEXT &&
        eglGetCurrentContext() == mContext) {
        delete_image_textures();
        delete_texture(mOverlayTex);
        if (mProgram) {
            glDeleteProgram(mProgram);
            mProgram = 0;
        }
        if (mPosBuf) {
            glDeleteBuffers(1, &mPosBuf);
            mPosBuf = 0;
        }
        if (mUvBuf) {
            glDeleteBuffers(1, &mUvBuf);
            mUvBuf = 0;
        }
        eglMakeCurrent(mDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    if (mDisplay != EGL_NO_DISPLAY) {
        if (mSurface != EGL_NO_SURFACE)
            eglDestroySurface(mDisplay, mSurface);
        if (mContext != EGL_NO_CONTEXT)
            eglDestroyContext(mDisplay, mContext);
        eglTerminate(mDisplay);
    }
    mSurface = EGL_NO_SURFACE;
    mContext = EGL_NO_CONTEXT;
    mDisplay = EGL_NO_DISPLAY;
    if (mEglWindow) {
        wl_egl_window_destroy(mEglWindow);
        mEglWindow = nullptr;
    }
    mReady = false;
    mOverlayKey.clear();
}

bool GlRenderer::compile_shader(GLenum type, const char* src, GLuint* out) {
    const GLuint shader = glCreateShader(type);
    if (!shader) {
        mError = "glCreateShader failed";
        return false;
    }
    glShaderSource(shader, 1, &src, nullptr);
    glCompileShader(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        glGetShaderInfoLog(shader, sizeof(log) - 1, nullptr, log);
        mError = std::string("shader compile failed: ") + log;
        glDeleteShader(shader);
        return false;
    }
    *out = shader;
    return true;
}

bool GlRenderer::create_program() {
    GLuint vs = 0, fs = 0;
    if (!compile_shader(GL_VERTEX_SHADER, kVertexShader, &vs))
        return false;
    if (!compile_shader(GL_FRAGMENT_SHADER, kFragmentShader, &fs)) {
        glDeleteShader(vs);
        return false;
    }
    mProgram = glCreateProgram();
    if (!mProgram) {
        glDeleteShader(vs);
        glDeleteShader(fs);
        mError = "glCreateProgram failed";
        return false;
    }
    glAttachShader(mProgram, vs);
    glAttachShader(mProgram, fs);
    glLinkProgram(mProgram);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = GL_FALSE;
    glGetProgramiv(mProgram, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512] = {};
        glGetProgramInfoLog(mProgram, sizeof(log) - 1, nullptr, log);
        mError = std::string("program link failed: ") + log;
        glDeleteProgram(mProgram);
        mProgram = 0;
        return false;
    }
    mPosLoc = glGetAttribLocation(mProgram, "a_pos");
    mUvLoc = glGetAttribLocation(mProgram, "a_uv");
    mTexLoc = glGetUniformLocation(mProgram, "u_tex");
    mPremulLoc = glGetUniformLocation(mProgram, "u_premul");
    if (mPosLoc < 0 || mUvLoc < 0 || mTexLoc < 0 || mPremulLoc < 0) {
        mError = "shader interface mismatch";
        return false;
    }
    return true;
}

bool GlRenderer::init_gl() {
    if (!create_program())
        return false;

    // Two tiny vertex buffers for the reused unit quad. Using VBOs avoids
    // relying on client-memory vertex arrays on stricter GLES2 drivers.
    static const GLfloat pos[8] = {-1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f, -1.0f};
    static const GLfloat uv[8] = {0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f, 1.0f};
    glGenBuffers(1, &mPosBuf);
    glGenBuffers(1, &mUvBuf);
    if (!mPosBuf || !mUvBuf) {
        mError = "glGenBuffers failed";
        return false;
    }
    glBindBuffer(GL_ARRAY_BUFFER, mPosBuf);
    glBufferData(GL_ARRAY_BUFFER, sizeof(pos), pos, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, mUvBuf);
    glBufferData(GL_ARRAY_BUFFER, sizeof(uv), uv, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glUseProgram(mProgram);
    glUniform1i(mTexLoc, 0);

    GLint max_tex = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);
    while (glGetError() != GL_NO_ERROR) {
    }
    // GLES2 guarantees at least 64; keep a tiny floor so bordered tiling
    // always has at least a 1x1 inner tile. The offscreen constructor can cap
    // this further to exercise the tiling path on drivers with large limits.
    mMaxTex = std::max(3, static_cast<int>(max_tex));
    if (mMaxTexOverride > 0)
        mMaxTex = std::min(mMaxTex, std::max(3, mMaxTexOverride));
    return true;
}

void GlRenderer::delete_texture(Texture& tex) {
    for (Tile& t : tex.tiles)
        if (t.id)
            glDeleteTextures(1, &t.id);
    tex.tiles.clear();
    tex.w = tex.h = 0;
}

void GlRenderer::delete_image_textures() {
    for (Texture& t : mLevels)
        delete_texture(t);
    mLevels.clear();
    mCachedBase = nullptr;
    mCachedBaseData = nullptr;
    mCachedBaseW = mCachedBaseH = 0;
    mCachedMips = nullptr;
    mCachedMipData.clear();
}

bool GlRenderer::upload_tile(Tile* tile, const uint8_t* data, int w, int h) {
    if (!tile || !data || w <= 0 || h <= 0)
        return false;
    if (!tile->id)
        glGenTextures(1, &tile->id);
    if (!tile->id)
        return false;
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tile->id);
    while (glGetError() != GL_NO_ERROR) {
    }
    if (tile->tex_w == w && tile->tex_h == h) {
        // Same storage (e.g. the next animation frame): replace the texels
        // instead of letting the driver reallocate the texture.
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, data);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    }
    if (glGetError() != GL_NO_ERROR) {
        glDeleteTextures(1, &tile->id);
        tile->id = 0;
        tile->tex_w = tile->tex_h = 0;
        return false;
    }
    tile->tex_w = w;
    tile->tex_h = h;
    return true;
}

bool GlRenderer::upload_texture(Texture* tex, const uint8_t* data, int w, int h) {
    if (!tex)
        return false;
    if (!data || w <= 0 || h <= 0) {
        delete_texture(*tex);
        return false;
    }

    // Reuse the existing texture storage when the size - and therefore the
    // tile layout - is unchanged. Animation frames only change the texels.
    const bool reuse = tex->w == w && tex->h == h && !tex->tiles.empty();
    if (!reuse)
        delete_texture(*tex);
    tex->w = w;
    tex->h = h;

    // Fast path: a single ordinary texture when the level fits the driver.
    if (w <= mMaxTex && h <= mMaxTex) {
        if (reuse) {
            if (!upload_tile(&tex->tiles.front(), data, w, h)) {
                delete_texture(*tex);
                return false;
            }
            return true;
        }
        Tile t;
        t.id = 0;
        t.x = 0;
        t.y = 0;
        t.w = w;
        t.h = h;
        t.u0 = 0.0f;
        t.v0 = 0.0f;
        t.u1 = 1.0f;
        t.v1 = 1.0f;
        if (!upload_tile(&t, data, w, h)) {
            delete_texture(*tex);
            return false;
        }
        try {
            tex->tiles.push_back(t);
        } catch (...) {
            if (t.id)
                glDeleteTextures(1, &t.id);
            delete_texture(*tex);
            return false;
        }
        return true;
    }

    // Large levels are split into tiles with a one-pixel duplicated border.
    // The border makes GL_LINEAR sampling at tile seams equal to sampling the
    // untiled image, avoiding visible seams at any zoom or mip level.
    constexpr int kTileChunk = 2048;
    const int inner_cap = std::max(1, std::min(mMaxTex - 2, kTileChunk));
    const size_t tiles_x = (static_cast<size_t>(w) + inner_cap - 1) / inner_cap;
    const size_t tiles_y = (static_cast<size_t>(h) + inner_cap - 1) / inner_cap;
    const size_t tile_count = tiles_x * tiles_y;
    if (reuse && tex->tiles.size() != tile_count) {
        delete_texture(*tex);
        return false;
    }
    try {
        if (!reuse)
            tex->tiles.reserve(tile_count);
        std::vector<uint8_t> buf;
        size_t ti = 0;
        for (int ty = 0; ty < h; ty += inner_cap) {
            const int th = std::min(inner_cap, h - ty);
            for (int tx = 0; tx < w; tx += inner_cap) {
                const int tw = std::min(inner_cap, w - tx);
                const int tex_w = tw + 2;
                const int tex_h = th + 2;
                const size_t row_bytes = static_cast<size_t>(tex_w) * 4;
                buf.resize(row_bytes * static_cast<size_t>(tex_h));
                const int sx_left = std::max(0, tx - 1);
                const int sx_right = std::min(w - 1, tx + tw);
                for (int row = 0; row < tex_h; ++row) {
                    const int sy = std::clamp(ty + row - 1, 0, h - 1);
                    const uint8_t* src =
                        data + static_cast<size_t>(sy) * static_cast<size_t>(w) * 4;
                    uint8_t* dst = buf.data() + static_cast<size_t>(row) * row_bytes;
                    std::memcpy(dst, src + static_cast<size_t>(sx_left) * 4, 4);
                    std::memcpy(dst + 4,
                                src + static_cast<size_t>(tx) * 4,
                                static_cast<size_t>(tw) * 4);
                    std::memcpy(dst + 4 + static_cast<size_t>(tw) * 4,
                                src + static_cast<size_t>(sx_right) * 4, 4);
                }
                Tile t;
                if (reuse) {
                    if (ti >= tex->tiles.size()) {
                        delete_texture(*tex);
                        return false;
                    }
                    t = tex->tiles[ti];
                } else {
                    t.id = 0;
                    t.x = tx;
                    t.y = ty;
                    t.w = tw;
                    t.h = th;
                    t.u0 = 1.0f / static_cast<float>(tex_w);
                    t.v0 = 1.0f / static_cast<float>(tex_h);
                    t.u1 = static_cast<float>(tw + 1) / static_cast<float>(tex_w);
                    t.v1 = static_cast<float>(th + 1) / static_cast<float>(tex_h);
                }
                if (!upload_tile(&t, buf.data(), tex_w, tex_h)) {
                    delete_texture(*tex);
                    return false;
                }
                if (reuse)
                    tex->tiles[ti] = t;
                else
                    tex->tiles.push_back(t);
                ++ti;
            }
        }
    } catch (const std::bad_alloc&) {
        delete_texture(*tex);
        return false;
    } catch (const std::length_error&) {
        delete_texture(*tex);
        return false;
    } catch (...) {
        delete_texture(*tex);
        return false;
    }
    return true;
}

bool GlRenderer::image_textures_current(const Frame& f) const {
    const size_t mip_count = f.mips ? f.mips->size() : 0;
    if (mCachedBase != f.base || mCachedMips != f.mips || mCachedMipData.size() != mip_count)
        return false;
    if (!f.base)
        return true;
    if (mCachedBaseData != f.base->px.data() || mCachedBaseW != f.base->w ||
        mCachedBaseH != f.base->h)
        return false;
    for (size_t i = 0; i < mip_count; ++i)
        if (mCachedMipData[i] != (*f.mips)[i].px.data())
            return false;
    return true;
}

bool GlRenderer::sync_image_textures(const Frame& f) {
    if (image_textures_current(f))
        return true;
    if (!f.base || f.base->empty()) {
        delete_image_textures();
        return true;
    }
    // Upload the CPU-generated premultiplied mip chain instead of calling
    // glGenerateMipmap: GLES2 restricts mipmapped textures to power-of-two
    // dimensions, and filtering straight-alpha level 0 on the GPU would leave
    // dark fringes on transparent edges. Sharing the CPU chain keeps the GPU
    // and CPU renderers pixel-compatible and supports arbitrary image sizes.
    const size_t mip_count = f.mips ? f.mips->size() : 0;
    const size_t level_count = mip_count + 1;
    try {
        // Build the next cache vector before touching textures so an
        // allocation failure cannot leave uploaded textures half-tracked.
        std::vector<const uint8_t*> next_mip_data;
        next_mip_data.reserve(mip_count);
        for (size_t i = 0; i < mip_count; ++i)
            next_mip_data.push_back((*f.mips)[i].px.data());

        // Keep textures from the previous image/frame where possible;
        // upload_texture replaces storage only when dimensions change and
        // uses glTexSubImage2D for same-size animation frames.
        while (mLevels.size() > level_count) {
            delete_texture(mLevels.back());
            mLevels.pop_back();
        }
        mLevels.resize(level_count);
        if (!upload_texture(&mLevels[0], f.base->px.data(), f.base->w, f.base->h)) {
            delete_image_textures();
            mError = "image texture upload failed";
            return false;
        }
        for (size_t i = 0; i < mip_count; ++i) {
            const Image& mip = (*f.mips)[i];
            if (!upload_texture(&mLevels[i + 1], mip.px.data(), mip.w, mip.h)) {
                delete_image_textures();
                mError = "mip texture upload failed";
                return false;
            }
        }
        mCachedBase = f.base;
        mCachedBaseData = f.base->px.data();
        mCachedBaseW = f.base->w;
        mCachedBaseH = f.base->h;
        mCachedMips = f.mips;
        mCachedMipData = std::move(next_mip_data);
        return true;
    } catch (const std::bad_alloc&) {
        delete_image_textures();
        mError = "not enough memory for image textures";
        return false;
    } catch (...) {
        delete_image_textures();
        mError = "image texture upload failed";
        return false;
    }
}

void GlRenderer::draw_quad(float xl, float yt, float xr, float yb, float u_tl,
                           float v_tl, float u_bl, float v_bl, float u_tr, float v_tr,
                           float u_br, float v_br) {
    // Quad spans [xl,xr] x [yb,yt] in NDC (yt top); vertex order is
    // top-left, bottom-left, top-right, bottom-right with matching UVs.
    const GLfloat pos[8] = {xl, yt, xl, yb, xr, yt, xr, yb};
    const GLfloat uv[8] = {u_tl, v_tl, u_bl, v_bl, u_tr, v_tr, u_br, v_br};
    glBindBuffer(GL_ARRAY_BUFFER, mPosBuf);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(pos), pos);
    glBindBuffer(GL_ARRAY_BUFFER, mUvBuf);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(uv), uv);
    glEnableVertexAttribArray(static_cast<GLuint>(mPosLoc));
    glEnableVertexAttribArray(static_cast<GLuint>(mUvLoc));
    glBindBuffer(GL_ARRAY_BUFFER, mPosBuf);
    glVertexAttribPointer(static_cast<GLuint>(mPosLoc), 2, GL_FLOAT, GL_FALSE, 0,
                          nullptr);
    glBindBuffer(GL_ARRAY_BUFFER, mUvBuf);
    glVertexAttribPointer(static_cast<GLuint>(mUvLoc), 2, GL_FLOAT, GL_FALSE, 0,
                          nullptr);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisableVertexAttribArray(static_cast<GLuint>(mPosLoc));
    glDisableVertexAttribArray(static_cast<GLuint>(mUvLoc));
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}

void GlRenderer::draw_tiles(const Texture& tex, double origin_x, double origin_y,
                            double step_x, double step_y, int view_w, int view_h,
                            int rotation) {
    if (tex.tiles.empty() || tex.w <= 0 || tex.h <= 0 || view_w <= 0 || view_h <= 0)
        return;
    const int rot = normalized_rotation(rotation);
    const double inv_w = 2.0 / static_cast<double>(view_w);
    const double inv_h = 2.0 / static_cast<double>(view_h);
    const double H = static_cast<double>(tex.h);
    const double W = static_cast<double>(tex.w);
    for (const Tile& t : tex.tiles) {
        const double tx = static_cast<double>(t.x);
        const double ty = static_cast<double>(t.y);
        const double tw = static_cast<double>(t.w);
        const double th = static_cast<double>(t.h);
        // dx/dw are in source-x units, dy/dh in source-y units. A quarter
        // turn swaps which destination step applies to each source axis.
        double dx = tx, dy = ty, dw = tw, dh = th;
        double xstep = step_x, ystep = step_y;
        float u_tl, v_tl, u_bl, v_bl, u_tr, v_tr, u_br, v_br;
        switch (rot) {
        case 1: // 90 CW: (sx, sy) -> (H - sy, sx)
            dx = H - (ty + th);
            dy = tx;
            dw = th;
            dh = tw;
            xstep = step_y;
            ystep = step_x;
            u_tl = t.u0; v_tl = t.v1;
            u_bl = t.u1; v_bl = t.v1;
            u_tr = t.u0; v_tr = t.v0;
            u_br = t.u1; v_br = t.v0;
            break;
        case 2: // 180: (sx, sy) -> (W - sx, H - sy)
            dx = W - (tx + tw);
            dy = H - (ty + th);
            u_tl = t.u1; v_tl = t.v1;
            u_bl = t.u1; v_bl = t.v0;
            u_tr = t.u0; v_tr = t.v1;
            u_br = t.u0; v_br = t.v0;
            break;
        case 3: // 270 CW: (sx, sy) -> (sy, W - sx)
            dx = ty;
            dy = W - (tx + tw);
            dw = th;
            dh = tw;
            xstep = step_y;
            ystep = step_x;
            u_tl = t.u1; v_tl = t.v0;
            u_bl = t.u0; v_bl = t.v0;
            u_tr = t.u1; v_tr = t.v1;
            u_br = t.u0; v_br = t.v1;
            break;
        default:
            u_tl = t.u0; v_tl = t.v0;
            u_bl = t.u0; v_bl = t.v1;
            u_tr = t.u1; v_tr = t.v0;
            u_br = t.u1; v_br = t.v1;
            break;
        }
        const double x0 = origin_x + dx * xstep;
        const double x1 = origin_x + (dx + dw) * xstep;
        const double y0 = origin_y + dy * ystep;
        const double y1 = origin_y + (dy + dh) * ystep;
        if (x1 <= 0.0 || x0 >= static_cast<double>(view_w) || y1 <= 0.0 ||
            y0 >= static_cast<double>(view_h))
            continue;
        const float xl = static_cast<float>(x0 * inv_w - 1.0);
        const float xr = static_cast<float>(x1 * inv_w - 1.0);
        const float yt = static_cast<float>(1.0 - y0 * inv_h);
        const float yb = static_cast<float>(1.0 - y1 * inv_h);
        glBindTexture(GL_TEXTURE_2D, t.id);
        draw_quad(xl, yt, xr, yb, u_tl, v_tl, u_bl, v_bl, u_tr, v_tr, u_br, v_br);
    }
}

bool GlRenderer::sync_overlay(const Frame& f) {
    try {
        const int w = f.buf_w, h = f.buf_h;
        std::string key;
        key.reserve(f.meta.size() + f.help.size() + f.status.size() + 32);
        key.append(f.meta);
        key.push_back('\0');
        key.append(f.help);
        key.push_back('\0');
        key.append(f.status);
        key.push_back('\0');
        const double bs = f.buf_scale;
        key.append(reinterpret_cast<const char*>(&bs), sizeof(bs));
        key.append(reinterpret_cast<const char*>(&w), sizeof(w));
        key.append(reinterpret_cast<const char*>(&h), sizeof(h));
        if (mOverlayKey == key && !mOverlayTex.tiles.empty() && mOverlayTex.w == w &&
            mOverlayTex.h == h)
            return true;

        if (mOverlayImage.w != w || mOverlayImage.h != h)
            mOverlayImage = Image::create(w, h);
        render_overlays_rgba(f, &mOverlayImage);
        if (!upload_texture(&mOverlayTex, mOverlayImage.px.data(), w, h)) {
            mOverlayKey.clear();
            mError = "overlay texture upload failed";
            return false;
        }
        mOverlayKey = std::move(key);
        return true;
    } catch (const std::bad_alloc&) {
        mOverlayKey.clear();
        mError = "not enough memory for overlay";
        return false;
    } catch (...) {
        mOverlayKey.clear();
        mError = "overlay render failed";
        return false;
    }
}

bool GlRenderer::render(const Frame& f) {
    if (!mReady || f.buf_w <= 0 || f.buf_h <= 0)
        return false;
    if (mOffscreen) {
        if (f.buf_w > mWidth || f.buf_h > mHeight)
            return false;
    } else if (f.buf_w != mWidth || f.buf_h != mHeight) {
        wl_egl_window_resize(mEglWindow, f.buf_w, f.buf_h, 0, 0);
        mWidth = f.buf_w;
        mHeight = f.buf_h;
    }
    if (!eglMakeCurrent(mDisplay, mSurface, mSurface, mContext)) {
        mError = "eglMakeCurrent failed during render";
        return false;
    }

    glViewport(0, 0, f.buf_w, f.buf_h);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(mProgram);

    const bool have_image = f.base && !f.base->empty();
    if (have_image) {
        if (!sync_image_textures(f))
            return false;
        const int max_level = f.mips ? static_cast<int>(f.mips->size()) : 0;
        const int idx =
            std::min(mip_level_for_scale(f.scale * f.buf_scale, max_level),
                     static_cast<int>(mLevels.size()) - 1);
        const Texture& tex = mLevels[static_cast<size_t>(idx)];

        const double s = f.buf_scale;
        const double tx = f.offx * s;
        const double ty = f.offy * s;
        const double step_x = f.scale * s;
        const double step_y = f.scale * s;
        if (step_x > 0.0 && step_y > 0.0) {
            // Tile coordinates are in selected-level pixels, so scale the
            // destination step by how many base pixels one level pixel spans
            // (mip levels are not exactly half the base size at odd edges).
            const double lvl_x =
                tex.w > 0 ? static_cast<double>(f.base->w) / tex.w : 1.0;
            const double lvl_y =
                tex.h > 0 ? static_cast<double>(f.base->h) / tex.h : 1.0;
            glActiveTexture(GL_TEXTURE0);
            glUniform1f(mPremulLoc, idx > 0 ? 1.0f : 0.0f);
            draw_tiles(tex, tx, ty, step_x * lvl_x, step_y * lvl_y, f.buf_w,
                       f.buf_h, f.rotation);
        }
    }

    if (!f.meta.empty() || !f.help.empty() || !f.status.empty()) {
        if (!sync_overlay(f))
            return false;
        glActiveTexture(GL_TEXTURE0);
        glUniform1f(mPremulLoc, 0.0f);
        draw_tiles(mOverlayTex, 0.0, 0.0, 1.0, 1.0, f.buf_w, f.buf_h, 0);
    }

    if (!mOffscreen) {
        if (eglSwapBuffers(mDisplay, mSurface) != EGL_TRUE) {
            mError = "eglSwapBuffers failed";
            return false;
        }
    }
    return true;
}

bool GlRenderer::read_pixels(std::vector<uint8_t>* out) {
    if (!mOffscreen || !out || mWidth <= 0 || mHeight <= 0)
        return false;
    if (!eglMakeCurrent(mDisplay, mSurface, mSurface, mContext)) {
        mError = "eglMakeCurrent failed during readback";
        return false;
    }
    try {
        out->resize(static_cast<size_t>(mWidth) * static_cast<size_t>(mHeight) * 4);
    } catch (const std::bad_alloc&) {
        return false;
    } catch (const std::length_error&) {
        return false;
    } catch (...) {
        return false;
    }
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    while (glGetError() != GL_NO_ERROR) {
    }
    glReadPixels(0, 0, mWidth, mHeight, GL_RGBA, GL_UNSIGNED_BYTE, out->data());
    return glGetError() == GL_NO_ERROR;
}

} // namespace aether

#endif // AETHER_GL
