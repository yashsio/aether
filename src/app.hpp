#pragma once

#include "image/codecs.hpp"
#include "image/image.hpp"
#include "image/loader.hpp"
#include "platform/events.hpp"
#include "render/render.hpp"
#include "text/text.hpp"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace aether {

// The viewer: state machine + input handling, ported 1:1 from the Qt
// ImageView. Owns nothing platform-specific - talks to Host/Events only.
class App : public Events {
public:
    explicit App(Host& host);
    ~App() override;

    // Decode `path` and display it. When rebuild_directory is true the
    // surrounding folder becomes the navigation list. Decoding runs on a
    // background worker; a cached image installs immediately.
    bool load_file(const std::string& path, bool rebuild_directory = true);
    // Open one path as a folder-navigation source, or several explicit files
    // as a fixed navigation list (first one displayed).
    bool load_files(const std::vector<std::string>& paths);

    // Show the keybind help overlay, for a window opened without an image.
    void show_help_overlay();

    // Build the current frame descriptor for a physical buffer size.
    Frame frame(int buf_w, int buf_h) const;
    // Compose one frame into `px` (ARGB8888, buf_w * buf_h).
    void compose(uint32_t* px, int buf_w, int buf_h);

    // Events interface
    void on_configure(int w, int h) override;
    void on_close() override;
    void on_pointer_motion(double x, double y, uint32_t time_ms) override;
    void on_pointer_press(uint32_t time_ms, double x, double y) override;
    void on_pointer_release(uint32_t time_ms) override;
    void on_scroll(bool ctrl, bool pixel, double dx, double dy) override;
    void on_key(Key key, unsigned mods) override;
    void on_paths_dropped(const std::vector<std::string>& paths) override;
    void on_pinch_begin(double focal_x, double focal_y) override;
    void on_pinch_update(double focal_x, double focal_y, double scale) override;
    void on_pinch_end() override;
    int64_t timer_ms() override;
    void on_timer() override;
    void on_wakeup() override;

    // For tests.
    double scale() const { return mScale; }
    double offset_x() const { return mOffX; }
    double offset_y() const { return mOffY; }
    bool fit_mode() const { return mFitMode; }
    const std::vector<std::string>& files() const { return mFiles; }
    bool has_pending_load() const;

private:
    // view math (ports of the Qt helpers)
    void fit_now();
    void reset_1to1();
    void toggle_fit();
    void center_image();
    void clamp_offsets();
    void zoom_to(double next);

    // actions
    void navigate(int offset);
    void delete_current();
    void rotate_right();
    void rotate_left();
    void save_rotation();
    void rebuild_display();
    void advance_animation();
    void update_title();
    void set_status(const std::string& msg);
    std::string meta_text() const;
    static std::string help_text();
    std::string current_path() const;
    std::string base_title() const;
    const Image& source_image() const;
    bool has_animation() const;
    void maybe_reraster_svg();

    // async decode / cache
    struct CacheEntry {
        std::shared_ptr<const LoadedImage> loaded;
        uint64_t bytes = 0;
        uint64_t use = 0;
    };
    struct DecodeTask {
        std::string path;
    };
    void install_loaded(const std::shared_ptr<const LoadedImage>& loaded,
                        const std::string& path);
    void handle_load_failure(const std::string& path, const std::string& err);
    void worker_loop();
    void schedule_prefetch(const std::string& path);

    Host& mHost;

    std::shared_ptr<const LoadedImage> mLoaded;
    std::string mLoadedPath; // path mLoaded was installed for
    // Premultiplied downsampled levels of the source image (below full res).
    // Rotation is applied by the renderers, not baked into these mips.
    std::vector<Image> mMips;
    Image mSvgSharp; // higher-resolution SVG raster for the current zoom
    double mSvgRasterScale = 1.0;
    bool mSvgRerastering = false;
    Image mAnimFrame; // current streamed frame after frame 0
    bool mAnimFailed = false;
    size_t mAnimIndex = 0;
    int64_t mAnimNextMs = -1;
    std::vector<std::string> mFiles;
    int mCurrent = -1;
    int mRotation = 0; // degrees, clockwise

    double mScale = 1.0;
    double mOffX = 0.0, mOffY = 0.0;
    bool mFitMode = false;
    bool mDragging = false;
    bool mShowMeta = false;
    bool mShowHelp = false;

    double mLastX = 0, mLastY = 0;
    double mLastClickX = 0, mLastClickY = 0;
    uint32_t mLastClickMs = 0;
    bool mHaveClick = false;

    // Touchpad pinch: image point under the initial focal position, kept
    // fixed on screen while the gesture scales around it.
    bool mPinchActive = false;
    bool mPinchAnchored = false;
    double mPinchBaseScale = 1.0;
    double mPinchImgX = 0, mPinchImgY = 0;

    std::string mStatus;
    int64_t mStatusDeadlineMs = -1; // steady clock ms since epoch-ish

    Font mFont;

    // Background decoding + LRU cache. Lock order: only mAsyncMutex; host
    // wakeups happen after releasing it and never touch Wayland directly.
    mutable std::mutex mAsyncMutex;
    std::condition_variable mAsyncCv;
    std::vector<std::thread> mWorkers;
    std::deque<DecodeTask> mQueue;
    std::set<std::string> mQueuedPaths;
    std::set<std::string> mInFlightPaths;
    std::map<std::string, CacheEntry> mCache;
    uint64_t mCacheBytes = 0;
    uint64_t mUseClock = 0;
    std::string mPendingPath;
    std::string mFailedPath;
    std::string mFailedErr;
    bool mStop = false;

    static constexpr uint64_t kCacheBudget = 256ull * 1024 * 1024;
    static constexpr double MIN_SCALE = 0.005;
    static constexpr double MAX_SCALE = 64.0;
};

} // namespace aether
