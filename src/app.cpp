#include "app.hpp"

#include "font_data.hpp" // generated from assets/font-subset.ttf
#include "image/directory.hpp"
#include "image/loader.hpp"
#include "image/ops.hpp"
#include "image/trash.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <limits>
#include <new>

namespace fs = std::filesystem;

namespace aether {

namespace {

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string filename_of(const std::string& path) {
    return fs::path(path).filename().string();
}

std::string absolute_normalized(const std::string& path) {
    std::error_code ec;
    const fs::path abs = fs::absolute(fs::path(path), ec).lexically_normal();
    return ec ? path : abs.string();
}

std::string lowercase_extension(const fs::path& path) {
    std::string ext = path.extension().string();
    if (!ext.empty())
        ext.erase(0, 1);
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

std::string modified_iso(const std::string& path) {
    std::error_code ec;
    const auto ft = fs::last_write_time(path, ec);
    if (ec)
        return "?";
    // file_time_type has its own clock in C++17; bridge via the current delta.
    const auto sys_tp = std::chrono::system_clock::now() + (ft - fs::file_time_type::clock::now());
    const std::time_t t = std::chrono::system_clock::to_time_t(sys_tp);
    std::tm tm{};
    localtime_r(&t, &tm);
    char buf[32];
    if (std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &tm) == 0)
        return "?";
    return buf;
}

} // namespace

App::App(Host& host) : mHost(host) {
    mFont.load(kFontData, sizeof(kFontData));
    mWorkers.reserve(2);
    try {
        for (int i = 0; i < 2; ++i)
            mWorkers.emplace_back([this] { worker_loop(); });
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(mAsyncMutex);
            mStop = true;
            mQueue.clear();
            mQueuedPaths.clear();
        }
        mAsyncCv.notify_all();
        for (std::thread& t : mWorkers) {
            if (t.joinable())
                t.join();
        }
        mWorkers.clear();
        throw;
    }
}

App::~App() {
    {
        std::lock_guard<std::mutex> lock(mAsyncMutex);
        mStop = true;
        mQueue.clear();
        mQueuedPaths.clear();
    }
    mAsyncCv.notify_all();
    for (std::thread& t : mWorkers) {
        if (t.joinable())
            t.join();
    }
}

// --- state helpers (ports of the Qt view math) -----------------------------

bool App::has_animation() const {
    return mLoaded && mLoaded->animated() && !mAnimFailed;
}

const Image& App::source_image() const {
    static const Image kEmpty;
    if (!mLoaded)
        return kEmpty;
    if (has_animation()) {
        if (!mAnimFrame.empty())
            return mAnimFrame;
        return mLoaded->still;
    }
    if (!mSvgSharp.empty())
        return mSvgSharp;
    return mLoaded->still;
}

void App::maybe_reraster_svg() {
    if (mSvgRerastering || !mLoaded || mLoaded->svg.empty())
        return;
    const double bs = mHost.buffer_scale_exact();
    if (!(bs > 0.0) || !(mScale > 0.0))
        return;
    const double desired = std::max(1.0, mScale * bs);
    if (desired <= mSvgRasterScale * 1.5)
        return;
    mSvgRerastering = true;
    try {
        Image sharp;
        std::string err;
        const bool ok = rasterize_svg(mLoaded->svg.data(), mLoaded->svg.size(), desired,
                                      &sharp, &err);
        if (!ok || sharp.empty()) {
            mSvgRasterScale = desired; // don't repeatedly retry on every tick
            mSvgRerastering = false;
            return;
        }
        const Image& cur = source_image();
        const uint64_t new_px = static_cast<uint64_t>(sharp.w) * sharp.h;
        const uint64_t old_px = static_cast<uint64_t>(cur.w) * cur.h;
        mSvgRasterScale = desired;
        if (new_px <= old_px) {
            mSvgRerastering = false;
            return; // already at the raster cap
        }
        mSvgSharp = std::move(sharp);
        rebuild_display();
        if (mFitMode)
            fit_now();
        else {
            clamp_offsets();
            mHost.invalidate();
        }
    } catch (...) {
        // Rasterization runs from input/configuration callbacks; never let an
        // allocation failure escape into the Wayland dispatch loop.
        mSvgRerastering = false;
        return;
    }
    mSvgRerastering = false;
}

void App::fit_now() {
    const Image& disp = source_image();
    if (disp.empty())
        return;
    int dw = 0, dh = 0;
    display_dimensions(disp.w, disp.h, mRotation / 90, &dw, &dh);
    const double sw = static_cast<double>(mHost.width()) / dw;
    const double sh = static_cast<double>(mHost.height()) / dh;
    mScale = std::min(sw, sh);
    center_image();
    mFitMode = true;
    maybe_reraster_svg();
    mHost.invalidate();
}

void App::reset_1to1() {
    mScale = 1.0;
    center_image();
    mFitMode = false;
    maybe_reraster_svg();
    mHost.invalidate();
}

void App::toggle_fit() {
    if (mFitMode)
        reset_1to1();
    else
        fit_now();
}

void App::center_image() {
    const Image& disp = source_image();
    if (disp.empty())
        return;
    int dw = 0, dh = 0;
    display_dimensions(disp.w, disp.h, mRotation / 90, &dw, &dh);
    mOffX = (mHost.width() - dw * mScale) / 2.0;
    mOffY = (mHost.height() - dh * mScale) / 2.0;
}

void App::clamp_offsets() {
    const Image& disp = source_image();
    if (disp.empty())
        return;
    int dw = 0, dh = 0;
    display_dimensions(disp.w, disp.h, mRotation / 90, &dw, &dh);
    const double sw = dw * mScale;
    const double sh = dh * mScale;
    // Image larger than the window: it must cover the viewport, so the
    // offset (top-left corner) ranges over [size - scaled, 0].
    // Image smaller than the window: it must stay fully visible, so the
    // offset ranges over [0, size - scaled] (which centers when equal).
    const double lo_x = std::min(0.0, mHost.width() - sw);
    const double hi_x = std::max(0.0, mHost.width() - sw);
    const double lo_y = std::min(0.0, mHost.height() - sh);
    const double hi_y = std::max(0.0, mHost.height() - sh);
    mOffX = std::clamp(mOffX, lo_x, hi_x);
    mOffY = std::clamp(mOffY, lo_y, hi_y);
}

void App::zoom_to(double next) {
    const Image& disp = source_image();
    if (disp.empty())
        return;
    next = std::clamp(next, MIN_SCALE, MAX_SCALE);
    // Anchor on the image's own center so the subject stays put on screen
    // while zooming from keybinds / the wheel, regardless of prior panning.
    // If the image fits after the zoom it is centered exactly; if it
    // overflows, clamp_offsets keeps the centered position within bounds.
    int dw = 0, dh = 0;
    display_dimensions(disp.w, disp.h, mRotation / 90, &dw, &dh);
    const double img_cx = dw / 2.0;
    const double img_cy = dh / 2.0;
    const double cx = mHost.width() / 2.0;
    const double cy = mHost.height() / 2.0;
    mOffX = cx - img_cx * next;
    mOffY = cy - img_cy * next;
    mScale = next;
    clamp_offsets();
    mFitMode = false;
    maybe_reraster_svg();
    mHost.invalidate();
}

// --- file operations -------------------------------------------------------

std::string App::current_path() const {
    if (mFiles.empty() || mCurrent < 0 || mCurrent >= static_cast<int>(mFiles.size()))
        return {};
    return mFiles[mCurrent];
}

std::string App::base_title() const {
    std::string title = "aether";
    const std::string path = current_path();
    if (!path.empty()) {
        title = filename_of(path) + " - aether";
        if (mFiles.size() > 1)
            title += " (" + std::to_string(mCurrent + 1) + "/" + std::to_string(mFiles.size()) +
                     ")";
    }
    return title;
}

void App::update_title() {
    mHost.set_title(base_title());
}

void App::set_status(const std::string& msg) {
    mStatus = msg;
    mStatusDeadlineMs = now_ms() + 4000;
    mHost.invalidate();
}

int64_t App::timer_ms() {
    int64_t timer = -1;
    if (!mStatus.empty())
        timer = std::max<int64_t>(0, mStatusDeadlineMs - now_ms());
    if (has_animation()) {
        const int64_t anim = std::max<int64_t>(0, mAnimNextMs - now_ms());
        timer = timer < 0 ? anim : std::min(timer, anim);
    }
    return timer;
}

void App::on_timer() {
    const int64_t now = now_ms();
    bool invalidate = false;

    if (!mStatus.empty() && now >= mStatusDeadlineMs) {
        mStatus.clear();
        invalidate = true;
    }

    if (has_animation() && now >= mAnimNextMs) {
        advance_animation();
        invalidate = true;
    }

    if (invalidate)
        mHost.invalidate();
}

void App::advance_animation() {
    if (!has_animation())
        return;

    AnimationFrame f;
    std::string err;
    if (!mLoaded->anim->next(&f, &err)) {
        if (!err.empty()) {
            mAnimNextMs = -1;
            mAnimFailed = true;
            set_status("Animation decode failed: " + err);
            return;
        }
        // End of the stream: rewind and decode frame 0 again. `still` holds
        // the first frame only until the first wrap, so keep the decoded copy.
        if (!mLoaded->anim->restart() || !mLoaded->anim->next(&f, &err) ||
            f.img.empty()) {
            mAnimNextMs = -1;
            mAnimFailed = true;
            set_status("Animation decode failed" + (err.empty() ? "" : ": " + err));
            return;
        }
    }
    const int frames = mLoaded->anim->frame_count();
    mAnimIndex = frames > 0 ? (mAnimIndex + 1) % static_cast<size_t>(frames)
                           : mAnimIndex + 1;
    mAnimFrame = std::move(f.img);
    mAnimNextMs = now_ms() + f.delay_ms;
    rebuild_display();
    // Fit may change if a frame has different size; re-fit in fit mode.
    if (mFitMode)
        fit_now();
    else
        clamp_offsets();
}

void App::rebuild_display() {
    mMips.clear();
    const Image& src = source_image();
    if (src.empty())
        return;
    mMips = build_mip_levels(src);
}

bool App::load_file(const std::string& path, bool rebuild_directory) {
    std::string abs = absolute_normalized(path);
    if (rebuild_directory) {
        mFiles = image_files_in(path);
        const auto it = std::find(mFiles.begin(), mFiles.end(), abs);
        std::error_code ec;
        if (it != mFiles.end()) {
            mCurrent = static_cast<int>(it - mFiles.begin());
        } else if (fs::is_directory(path, ec) && !mFiles.empty()) {
            // A directory argument opens its first image.
            mCurrent = 0;
            abs = mFiles.front();
        } else {
            mCurrent = -1;
        }
        mRotation = 0;
        if (mFiles.empty()) {
            set_status("No images in \"" + path + "\"");
            mHost.invalidate();
            return false;
        }
    }

    std::shared_ptr<const LoadedImage> hit;
    {
        std::lock_guard<std::mutex> lock(mAsyncMutex);
        auto found = mCache.find(abs);
        if (found != mCache.end()) {
            found->second.use = ++mUseClock;
            hit = found->second.loaded;
            mPendingPath.clear();
            mFailedPath.clear();
            mFailedErr.clear();
        } else {
            mPendingPath = abs;
            mFailedPath.clear();
            mFailedErr.clear();
            // Drop all queued decodes except this request: the user has
            // moved on, and decoding skipped images (or prefetches) would
            // only delay the one they are waiting for. In-flight work cannot
            // be cancelled and still lands in the cache.
            std::deque<DecodeTask> kept;
            for (DecodeTask& t : mQueue) {
                if (t.path == abs)
                    kept.push_back(std::move(t));
                else
                    mQueuedPaths.erase(t.path);
            }
            mQueue = std::move(kept);
            if (!mQueuedPaths.count(abs) && !mInFlightPaths.count(abs)) {
                mQueue.push_front({abs});
                mQueuedPaths.insert(abs);
            }
        }
    }

    if (hit) {
        install_loaded(hit, abs);
        return true;
    }
    mAsyncCv.notify_all();
    update_title();
    return true;
}

bool App::load_files(const std::vector<std::string>& paths) {
    if (paths.empty())
        return false;
    if (paths.size() == 1)
        return load_file(paths.front(), true);
    mFiles.clear();
    mFiles.reserve(paths.size());
    for (const std::string& p : paths)
        mFiles.push_back(absolute_normalized(p));
    mCurrent = 0;
    mRotation = 0;
    return load_file(mFiles.front(), false);
}

void App::show_help_overlay() {
    mShowHelp = true;
    mHost.invalidate();
}

void App::install_loaded(const std::shared_ptr<const LoadedImage>& loaded,
                         const std::string& path) {
    if (!loaded)
        return;
    mLoaded = loaded;
    mLoadedPath = path;
    mAnimIndex = 0;
    mAnimFrame = Image{};
    mAnimFailed = false;
    mSvgSharp = Image{};
    mSvgRasterScale = 1.0;
    if (has_animation())
        mAnimNextMs = now_ms() + mLoaded->anim_delay_ms;
    else
        mAnimNextMs = -1;
    mRotation = 0;
    rebuild_display();
    fit_now();
    update_title();
    mHost.invalidate();

    if (mFiles.size() > 1 && mCurrent >= 0 && mCurrent < static_cast<int>(mFiles.size())) {
        const int n = static_cast<int>(mFiles.size());
        schedule_prefetch(mFiles[(mCurrent + 1) % n]);
        schedule_prefetch(mFiles[(mCurrent + n - 1) % n]);
    }
}

void App::handle_load_failure(const std::string& path, const std::string& err) {
    mLoaded.reset();
    mLoadedPath.clear();
    mSvgSharp = Image{};
    mSvgRasterScale = 1.0;
    mMips.clear();
    mAnimFrame = Image{};
    mAnimFailed = false;
    mAnimIndex = 0;
    mAnimNextMs = -1;
    mRotation = 0;
    mHost.set_title("aether");
    set_status("Failed to load \"" + filename_of(path) + "\"" +
               (err.empty() ? "" : ": " + err));
    mHost.invalidate();
}

void App::schedule_prefetch(const std::string& path) {
    if (path.empty())
        return;
    std::lock_guard<std::mutex> lock(mAsyncMutex);
    if (mStop || mCache.count(path) || mQueuedPaths.count(path) ||
        mInFlightPaths.count(path))
        return;
    if (mQueue.size() >= 4)
        return;
    mQueue.push_back({path});
    mQueuedPaths.insert(path);
    mAsyncCv.notify_one();
}

void App::worker_loop() {
    for (;;) {
        DecodeTask task;
        {
            std::unique_lock<std::mutex> lock(mAsyncMutex);
            mAsyncCv.wait(lock, [this] { return mStop || !mQueue.empty(); });
            if (mStop)
                return;
            task = std::move(mQueue.front());
            mQueue.pop_front();
            mQueuedPaths.erase(task.path);
            mInFlightPaths.insert(task.path);

            // A concurrent worker may have just finished this file.
            auto cached = mCache.find(task.path);
            if (cached != mCache.end()) {
                cached->second.use = ++mUseClock;
                mInFlightPaths.erase(task.path);
                const bool wake = task.path == mPendingPath;
                lock.unlock();
                if (wake)
                    mHost.wake();
                continue;
            }
        }

        auto loaded = std::make_shared<LoadedImage>();
        std::string err;
        bool ok = false;
        try {
            ok = load_image_file(task.path, loaded.get(), &err);
        } catch (const std::bad_alloc&) {
            err = "not enough memory to decode image";
        } catch (...) {
            err = "decode failed";
        }

        bool wake = false;
        {
            std::lock_guard<std::mutex> lock(mAsyncMutex);
            mInFlightPaths.erase(task.path);
            if (ok) {
                auto existing = mCache.find(task.path);
                if (existing == mCache.end()) {
                    const uint64_t size = static_cast<uint64_t>(loaded->bytes());
                    mCache.emplace(task.path, CacheEntry{loaded, size, ++mUseClock});
                    mCacheBytes += size;
                    while (mCacheBytes > kCacheBudget && mCache.size() > 1) {
                        auto victim = mCache.end();
                        uint64_t oldest = std::numeric_limits<uint64_t>::max();
                        for (auto it = mCache.begin(); it != mCache.end(); ++it) {
                            if (it->first == task.path)
                                continue;
                            if (it->second.use < oldest) {
                                oldest = it->second.use;
                                victim = it;
                            }
                        }
                        if (victim == mCache.end())
                            break;
                        mCacheBytes -= victim->second.bytes;
                        mCache.erase(victim);
                    }
                } else {
                    existing->second.use = ++mUseClock;
                }
            }
            if (task.path == mPendingPath) {
                if (ok) {
                    wake = true;
                } else {
                    mFailedPath = task.path;
                    mFailedErr = err;
                    wake = true;
                }
            }
        }
        if (wake)
            mHost.wake();
    }
}

void App::on_wakeup() {
    std::shared_ptr<const LoadedImage> loaded;
    std::string loaded_path;
    std::string failed_path, failed_err;
    {
        std::lock_guard<std::mutex> lock(mAsyncMutex);
        if (mPendingPath.empty())
            return;
        auto it = mCache.find(mPendingPath);
        if (it != mCache.end()) {
            loaded = it->second.loaded;
            loaded_path = mPendingPath;
            it->second.use = ++mUseClock;
            mPendingPath.clear();
            mFailedPath.clear();
            mFailedErr.clear();
        } else if (mFailedPath == mPendingPath) {
            failed_path = mPendingPath;
            failed_err = mFailedErr;
            mPendingPath.clear();
            mFailedPath.clear();
            mFailedErr.clear();
        } else {
            return; // still decoding
        }
    }
    if (loaded)
        install_loaded(loaded, loaded_path);
    else
        handle_load_failure(failed_path, failed_err);
}

bool App::has_pending_load() const {
    std::lock_guard<std::mutex> lock(mAsyncMutex);
    return !mPendingPath.empty();
}

void App::navigate(int offset) {
    if (mFiles.empty() || mCurrent < 0)
        return;
    const int n = static_cast<int>(mFiles.size());
    int next = (mCurrent + offset) % n;
    if (next < 0)
        next = n - 1;
    mCurrent = next;
    load_file(mFiles[mCurrent], false);
}

void App::delete_current() {
    const std::string path = current_path();
    if (path.empty())
        return;
    const std::string name = filename_of(path);

    std::string terr;
    if (!move_to_trash(path, &terr)) {
        set_status("Failed to delete \"" + name + "\": " + terr);
        return;
    }
    set_status("Moved \"" + name + "\" to Trash");
    {
        const std::string abs = absolute_normalized(path);
        std::lock_guard<std::mutex> lock(mAsyncMutex);
        auto it = mCache.find(abs);
        if (it != mCache.end()) {
            mCacheBytes -= it->second.bytes;
            mCache.erase(it);
        }
        if (mPendingPath == abs) {
            mPendingPath.clear();
            mFailedPath.clear();
            mFailedErr.clear();
        }
    }

    mFiles.erase(mFiles.begin() + mCurrent);
    if (mFiles.empty()) {
        mMips.clear();
        mLoaded.reset();
        mLoadedPath.clear();
        mSvgSharp = Image{};
        mSvgRasterScale = 1.0;
        mAnimFrame = Image{};
        mAnimFailed = false;
        mAnimIndex = 0;
        mAnimNextMs = -1;
        mCurrent = -1;
        mRotation = 0;
        mHost.set_title("aether");
        mHost.invalidate();
        return;
    }
    if (mCurrent >= static_cast<int>(mFiles.size()))
        mCurrent = static_cast<int>(mFiles.size()) - 1;
    load_file(mFiles[mCurrent], false);
}

void App::rotate_right() {
    mRotation = (mRotation + 90) % 360;
    if (mFitMode)
        fit_now();
    else
        clamp_offsets();
    mHost.invalidate();
}

void App::rotate_left() {
    mRotation = (mRotation + 270) % 360;
    if (mFitMode)
        fit_now();
    else
        clamp_offsets();
    mHost.invalidate();
}

void App::save_rotation() {
    try {
        const std::string path = current_path();
        if (path.empty() || mRotation == 0)
            return;
        if (!mLoaded || mLoadedPath != path) {
            // Navigation is still decoding the requested image; its rotation
            // state is not available yet.
            set_status("Image is still loading");
            return;
        }

        std::vector<uint8_t> bytes;
        std::string err;
        Image original;
        if (!read_file(path, &bytes, &err) ||
            !decode_image(bytes.data(), bytes.size(), &original, &err) || original.empty()) {
            set_status("Failed to save rotated image");
            return;
        }
        Image rotated = rotate_quarters(original, mRotation / 90);

        // SVG is vector and has no encoder; never overwrite it with raster bytes.
        // Animated images and multi-page TIFFs would lose every frame but the
        // first, so save a rotated PNG next to them instead of replacing them.
        const fs::path source(path);
        const std::string ext = lowercase_extension(source);
        bool preserve_original = false;
        {
            std::unique_ptr<AnimationSource> probe;
            std::string probe_err;
            try {
                if (open_animation_source(bytes.data(), bytes.size(), &probe, &probe_err) &&
                    probe && probe->frame_count() != 1)
                    preserve_original = true;
            } catch (...) {
                // If probing fails unexpectedly, preserve the original rather
                // than risk overwriting an animation with one rotated frame.
                preserve_original = true;
            }
        }
        if (!preserve_original && (ext == "tif" || ext == "tiff") &&
            tiff_page_count(bytes.data(), bytes.size()) != 1)
            preserve_original = true;
        if (ext == "svg" || preserve_original) {
            const fs::path sibling =
                source.parent_path() / (source.stem().string() + ".rotated.png");
            if (save_image(sibling.string(), rotated, &err))
                set_status("Saved rotation to " + sibling.filename().string());
            else
                set_status("Failed to save rotated image: " + err);
            return;
        }

        if (save_image(path, rotated, &err)) {
            mRotation = 0;
            {
                const std::string abs = absolute_normalized(path);
                std::lock_guard<std::mutex> lock(mAsyncMutex);
                auto it = mCache.find(abs);
                if (it != mCache.end()) {
                    mCacheBytes -= it->second.bytes;
                    mCache.erase(it);
                }
            }
            load_file(path, false);
        } else {
            set_status("Failed to save rotated image: " + err);
        }
    } catch (const std::bad_alloc&) {
        set_status("Failed to save rotated image: not enough memory");
    } catch (const std::length_error&) {
        set_status("Failed to save rotated image: image is too large");
    } catch (const std::exception& e) {
        set_status(std::string("Failed to save rotated image: ") + e.what());
    } catch (...) {
        set_status("Failed to save rotated image");
    }
}

// --- events ----------------------------------------------------------------

void App::on_configure(int, int) {
    if (mFitMode)
        fit_now();
    else {
        clamp_offsets();
        maybe_reraster_svg();
    }
    mHost.invalidate();
}

void App::on_close() {
    mHost.quit();
}

void App::on_pointer_motion(double x, double y, uint32_t) {
    if (!mDragging)
        return;
    mOffX += x - mLastX;
    mOffY += y - mLastY;
    mLastX = x;
    mLastY = y;
    clamp_offsets();
    mFitMode = false;
    mHost.invalidate();
}

void App::on_pointer_press(uint32_t time_ms, double x, double y) {
    const double dx = x - mLastClickX;
    const double dy = y - mLastClickY;
    const bool nearby = dx * dx + dy * dy <= 6.0 * 6.0;
    if (mHaveClick && time_ms - mLastClickMs < 400 && nearby) {
        toggle_fit();
        mHaveClick = false;
    } else {
        mLastClickMs = time_ms;
        mLastClickX = x;
        mLastClickY = y;
        mHaveClick = true;
    }
    mDragging = true;
    mLastX = x;
    mLastY = y;
}

void App::on_pointer_release(uint32_t) {
    mDragging = false;
}

void App::on_scroll(bool ctrl, bool pixel, double dx, double dy) {
    if (source_image().empty())
        return;
    if (ctrl) {
        const double dominant = std::fabs(dy) >= std::fabs(dx) ? dy : dx;
        const double exponent = std::clamp(dominant / 120.0, -2.0, 2.0);
        zoom_to(mScale * std::pow(2.0, 0.5 * exponent));
        return;
    }
    if (pixel) {
        mOffX -= dx;
        mOffY -= dy;
        clamp_offsets();
        mFitMode = false;
        mHost.invalidate();
        return;
    }
    // Mouse wheel, 120 units per detent.
    const double dominant = std::fabs(dy) >= std::fabs(dx) ? dy : dx;
    if (dominant == 0.0)
        return;
    zoom_to(mScale * std::pow(2.0, 0.5 * dominant / 120.0));
}

void App::on_key(Key key, unsigned mods) {
    if (mods & MOD_CTRL) {
        switch (key) {
        case Key::M:
            mShowMeta = !mShowMeta;
            mHost.invalidate();
            return;
        case Key::R:
            rotate_right();
            return;
        case Key::L:
            rotate_left();
            return;
        case Key::S:
            save_rotation();
            return;
        default:
            break;
        }
    }
    switch (key) {
    case Key::HelpToggle:
        mShowHelp = !mShowHelp;
        mHost.invalidate();
        break;
    case Key::F:
        toggle_fit();
        break;
    case Key::Zero:
    case Key::One:
        reset_1to1();
        break;
    case Key::ZoomIn:
        zoom_to(mScale * std::sqrt(2.0));
        break;
    case Key::ZoomOut:
        zoom_to(mScale / std::sqrt(2.0));
        break;
    case Key::Right:
    case Key::Down:
    case Key::Space:
    case Key::PageDown:
        navigate(1);
        break;
    case Key::Left:
    case Key::Up:
    case Key::PageUp:
        navigate(-1);
        break;
    case Key::Q:
        mHost.quit();
        break;
    case Key::F11:
        mHost.toggle_fullscreen();
        break;
    case Key::Delete:
    case Key::Backspace:
        delete_current();
        break;
    case Key::M:
        mShowMeta = !mShowMeta;
        mHost.invalidate();
        break;
    case Key::Escape:
        if (mShowHelp) {
            mShowHelp = false;
            mHost.invalidate();
        } else {
            mHost.quit();
        }
        break;
    default:
        break;
    }
}

void App::on_paths_dropped(const std::vector<std::string>& paths) {
    if (paths.empty())
        return;
    if (load_files(paths)) {
        mShowHelp = false;
        mHost.invalidate();
    }
}

void App::on_pinch_begin(double, double) {
    if (source_image().empty())
        return;
    // The begin event carries no focal position. Defer anchoring to the
    // first update, which does carry the absolute gesture center.
    mPinchActive = true;
    mPinchAnchored = false;
}

void App::on_pinch_update(double focal_x, double focal_y, double scale) {
    if (!mPinchActive || source_image().empty())
        return;
    if (!mPinchAnchored) {
        // Anchor the image point under the first reported focal position.
        mPinchBaseScale = mScale;
        mPinchImgX = (focal_x - mOffX) / mScale;
        mPinchImgY = (focal_y - mOffY) / mScale;
        mPinchAnchored = true;
    }
    const double next = std::clamp(mPinchBaseScale * scale, MIN_SCALE, MAX_SCALE);
    mOffX = focal_x - mPinchImgX * next;
    mOffY = focal_y - mPinchImgY * next;
    mScale = next;
    clamp_offsets();
    mFitMode = false;
    maybe_reraster_svg();
    mHost.invalidate();
}

void App::on_pinch_end() {
    mPinchActive = false;
    mPinchAnchored = false;
    maybe_reraster_svg();
}

// --- text overlays ---------------------------------------------------------

std::string App::help_text() {
    std::string t;
    t += "Keys:\n";
    t += "  F / Double-click: Toggle fit/1:1\n";
    t += "  0/1: Reset to 1:1\n";
    t += "  +/-: Zoom\n";
    t += "  Arrows / Space / PgUp / PgDn: Navigate (wraps)\n";
    t += "  F11: Toggle fullscreen\n";
    t += "  Q: Quit\n";
    t += "  Delete/Backspace: Delete current image\n";
    t += "  Ctrl+M / M: Toggle metadata\n";
    t += "  Ctrl+R: Rotate right (90\u00b0)\n";
    t += "  Ctrl+L: Rotate left (90\u00b0)\n";
    t += "  Ctrl+S: Save rotation to disk\n";
    t += "  ? / /: Toggle this help\n";
    t += "  Esc: Close / hide help\n";
    t += "  Drop files: Open image";
    return t;
}

std::string App::meta_text() const {
    const std::string path = current_path();
    if (path.empty())
        return {};

    std::string text;
    text += "File: " + filename_of(path) + "\n";
    text += "Path: " + absolute_normalized(path) + "\n";
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (!ec)
        text += "Size: " + std::to_string(size) + " bytes\n";
    const Image& src = source_image();
    if (!src.empty())
        text += "Resolution: " + std::to_string(src.w) + " x " + std::to_string(src.h) + "\n";
    text += "Modified: " + modified_iso(path) + "\n";
    return text;
}

Frame App::frame(int buf_w, int buf_h) const {
    Frame f;
    const Image& disp = source_image();
    f.base = disp.empty() ? nullptr : &disp;
    f.mips = mMips.empty() ? nullptr : &mMips;
    f.rotation = mRotation / 90;
    f.font = &mFont;
    f.log_w = mHost.width();
    f.log_h = mHost.height();
    f.buf_scale = mHost.buffer_scale_exact();
    f.buf_w = buf_w;
    f.buf_h = buf_h;
    f.scale = mScale;
    f.offx = mOffX;
    f.offy = mOffY;
    if (mShowMeta)
        f.meta = meta_text();
    if (mShowHelp)
        f.help = help_text();
    f.status = mStatus;
    return f;
}

void App::compose(uint32_t* px, int buf_w, int buf_h) {
    const Frame f = frame(buf_w, buf_h);
    render_frame(f, px);
}

} // namespace aether
