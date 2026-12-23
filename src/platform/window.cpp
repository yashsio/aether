#include "platform/window.hpp"

#include "platform/connection.hpp"
#include "image/limits.hpp"
#include "platform/shm_pool.hpp"
#ifdef AETHER_GL
#include "platform/gl_renderer.hpp"
#endif
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "xdg-shell-protocol.h"

#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>

namespace aether {

namespace {
constexpr uint32_t kMaxScale120 = 32u * 120u;

int clamp_buffer_dimension(int logical, double scale) {
    if (logical <= 0 || !(scale > 0.0) || !std::isfinite(scale))
        return 1;
    const double exact = std::ceil(static_cast<double>(logical) * scale - 1e-6);
    if (!(exact > 1.0))
        return 1;
    if (exact >= static_cast<double>(limits::kMaxImageSide))
        return limits::kMaxImageSide;
    return static_cast<int>(exact);
}
} // namespace

Window::Window(Connection& conn, Events* events) : mConn(conn), mEvents(events) {
    mWakeFd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (!conn.compositor() || !conn.wm_base() || !conn.shm())
        return;

    mPool = new ShmPool(conn.shm());

    static const xdg_wm_base_listener wm_listener = {handle_wm_ping};
    xdg_wm_base_add_listener(conn.wm_base(), &wm_listener, this);

    mSurface = wl_compositor_create_surface(conn.compositor());
    if (!mSurface) {
        delete mPool;
        mPool = nullptr;
        return;
    }
    static const wl_surface_listener surface_listener = {
        handle_surface_enter,          handle_surface_leave,
        handle_surface_preferred_scale, handle_surface_preferred_transform,
    };
    wl_surface_add_listener(mSurface, &surface_listener, this);

    conn.set_output_removed_callback([this](wl_output* output) {
        if (mEnteredOutputs.erase(output) > 0)
            recompute_scale();
    });

    if (conn.fractional_scale_manager() && conn.viewporter()) {
        mFractionalScale = wp_fractional_scale_manager_v1_get_fractional_scale(
            conn.fractional_scale_manager(), mSurface);
        static const wp_fractional_scale_v1_listener fractional_listener = {
            handle_fractional_scale,
        };
        if (mFractionalScale) {
            wp_fractional_scale_v1_add_listener(mFractionalScale, &fractional_listener, this);
            mViewport = wp_viewporter_get_viewport(conn.viewporter(), mSurface);
            mFractional = mViewport != nullptr;
        }
    }

    mXdgSurface = xdg_wm_base_get_xdg_surface(conn.wm_base(), mSurface);
    static const xdg_surface_listener xdg_listener = {handle_xdg_surface_configure};
    xdg_surface_add_listener(mXdgSurface, &xdg_listener, this);

    mToplevel = xdg_surface_get_toplevel(mXdgSurface);
    static const xdg_toplevel_listener toplevel_listener = {
        handle_toplevel_configure,    handle_toplevel_close,
        handle_toplevel_configure_bounds, handle_toplevel_wm_capabilities,
    };
    xdg_toplevel_add_listener(mToplevel, &toplevel_listener, this);
    xdg_toplevel_set_app_id(mToplevel, "aether");
    xdg_toplevel_set_title(mToplevel, "aether");
    // Keep the window usable for at least the help overlay.
    xdg_toplevel_set_min_size(mToplevel, 320, 240);

    // Initial commit without a buffer to solicit the first configure event.
    wl_surface_commit(mSurface);
    flush();
}

Window::~Window() {
    mConn.set_output_removed_callback(nullptr);
#ifdef AETHER_GL
    mGl.reset();
#endif
    if (mViewport)
        wp_viewport_destroy(mViewport);
    if (mFractionalScale)
        wp_fractional_scale_v1_destroy(mFractionalScale);
    if (mFrameCallback)
        wl_callback_destroy(mFrameCallback);
    if (mWakeFd >= 0)
        ::close(mWakeFd);
    if (mPool)
        delete mPool;
    if (mToplevel)
        xdg_toplevel_destroy(mToplevel);
    if (mXdgSurface)
        xdg_surface_destroy(mXdgSurface);
    if (mSurface)
        wl_surface_destroy(mSurface);
}

void Window::wake() {
    if (mWakeFd >= 0) {
        const uint64_t one = 1;
        const ssize_t n = ::write(mWakeFd, &one, sizeof(one));
        (void)n;
    }
}

void Window::set_title(const std::string& title) {
    if (mToplevel)
        xdg_toplevel_set_title(mToplevel, title.c_str());
}

void Window::invalidate() {
    mDirty = true;
}

void Window::toggle_fullscreen() {
    if (!mToplevel)
        return;
    mFullscreen = !mFullscreen;
    if (mFullscreen)
        xdg_toplevel_set_fullscreen(mToplevel, nullptr);
    else
        xdg_toplevel_unset_fullscreen(mToplevel);
    flush();
}

bool Window::dispatch_pending() {
    return wl_display_dispatch_pending(mConn.display()) >= 0;
}

bool Window::flush() {
    return wl_display_flush(mConn.display()) >= 0 || errno == EAGAIN;
}

int Window::buffer_width() const {
    return clamp_buffer_dimension(mWidth, buffer_scale_exact());
}

int Window::buffer_height() const {
    return clamp_buffer_dimension(mHeight, buffer_scale_exact());
}

void Window::configure_surface_scale() {
    if (mFractional) {
        wl_surface_set_buffer_scale(mSurface, 1);
        wp_viewport_set_destination(mViewport, mWidth, mHeight);
    } else {
        wl_surface_set_buffer_scale(mSurface, mScale);
    }
}

bool Window::render(const Frame& frame) {
    if (!mConfigured || mWidth <= 0 || mHeight <= 0)
        return false;
    const int bw = buffer_width();
    const int bh = buffer_height();
    if (frame.buf_w != bw || frame.buf_h != bh)
        return false;

#ifdef AETHER_GL
    if (!mGlTried) {
        mGlTried = true;
        try {
            mGl = std::make_unique<GlRenderer>(mConn.display(), mSurface, bw, bh);
            if (!mGl->ok()) {
                std::fprintf(stderr, "aether: EGL/GLES2 unavailable (%s); using wl_shm\n",
                             mGl->error().c_str());
                mGl.reset();
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "aether: GLES2 initialization failed (%s); using wl_shm\n",
                         e.what());
            mGl.reset();
        } catch (...) {
            std::fprintf(stderr, "aether: GLES2 initialization failed; using wl_shm\n");
            mGl.reset();
        }
    }
    if (mGl) {
        configure_surface_scale();
        bool gl_ok = false;
        bool gl_threw = false;
        try {
            gl_ok = mGl->render(frame);
        } catch (const std::exception& e) {
            gl_threw = true;
            std::fprintf(stderr, "aether: GLES2 render failed (%s); falling back to wl_shm\n",
                         e.what());
        } catch (...) {
            gl_threw = true;
            std::fprintf(stderr, "aether: GLES2 render failed; falling back to wl_shm\n");
        }
        if (gl_ok)
            return true;
        if (!gl_threw)
            std::fprintf(stderr, "aether: GLES2 render failed (%s); falling back to wl_shm\n",
                         mGl->error().c_str());
        mGl.reset();
    }
#endif

    if (!mPool)
        return false;
    // Pace commits to the compositor's frame callbacks (one frame in flight)
    // so animation/input redraws never outrun the display refresh.
    if (!mFrameReady)
        return false;

    ShmPool::Slot* slot = mPool->acquire(bw, bh, [this]() -> bool {
        // Block until the compositor releases a buffer (or we die).
        if (wl_display_dispatch(mConn.display()) < 0) {
            mRunning = false;
            return false;
        }
        return true;
    });
    if (!slot)
        return false;

    try {
        render_frame(frame, slot->data);
    } catch (...) {
        slot->busy = false;
        return false;
    }

    configure_surface_scale();
    wl_surface_attach(mSurface, slot->buffer, 0, 0);
    if (mConn.compositor_version() >= 4)
        wl_surface_damage_buffer(mSurface, 0, 0, slot->w, slot->h);
    else
        wl_surface_damage(mSurface, 0, 0, mWidth, mHeight);
    static const wl_callback_listener frame_listener = {handle_frame_done};
    mFrameCallback = wl_surface_frame(mSurface);
    if (mFrameCallback) {
        mFrameReady = false;
        wl_callback_add_listener(mFrameCallback, &frame_listener, this);
    }
    wl_surface_commit(mSurface);
    flush();
    return true;
}

void Window::handle_frame_done(void* data, wl_callback* callback, uint32_t) {
    auto* self = static_cast<Window*>(data);
    wl_callback_destroy(callback);
    if (self->mFrameCallback == callback)
        self->mFrameCallback = nullptr;
    self->mFrameReady = true;
}

void Window::handle_wm_ping(void* data, xdg_wm_base* wm_base, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}

void Window::handle_xdg_surface_configure(void* data, xdg_surface* surface, uint32_t serial) {
    auto* self = static_cast<Window*>(data);
    xdg_surface_ack_configure(surface, serial);
    self->mConfigured = true;
    self->mDirty = true;
    // Every buffer pixel is opaque; tell the compositor so it can skip
    // blending for this surface.
    if (self->mWidth > 0 && self->mHeight > 0) {
        if (wl_region* region =
                wl_compositor_create_region(self->mConn.compositor())) {
            wl_region_add(region, 0, 0, self->mWidth, self->mHeight);
            wl_surface_set_opaque_region(self->mSurface, region);
            wl_region_destroy(region);
        }
    }
    if (self->mResizePending) {
        self->mResizePending = false;
        if (self->mEvents)
            self->mEvents->on_configure(self->mWidth, self->mHeight);
    }
}

void Window::handle_toplevel_configure(void* data, xdg_toplevel*, int32_t w, int32_t h,
                                       wl_array*) {
    auto* self = static_cast<Window*>(data);
    if (w <= 0 || h <= 0)
        return;
    if (w == self->mWidth && h == self->mHeight)
        return;
    self->mWidth = w;
    self->mHeight = h;
    self->mResizePending = true;
    self->mDirty = true;
}

void Window::handle_toplevel_close(void* data, xdg_toplevel*) {
    auto* self = static_cast<Window*>(data);
    self->mRunning = false;
    if (self->mEvents)
        self->mEvents->on_close();
}

void Window::handle_toplevel_configure_bounds(void*, xdg_toplevel*, int32_t, int32_t) {}
void Window::handle_toplevel_wm_capabilities(void*, xdg_toplevel*, wl_array*) {}

void Window::handle_surface_enter(void* data, wl_surface*, wl_output* output) {
    auto* self = static_cast<Window*>(data);
    self->mEnteredOutputs.insert(output);
    // Recompute on every enter: moving to a second output with a different
    // scale must update the buffer scale too.
    self->recompute_scale();
}

void Window::handle_surface_leave(void* data, wl_surface*, wl_output* output) {
    auto* self = static_cast<Window*>(data);
    self->mEnteredOutputs.erase(output);
    self->recompute_scale();
}

void Window::handle_surface_preferred_scale(void* data, wl_surface*, int32_t scale) {
    auto* self = static_cast<Window*>(data);
    scale = std::clamp(scale, 1, 32);
    if (scale != self->mScale) {
        self->mScale = scale;
        // The fractional-scale event is authoritative once it arrives; the
        // integer scale is only a fallback.
        if (!self->mFractional || !self->mHaveFracScale)
            self->mFracScale = static_cast<uint32_t>(scale) * 120;
        self->mDirty = true;
        if (self->mConfigured && self->mEvents)
            self->mEvents->on_configure(self->mWidth, self->mHeight);
    }
}

void Window::handle_surface_preferred_transform(void*, wl_surface*, uint32_t) {}

void Window::handle_fractional_scale(void* data, wp_fractional_scale_v1*,
                                     uint32_t scale_120ths) {
    auto* self = static_cast<Window*>(data);
    if (!self->mFractional || scale_120ths == 0)
        return;
    scale_120ths = std::min(scale_120ths, kMaxScale120);
    self->mHaveFracScale = true;
    if (scale_120ths == self->mFracScale)
        return;
    self->mFracScale = scale_120ths;
    self->mDirty = true;
    if (self->mConfigured && self->mEvents)
        self->mEvents->on_configure(self->mWidth, self->mHeight);
}

void Window::recompute_scale() {
    int scale = 1;
    for (wl_output* out : mEnteredOutputs)
        scale = std::max(scale, mConn.output_scale(out));
    if (scale != mScale) {
        mScale = scale;
        if (!mFractional || !mHaveFracScale)
            mFracScale = static_cast<uint32_t>(scale) * 120;
        mDirty = true;
        if (mConfigured && mEvents)
            mEvents->on_configure(mWidth, mHeight);
    }
}

} // namespace aether
