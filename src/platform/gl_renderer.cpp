#include "platform/gl_renderer.hpp"

#ifdef AETHER_GL

#include <wayland-egl.h>

#include <algorithm>
#include <cmath>
#include <cstring>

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

GlRenderer::~GlRenderer() {
    cleanup();
}

void GlRenderer::cleanup() {
    if (mDisplay != EGL_NO_DISPLAY && mContext != EGL_NO_CONTEXT &&
        eglGetCurrentContext() == mContext) {
        delete_image_textures();
        if (mOverlayTex.id) {
            glDeleteTextures(1, &mOverlayTex.id);
            mOverlayTex = {};
        }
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
    return true;
}

void GlRenderer::delete_image_textures() {
    for (TexLevel& t : mLevels)
        if (t.id)
            glDeleteTextures(1, &t.id);
    mLevels.clear();
    mCachedBase = nullptr;
    mCachedBaseData = nullptr;
    mCachedBaseW = mCachedBaseH = 0;
    mCachedMips = nullptr;
    mCachedMipData.clear();
}

bool GlRenderer::upload_level(TexLevel* tex, const uint8_t* data, int w, int h) {
    if (!tex || !data || w <= 0 || h <= 0)
        return false;
    if (!tex->id)
        glGenTextures(1, &tex->id);
    if (!tex->id)
        return false;
    glBindTexture(GL_TEXTURE_2D, tex->id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    while (glGetError() != GL_NO_ERROR) {
    }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    if (glGetError() != GL_NO_ERROR) {
        glDeleteTextures(1, &tex->id);
        tex->id = 0;
        return false;
    }
    tex->w = w;
    tex->h = h;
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
    delete_image_textures();
    if (!f.base || f.base->empty())
        return true;
    const size_t mip_count = f.mips ? f.mips->size() : 0;
    mLevels.resize(mip_count + 1);
    if (!upload_level(&mLevels[0], f.base->px.data(), f.base->w, f.base->h)) {
        delete_image_textures();
        mError = "image texture upload failed";
        return false;
    }
    for (size_t i = 0; i < mip_count; ++i) {
        const Image& mip = (*f.mips)[i];
        if (!upload_level(&mLevels[i + 1], mip.px.data(), mip.w, mip.h)) {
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
    mCachedMipData.reserve(mip_count);
    for (size_t i = 0; i < mip_count; ++i)
        mCachedMipData.push_back((*f.mips)[i].px.data());
    return true;
}

void GlRenderer::draw_quad(float xl, float yt, float xr, float yb) {
    // Quad spans [xl,xr] x [yb,yt] in NDC (yt top); the static vertex order
    // is top-left, bottom-left, top-right, bottom-right with matching UVs.
    const GLfloat pos[8] = {xl, yt, xl, yb, xr, yt, xr, yb};
    glBindBuffer(GL_ARRAY_BUFFER, mPosBuf);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(pos), pos);
    glBindBuffer(GL_ARRAY_BUFFER, mUvBuf);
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

bool GlRenderer::sync_overlay(const Frame& f) {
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
    if (mOverlayKey == key && mOverlayTex.id && mOverlayTex.w == w &&
        mOverlayTex.h == h)
        return true;

    if (mOverlayImage.w != w || mOverlayImage.h != h)
        mOverlayImage = Image::create(w, h);
    render_overlays_rgba(f, &mOverlayImage);
    if (!upload_level(&mOverlayTex, mOverlayImage.px.data(), w, h)) {
        mError = "overlay texture upload failed";
        return false;
    }
    mOverlayKey = std::move(key);
    return true;
}

bool GlRenderer::render(const Frame& f) {
    if (!mReady || f.buf_w <= 0 || f.buf_h <= 0)
        return false;
    if (f.buf_w != mWidth || f.buf_h != mHeight) {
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
        const double eff = f.scale * f.buf_scale;
        int idx = 0;
        if (eff < 1.0 && eff > 0.0)
            idx = static_cast<int>(std::ceil(-std::log2(eff) - 1e-9));
        const int max_level = f.mips ? static_cast<int>(f.mips->size()) : 0;
        idx = std::clamp(idx, 0, std::min(max_level, static_cast<int>(mLevels.size()) - 1));
        const TexLevel& tex = mLevels[static_cast<size_t>(idx)];

        const double s = f.buf_scale;
        const double tx = f.offx * s;
        const double ty = f.offy * s;
        const double tw = f.base->w * f.scale * s;
        const double th = f.base->h * f.scale * s;
        if (tw > 0.0 && th > 0.0) {
            const float xl = static_cast<float>(tx / f.buf_w * 2.0 - 1.0);
            const float xr = static_cast<float>((tx + tw) / f.buf_w * 2.0 - 1.0);
            const float yt = static_cast<float>(1.0 - ty / f.buf_h * 2.0);
            const float yb = static_cast<float>(1.0 - (ty + th) / f.buf_h * 2.0);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, tex.id);
            glUniform1f(mPremulLoc, idx > 0 ? 1.0f : 0.0f);
            draw_quad(xl, yt, xr, yb);
        }
    }

    if (!f.meta.empty() || !f.help.empty() || !f.status.empty()) {
        if (!sync_overlay(f))
            return false;
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, mOverlayTex.id);
        glUniform1f(mPremulLoc, 0.0f);
        draw_quad(-1.0f, 1.0f, 1.0f, -1.0f);
    }

    if (eglSwapBuffers(mDisplay, mSurface) != EGL_TRUE) {
        mError = "eglSwapBuffers failed";
        return false;
    }
    return true;
}

} // namespace aether

#endif // AETHER_GL
