#include "app.hpp"
#include "image/ops.hpp"
#include "platform/events.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                     \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            ++g_failures;                                                               \
        }                                                                               \
    } while (0)

using namespace aether;

class FakeHost : public Host {
public:
    void set_title(const std::string& title) override { mTitle = title; }
    void invalidate() override { ++mInvalidations; }
    void quit() override { mQuit = true; }
    int width() const override { return mWidth; }
    int height() const override { return mHeight; }
    int buffer_scale() const override { return mBufferScale; }
    double buffer_scale_exact() const override { return mBufferScaleExact; }
    void toggle_fullscreen() override { ++mFullscreenToggles; }
    void wake() override {
        std::lock_guard<std::mutex> lock(mMutex);
        ++mWakeCount;
        mCv.notify_all();
    }

    bool wait_wakeup(uint64_t old_count, int timeout_ms) {
        std::unique_lock<std::mutex> lock(mMutex);
        return mCv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                            [&] { return mWakeCount != old_count; });
    }
    uint64_t wake_count() {
        std::lock_guard<std::mutex> lock(mMutex);
        return mWakeCount;
    }

    std::string mTitle = "aether";
    int mInvalidations = 0;
    bool mQuit = false;
    int mFullscreenToggles = 0;
    int mWidth = 800;
    int mHeight = 600;
    int mBufferScale = 1;
    double mBufferScaleExact = 1.0;

private:
    std::mutex mMutex;
    std::condition_variable mCv;
    uint64_t mWakeCount = 0;
};

bool wait_idle(App& app, FakeHost& host) {
    for (int i = 0; i < 500; ++i) {
        const uint64_t before = host.wake_count();
        app.on_wakeup();
        if (!app.has_pending_load())
            return true;
        host.wait_wakeup(before, 20);
    }
    return false;
}

void put(Image& img, int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    uint8_t* p = img.row(y) + x * 4;
    p[0] = r;
    p[1] = g;
    p[2] = b;
    p[3] = a;
}

Image solid(int w, int h, uint8_t r, uint8_t g, uint8_t b) {
    Image img = Image::create(w, h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            put(img, x, y, r, g, b, 255);
    return img;
}

std::string make_png(const char* name, const Image& img) {
    std::string err;
    CHECK(save_image(name, img, &err));
    return std::filesystem::absolute(name).string();
}

void test_async_load_and_compose() {
    FakeHost host;
    App app(host);
    const std::string path = make_png("aether_app_red.png", solid(8, 4, 255, 0, 0));

    CHECK(app.load_file(path));
    CHECK(app.has_pending_load());
    CHECK(wait_idle(app, host));
    CHECK(app.files().size() == 1);
    CHECK(host.mTitle.find("aether_app_red.png") != std::string::npos);
    CHECK(app.fit_mode());
    CHECK(app.scale() > 0.0);

    // Compose fills the window with the red image.
    std::vector<uint32_t> px(static_cast<size_t>(host.width()) * host.height(), 0);
    app.compose(px.data(), host.width(), host.height());
    bool saw_red = false;
    for (uint32_t p : px) {
        CHECK((p >> 24) == 0xFFu);
        if (p == 0xFFFF0000u)
            saw_red = true;
    }
    CHECK(saw_red);
    std::remove(path.c_str());

    // A missing file reports the failure, clears the image and resets title.
    CHECK(app.load_file("/definitely/not/aether_image.png", false));
    CHECK(wait_idle(app, host));
    CHECK(host.mTitle == "aether");
    std::vector<uint32_t> black(4, 0xDEADBEEFu);
    app.compose(black.data(), 2, 2);
    for (uint32_t p : black)
        CHECK(p == 0xFF000000u);
}

void test_navigation_keys_and_modifiers() {
    FakeHost host;
    App app(host);
    const std::string p1 = make_png("aether_app_nav1.png", solid(2, 2, 255, 0, 0));
    const std::string p2 = make_png("aether_app_nav2.png", solid(2, 2, 0, 255, 0));
    const std::string p3 = make_png("aether_app_nav3.png", solid(2, 2, 0, 0, 255));

    CHECK(app.load_files({p1, p2, p3}));
    CHECK(wait_idle(app, host));
    CHECK(app.files().size() == 3);
    CHECK(host.mTitle.find("nav1.png") != std::string::npos);

    app.on_key(Key::Space, 0);
    CHECK(wait_idle(app, host));
    CHECK(host.mTitle.find("nav2.png") != std::string::npos);
    app.on_key(Key::PageDown, 0);
    CHECK(wait_idle(app, host));
    CHECK(host.mTitle.find("nav3.png") != std::string::npos);
    app.on_key(Key::Right, 0); // wraps
    CHECK(wait_idle(app, host));
    CHECK(host.mTitle.find("nav1.png") != std::string::npos);
    app.on_key(Key::PageUp, 0); // wraps backwards
    CHECK(wait_idle(app, host));
    CHECK(host.mTitle.find("nav3.png") != std::string::npos);

    // Ctrl is tested as a bit, not an exact match: Ctrl+Shift+M toggles meta.
    const int before = host.mInvalidations;
    app.on_key(Key::M, MOD_CTRL | MOD_SHIFT);
    CHECK(host.mInvalidations > before);
    const std::string title_before = host.mTitle;
    app.on_key(Key::M, MOD_CTRL);
    CHECK(host.mTitle == title_before);

    // F11 toggles host fullscreen, Q quits, help hides before Escape quits.
    app.on_key(Key::F11, 0);
    CHECK(host.mFullscreenToggles == 1);
    app.on_key(Key::HelpToggle, 0);
    app.on_key(Key::Escape, 0);
    CHECK(!host.mQuit);
    app.on_key(Key::Escape, 0);
    CHECK(host.mQuit);
    app.on_key(Key::Q, 0);
    CHECK(host.mQuit);

    std::remove(p1.c_str());
    std::remove(p2.c_str());
    std::remove(p3.c_str());
}

void test_double_click_proximity_and_zoom() {
    FakeHost host;
    App app(host);
    const std::string path = make_png("aether_app_click.png", solid(40, 20, 10, 20, 30));
    CHECK(app.load_file(path));
    CHECK(wait_idle(app, host));
    CHECK(app.fit_mode());

    // Fast clicks far apart are not a double-click.
    app.on_pointer_press(1000, 10, 10);
    app.on_pointer_release(1000);
    app.on_pointer_press(1100, 120, 80);
    app.on_pointer_release(1100);
    CHECK(app.fit_mode());

    // Fast clicks at the same spot toggle fit -> 1:1.
    app.on_pointer_press(1200, 50, 50);
    app.on_pointer_release(1200);
    app.on_pointer_press(1250, 52, 51);
    app.on_pointer_release(1250);
    CHECK(!app.fit_mode());
    CHECK(app.scale() == 1.0);

    // Slow clicks at the same spot are not a double-click.
    app.on_key(Key::F, 0);
    CHECK(app.fit_mode());
    app.on_pointer_press(2000, 50, 50);
    app.on_pointer_release(2000);
    app.on_pointer_press(2500, 50, 50);
    app.on_pointer_release(2500);
    CHECK(app.fit_mode());

    // Ctrl+wheel zooms around the center, pinned to image center.
    const double fit_scale = app.scale();
    app.on_scroll(true, false, 0, 240);
    CHECK(app.scale() > fit_scale);
    CHECK(!app.fit_mode());
    // Plain wheel detents zoom too (only touchpad pixel deltas pan).
    app.on_key(Key::F, 0);
    const double fit_scale0 = app.scale();
    app.on_scroll(false, false, 0, 240);
    CHECK(app.scale() > fit_scale0);
    CHECK(!app.fit_mode());
    // Fit key returns to fit mode; 1 resets to 1:1.
    app.on_key(Key::F, 0);
    CHECK(app.fit_mode());
    app.on_key(Key::One, 0);
    CHECK(!app.fit_mode());
    CHECK(app.scale() == 1.0);

    // Dragging pans within bounds and leaves fit mode.
    app.on_key(Key::F, 0);
    app.on_key(Key::ZoomIn, 0);
    app.on_key(Key::ZoomIn, 0);
    const double scale = app.scale();
    const double off_before = app.offset_x();
    app.on_scroll(false, true, 20, 10); // touchpad/two-finger pan
    CHECK(app.scale() == scale);
    CHECK(app.offset_x() != off_before);
    app.on_key(Key::F, 0);
    app.on_key(Key::ZoomIn, 0);
    app.on_key(Key::ZoomIn, 0);
    const double scale2 = app.scale();
    app.on_pointer_press(100, 20, 20);
    app.on_pointer_motion(60, 50, 100);
    app.on_pointer_release(100);
    CHECK(app.scale() == scale2);
    CHECK(!app.fit_mode());
    app.on_key(Key::Zero, 0);
    CHECK(app.scale() == 1.0);
    std::remove(path.c_str());
}

void test_svg_reraster_in_app() {
    FakeHost host;
    host.mWidth = 320;
    host.mHeight = 200;
    App app(host);
    const std::string svg =
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"8\" height=\"4\">"
        "<rect width=\"8\" height=\"4\" fill=\"#ff0000\"/></svg>";
    const char* path = "aether_app_vector.svg";
    {
        FILE* f = std::fopen(path, "wb");
        CHECK(f != nullptr);
        if (f) {
            std::fwrite(svg.data(), 1, svg.size(), f);
            std::fclose(f);
        }
    }
    CHECK(app.load_file(path));
    CHECK(wait_idle(app, host));
    CHECK(app.fit_mode());
    // 8x4 SVG fitted to 320x200 would be scale 40; after re-rasterization
    // the image is 320x160 and the computed fit scale is 1.
    CHECK(app.scale() == 1.0);

    std::vector<uint32_t> px(static_cast<size_t>(host.mWidth) * host.mHeight, 0);
    app.compose(px.data(), host.mWidth, host.mHeight);
    CHECK(px[0] == 0xFF000000u); // letterbox
    CHECK(px[20 * host.mWidth] == 0xFFFF0000u);
    CHECK(px[20 * host.mWidth + 319] == 0xFFFF0000u);
    CHECK(px[199 * host.mWidth] == 0xFF000000u);
    std::remove(path);
}

void test_streaming_animation_in_app() {
    FakeHost host;
    App app(host);
    static const unsigned char kAnimGif[] = {
        0x47,0x49,0x46,0x38,0x39,0x61,0x01,0x00,0x01,0x00,0xf0,0x00,0x00,0xff,0x00,0x00,
        0x00,0x00,0x00,0x21,0xff,0x0b,0x4e,0x45,0x54,0x53,0x43,0x41,0x50,0x45,0x32,0x2e,
        0x30,0x03,0x01,0x00,0x00,0x00,0x21,0xf9,0x04,0x00,0x00,0x00,0x00,0x00,0x2c,0x00,
        0x00,0x00,0x00,0x01,0x00,0x01,0x00,0x00,0x02,0x02,0x44,0x01,0x00,0x21,0xf9,0x04,
        0x00,0x00,0x00,0x00,0x00,0x2c,0x00,0x00,0x00,0x00,0x01,0x00,0x01,0x00,0x80,0x00,
        0x00,0xff,0x00,0x00,0x00,0x02,0x02,0x44,0x01,0x00,0x3b
    };
    const char* name = "aether_app_anim.gif";
    {
        FILE* f = std::fopen(name, "wb");
        CHECK(f != nullptr);
        if (f) {
            std::fwrite(kAnimGif, 1, sizeof(kAnimGif), f);
            std::fclose(f);
        }
    }
    const std::string path = std::filesystem::absolute(name).string();
    CHECK(app.load_file(path));
    CHECK(wait_idle(app, host));

    auto center = [&]() {
        std::vector<uint32_t> px(static_cast<size_t>(host.width()) * host.height(), 0);
        app.compose(px.data(), host.width(), host.height());
        return px[static_cast<size_t>(host.height() / 2) * host.width() + host.width() / 2];
    };
    CHECK(center() == 0xFFFF0000u); // first frame is red
    CHECK(app.timer_ms() >= 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    app.on_timer();
    CHECK(center() == 0xFF0000FFu); // second frame is blue
    std::remove(path.c_str());
}

void test_rotation_keys() {
    FakeHost host;
    App app(host);
    Image img = Image::create(2, 1);
    put(img, 0, 0, 255, 0, 0, 255);
    put(img, 1, 0, 0, 0, 255, 255);
    const std::string path = make_png("aether_app_rotate.png", img);
    CHECK(app.load_file(path));
    CHECK(wait_idle(app, host));

    auto px_at = [&](int x, int y) {
        std::vector<uint32_t> px(static_cast<size_t>(host.width()) * host.height(), 0);
        app.compose(px.data(), host.width(), host.height());
        return px[static_cast<size_t>(y) * host.width() + x];
    };
    // Ctrl+R rotates clockwise: red is now on top, blue on the bottom.
    app.on_key(Key::R, MOD_CTRL);
    CHECK(std::abs(app.scale() - 300.0) < 1e-6);
    CHECK(px_at(400, 10) == 0xFFFF0000u);
    CHECK(px_at(400, 590) == 0xFF0000FFu);

    // Ctrl+L rotates back: original horizontal layout returns.
    app.on_key(Key::L, MOD_CTRL);
    CHECK(std::abs(app.scale() - 400.0) < 1e-6);
    CHECK(px_at(10, 300) == 0xFFFF0000u);
    CHECK(px_at(790, 300) == 0xFF0000FFu);
    std::remove(path.c_str());
}

void test_save_rotation_preserves_animation() {
    // 1x1 two-frame APNG from tests/fuzz/make_corpus.py.
    static const unsigned char kApng[] = {
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
        0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4, 0x89, 0x00, 0x00, 0x00,
        0x08, 0x61, 0x63, 0x54, 0x4c, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
        0x00, 0xf3, 0x8d, 0x93, 0x70, 0x00, 0x00, 0x00, 0x1a, 0x66, 0x63, 0x54,
        0x4c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00,
        0x0a, 0x00, 0x00, 0x5a, 0x7f, 0x30, 0xd0, 0x00, 0x00, 0x00, 0x0d, 0x49,
        0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0xc0, 0xf0, 0x1f, 0x00,
        0x05, 0x00, 0x01, 0xff, 0x89, 0x99, 0x3d, 0x1d, 0x00, 0x00, 0x00, 0x1a,
        0x66, 0x63, 0x54, 0x4c, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x01, 0x00, 0x0a, 0x00, 0x00, 0xc1, 0x0c, 0xda, 0x04, 0x00, 0x00,
        0x00, 0x11, 0x66, 0x64, 0x41, 0x54, 0x00, 0x00, 0x00, 0x02, 0x78, 0x9c,
        0x63, 0xf8, 0xcf, 0xc0, 0xf0, 0x1f, 0x00, 0x05, 0x00, 0x01, 0xff, 0x9a,
        0x95, 0x93, 0x64, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae,
        0x42, 0x60, 0x82,
    };
    const std::string path = "aether_app_anim.png";
    {
        FILE* f = std::fopen(path.c_str(), "wb");
        CHECK(f != nullptr);
        if (!f)
            return;
        CHECK(std::fwrite(kApng, 1, sizeof(kApng), f) == sizeof(kApng));
        std::fclose(f);
    }
    std::vector<uint8_t> before;
    std::string err;
    CHECK(read_file(path, &before, &err));

    FakeHost host;
    App app(host);
    CHECK(app.load_file(path));
    CHECK(wait_idle(app, host));
    app.on_key(Key::R, MOD_CTRL);
    app.on_key(Key::S, MOD_CTRL);

    std::vector<uint8_t> after;
    CHECK(read_file(path, &after, &err));
    CHECK(after == before);
    const std::string sibling = "aether_app_anim.rotated.png";
    CHECK(std::filesystem::exists(sibling));
    Image rotated;
    CHECK(read_file(sibling, &after, &err));
    CHECK(decode_image(after.data(), after.size(), &rotated, &err));
    CHECK(rotated.w == 1 && rotated.h == 1);

    std::remove(path.c_str());
    std::remove(sibling.c_str());
}

void test_paths_dropped_multiple() {
    FakeHost host;
    App app(host);
    const std::string p1 = make_png("aether_app_drop1.png", solid(2, 1, 255, 0, 0));
    const std::string p2 = make_png("aether_app_drop2.png", solid(2, 1, 0, 255, 0));
    const std::string p3 = make_png("aether_app_drop3.png", solid(2, 1, 0, 0, 255));
    app.show_help_overlay();
    CHECK(!app.frame(host.width(), host.height()).help.empty());
    app.on_paths_dropped({p1, p2, p3});
    CHECK(app.frame(host.width(), host.height()).help.empty());
    CHECK(wait_idle(app, host));
    CHECK(app.files().size() == 3);
    CHECK(host.mTitle.find("aether_app_drop1.png") != std::string::npos);
    app.on_key(Key::Space, 0);
    CHECK(wait_idle(app, host));
    CHECK(host.mTitle.find("aether_app_drop2.png") != std::string::npos);

    // Dropping a single path opens its containing folder and displays it.
    app.on_paths_dropped({p3});
    CHECK(wait_idle(app, host));
    CHECK(host.mTitle.find("aether_app_drop3.png") != std::string::npos);
    std::remove(p1.c_str());
    std::remove(p2.c_str());
    std::remove(p3.c_str());
}

void test_save_rotation_ignores_stale_loaded_state() {
    FakeHost host;
    App app(host);
    const std::string path_a = make_png("aether_app_stale_a.png", solid(2, 1, 255, 0, 0));
    CHECK(app.load_file(path_a));
    CHECK(wait_idle(app, host));

    // Create B only after A is loaded so it cannot already be cached.
    const std::string path_b = make_png("aether_app_stale_b.png", solid(2, 1, 0, 255, 0));
    std::vector<uint8_t> before;
    std::string err;
    CHECK(read_file(path_b, &before, &err));

    // Request B but do not deliver its completion yet: mLoaded still refers
    // to A while the current path is B.
    CHECK(app.load_file(path_b));
    CHECK(app.has_pending_load());
    app.on_key(Key::R, MOD_CTRL);
    app.on_key(Key::S, MOD_CTRL);

    const Frame frame = app.frame(host.width(), host.height());
    CHECK(frame.status.find("still loading") != std::string::npos);
    std::vector<uint8_t> after;
    CHECK(read_file(path_b, &after, &err));
    CHECK(after == before);
    CHECK(!std::filesystem::exists("aether_app_stale_b.rotated.png"));

    CHECK(wait_idle(app, host));
    std::remove(path_a.c_str());
    std::remove(path_b.c_str());
}

void test_f_key_toggles_fit() {
    FakeHost host;
    App app(host);
    const std::string path = make_png("aether_app_fkey.png", solid(40, 20, 1, 2, 3));
    CHECK(app.load_file(path));
    CHECK(wait_idle(app, host));
    CHECK(app.fit_mode());
    app.on_key(Key::F, 0);
    CHECK(!app.fit_mode());
    CHECK(app.scale() == 1.0);
    app.on_key(Key::F, 0);
    CHECK(app.fit_mode());
    std::remove(path.c_str());
}

void test_resize_clamps_offsets() {
    FakeHost host;
    App app(host);
    const std::string path = make_png("aether_app_resize.png", solid(40, 20, 1, 2, 3));
    CHECK(app.load_file(path));
    CHECK(wait_idle(app, host));
    for (int i = 0; i < 4; ++i)
        app.on_key(Key::ZoomIn, 0);
    CHECK(!app.fit_mode());

    host.mWidth = 4000;
    host.mHeight = 700;
    app.on_configure(host.mWidth, host.mHeight);
    const double sw = 40 * app.scale();
    const double sh = 20 * app.scale();
    const double lo_x = std::min(0.0, host.mWidth - sw);
    const double hi_x = std::max(0.0, host.mWidth - sw);
    const double lo_y = std::min(0.0, host.mHeight - sh);
    const double hi_y = std::max(0.0, host.mHeight - sh);
    CHECK(app.offset_x() >= lo_x - 1e-9 && app.offset_x() <= hi_x + 1e-9);
    CHECK(app.offset_y() >= lo_y - 1e-9 && app.offset_y() <= hi_y + 1e-9);
    std::remove(path.c_str());
}

void test_directory_argument() {
    namespace fs = std::filesystem;
    fs::create_directories("aether_dir_arg");
    const std::string path = make_png("aether_dir_arg/only.png", solid(2, 2, 9, 8, 7));
    FakeHost host;
    App app(host);
    CHECK(app.load_file("aether_dir_arg"));
    CHECK(wait_idle(app, host));
    CHECK(app.files().size() == 1);
    CHECK(app.files()[0].find("only.png") != std::string::npos);

    fs::create_directories("aether_empty_dir");
    CHECK(!app.load_file("aether_empty_dir"));

    std::remove(path.c_str());
    fs::remove_all("aether_dir_arg");
    fs::remove_all("aether_empty_dir");
}

void test_save_rotation_symlink() {
    namespace fs = std::filesystem;
    const std::string target = make_png("aether_app_link_target.png", solid(2, 1, 4, 5, 6));
    const std::string link = "aether_app_link.png";
    std::error_code ec;
    fs::remove(link, ec);
    fs::create_symlink(target, link, ec);
    CHECK(!ec);

    FakeHost host;
    App app(host);
    CHECK(app.load_file(link));
    CHECK(wait_idle(app, host));
    app.on_key(Key::R, MOD_CTRL);
    app.on_key(Key::S, MOD_CTRL);

    CHECK(fs::is_symlink(link));
    std::vector<uint8_t> bytes;
    std::string err;
    CHECK(read_file(target, &bytes, &err));
    Image img;
    CHECK(decode_image(bytes.data(), bytes.size(), &img, &err));
    CHECK(img.w == 1 && img.h == 2);

    fs::remove(link, ec);
    std::remove(target.c_str());
}


void test_cached_reload_and_prefix() {
    FakeHost host;
    App app(host);
    const std::string path = make_png("aether_app_cache.png", solid(4, 4, 1, 2, 3));
    CHECK(app.load_file(path));
    CHECK(wait_idle(app, host));
    const int inv = host.mInvalidations;
    // Second load hits the cache immediately (no pending decode).
    CHECK(app.load_file(path));
    CHECK(!app.has_pending_load());
    CHECK(host.mInvalidations > inv);
    std::remove(path.c_str());
}

} // namespace

int main() {
    // Isolate relative test fixtures from test_ops and from parallel CTest
    // invocations that share the build directory.
    std::error_code ec;
    const std::filesystem::path old_cwd = std::filesystem::current_path(ec);
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path(ec) /
        ("aether-app-tests-" + std::to_string(static_cast<long>(::getpid())));
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        std::fprintf(stderr, "cannot create test directory: %s\n", ec.message().c_str());
        return 1;
    }
    std::filesystem::current_path(dir, ec);
    if (ec) {
        std::fprintf(stderr, "cannot enter test directory: %s\n", ec.message().c_str());
        return 1;
    }

    test_async_load_and_compose();
    test_navigation_keys_and_modifiers();
    test_double_click_proximity_and_zoom();
    test_svg_reraster_in_app();
    test_streaming_animation_in_app();
    test_rotation_keys();
    test_save_rotation_preserves_animation();
    test_paths_dropped_multiple();
    test_save_rotation_ignores_stale_loaded_state();
    test_f_key_toggles_fit();
    test_resize_clamps_offsets();
    test_directory_argument();
    test_save_rotation_symlink();
    test_cached_reload_and_prefix();

    std::filesystem::current_path(old_cwd, ec);
    std::filesystem::remove_all(dir, ec);
    if (g_failures) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all app checks passed\n");
    return 0;
}
