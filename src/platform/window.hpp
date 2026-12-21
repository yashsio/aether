#pragma once

#include "platform/connection.hpp"
#include "platform/events.hpp"
#include "render/render.hpp"
#include "xdg-shell-protocol.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string>

#include <wayland-client.h>

struct wp_fractional_scale_v1;
struct wp_viewport;

namespace aether {

class Connection;
#ifdef AETHER_GL
class GlRenderer;
#endif
class ShmPool;
// The xdg-shell toplevel window. Implements Host for the app.
class Window : public Host {
public:
    // `events` may be attached later via set_events() (App construction
    // needs the Window first) - no events dispatch before the main loop.
    Window(Connection& conn, Events* events = nullptr);
    ~Window() override;
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    void set_events(Events* events) { mEvents = events; }

    bool ok() const { return mSurface != nullptr; }
    wl_surface* surface() const { return mSurface; }
    wl_display* display() const { return mConn.display(); }

    // Host interface
    void set_title(const std::string& title) override;
    void invalidate() override;
    void quit() override { mRunning = false; }
    void wake() override;
    void toggle_fullscreen() override;
    int wake_fd() const { return mWakeFd; }
    int width() const override { return mWidth; }
    int height() const override { return mHeight; }
    int buffer_scale() const override {
        return mFractional ? std::max(1, static_cast<int>((mFracScale + 60) / 120)) : mScale;
    }
    double buffer_scale_exact() const override {
        return mFractional ? mFracScale / 120.0 : static_cast<double>(mScale);
    }

    bool running() const { return mRunning; }
    bool dirty() const { return mDirty; }
    void clear_dirty() { mDirty = false; }
    bool configured() const { return mConfigured; }

    // Physical buffer dimensions for the current logical size/scale.
    int buffer_width() const;
    int buffer_height() const;

    // Render `frame` (which must match buffer_width()/buffer_height()) and
    // present it. Uses the optional EGL/GLES2 backend when built in and
    // available, otherwise the wl_shm CPU path.
    bool render(const Frame& frame);

    // wl_display event pumping helpers for the main loop.
    bool dispatch_pending(); // false on connection error
    bool flush();

private:
    static void handle_wm_ping(void* data, xdg_wm_base* wm_base, uint32_t serial);
    static void handle_xdg_surface_configure(void* data, xdg_surface* surface, uint32_t serial);
    static void handle_toplevel_configure(void* data, xdg_toplevel* toplevel, int32_t w,
                                          int32_t h, wl_array* states);
    static void handle_toplevel_close(void* data, xdg_toplevel* toplevel);
    static void handle_toplevel_configure_bounds(void* data, xdg_toplevel* toplevel, int32_t w,
                                                 int32_t h);
    static void handle_toplevel_wm_capabilities(void* data, xdg_toplevel* toplevel,
                                                wl_array* capabilities);
    static void handle_surface_enter(void* data, wl_surface* surface, wl_output* output);
    static void handle_surface_leave(void* data, wl_surface* surface, wl_output* output);
    static void handle_surface_preferred_scale(void* data, wl_surface* surface, int32_t scale);
    static void handle_surface_preferred_transform(void* data, wl_surface* surface,
                                                   uint32_t transform);
    static void handle_frame_done(void* data, wl_callback* callback, uint32_t time);
    static void handle_fractional_scale(void* data, wp_fractional_scale_v1* scale,
                                        uint32_t scale_120ths);

    void recompute_scale();
    void configure_surface_scale();

    Connection& mConn;
    Events* mEvents = nullptr;

    wl_surface* mSurface = nullptr;
    xdg_surface* mXdgSurface = nullptr;
    xdg_toplevel* mToplevel = nullptr;

    int mWidth = 1280;
    int mHeight = 800;
    int mScale = 1;
    bool mConfigured = false;
    bool mDirty = true;
    bool mRunning = true;
    bool mFullscreen = false;

    std::set<wl_output*> mEnteredOutputs;

    ShmPool* mPool = nullptr;
    wp_fractional_scale_v1* mFractionalScale = nullptr;
    wp_viewport* mViewport = nullptr;
    bool mFractional = false;
    uint32_t mFracScale = 120; // 120ths of a logical pixel
    bool mHaveFracScale = false; // a wp_fractional_scale value has arrived
    wl_callback* mFrameCallback = nullptr;
    bool mFrameReady = true; // no frame callback outstanding
    int mWakeFd = -1;
    bool mResizePending = false; // size changed since last commit
#ifdef AETHER_GL
    std::unique_ptr<GlRenderer> mGl;
    bool mGlTried = false;
#endif
};

} // namespace aether
