#include "platform/dnd.hpp"

#include "platform/connection.hpp"
#include "platform/uri_list.hpp"
#include "platform/window.hpp"

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <exception>

namespace aether {

namespace {

constexpr const char* kFileUriMime = "text/uri-list";

// Send pending Wayland requests, waiting for the socket to become writable if
// the connection buffer is full. Without this, a receive request could sit in
// the client queue while we block reading the pipe it was supposed to fill.
bool flush_display(wl_display* display) {
    if (!display)
        return false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    for (;;) {
        if (wl_display_flush(display) >= 0)
            return true;
        if (errno == EINTR)
            continue;
        if (errno != EAGAIN)
            return false;
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            return false;
        const int ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        pollfd p{wl_display_get_fd(display), POLLOUT, 0};
        const int r = poll(&p, 1, std::max(0, ms));
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (r == 0)
            return false;
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL))
            return false;
    }
}

// Read from the offer fd with a bounded budget (never hang the UI).
std::string read_offer_fd(int fd) {
    std::string data;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    for (;;) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline)
            break;
        const int ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        pollfd p{fd, POLLIN, 0};
        const int r = poll(&p, 1, std::max(0, ms));
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (r == 0)
            break;
        if (p.revents & (POLLERR | POLLNVAL))
            break;
        if (!(p.revents & (POLLIN | POLLHUP)))
            continue;
        char buf[4096];
        const ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break; // EOF
        try {
            data.append(buf, static_cast<size_t>(n));
        } catch (...) {
            break;
        }
        if (data.size() > (1u << 20)) // 1 MB of paths is plenty
            break;
    }
    return data;
}

} // namespace

Dnd::Dnd(Connection& conn, Events& events, Window& window)
    : mEvents(events), mWindow(window) {
    if (!conn.data_manager() || !conn.seat())
        return;
    mManagerVersion = conn.data_manager_version();
    mDevice = wl_data_device_manager_get_data_device(conn.data_manager(), conn.seat());
    if (!mDevice)
        return;
    static const wl_data_device_listener listener = {
        handle_data_offer, handle_enter,   handle_leave,
        handle_motion,     handle_drop,     handle_selection,
    };
    wl_data_device_add_listener(mDevice, &listener, this);
}

Dnd::~Dnd() {
    if (mPendingOffer && mPendingOffer != mActiveOffer)
        destroy_offer(mPendingOffer);
    destroy_offer(mActiveOffer);
    if (mDevice) {
        wl_data_device_destroy(mDevice);
        mDevice = nullptr;
    }
}

void Dnd::destroy_offer(wl_data_offer*& offer) {
    if (offer) {
        wl_data_offer_destroy(offer);
        offer = nullptr;
    }
}

void Dnd::handle_data_offer(void* data, wl_data_device*, wl_data_offer* offer) {
    auto* self = static_cast<Dnd*>(data);
    // Only one offer is live at a time for our purposes.
    if (self->mPendingOffer && self->mPendingOffer != offer && self->mPendingOffer != self->mActiveOffer)
        self->destroy_offer(self->mPendingOffer);
    static const wl_data_offer_listener listener = {
        handle_mime_types, handle_source_actions, handle_action,
    };
    wl_data_offer_add_listener(offer, &listener, self);
    self->mPendingOffer = offer;
    self->mPendingHasUriList = false;
}

void Dnd::handle_enter(void* data, wl_data_device*, uint32_t serial, wl_surface* surface,
                       wl_fixed_t, wl_fixed_t, wl_data_offer* offer) {
    auto* self = static_cast<Dnd*>(data);
    bool has_uri_list = false;
    if (offer && offer == self->mPendingOffer) {
        has_uri_list = self->mPendingHasUriList;
        self->mPendingOffer = nullptr;
        self->mPendingHasUriList = false;
    }
    if (self->mActiveOffer && self->mActiveOffer != offer)
        self->destroy_offer(self->mActiveOffer);
    self->mActiveOffer = offer;
    self->mActiveAccepted = false;
    self->mActiveAction = WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
    if (!offer || surface != self->mWindow.surface())
        return;
    if (!has_uri_list) {
        wl_data_offer_accept(offer, serial, nullptr);
        return;
    }
    if (self->mManagerVersion >= 3)
        wl_data_offer_set_actions(offer, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY,
                                  WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
    wl_data_offer_accept(offer, serial, kFileUriMime);
    self->mActiveAccepted = true;
}

void Dnd::handle_leave(void* data, wl_data_device*) {
    auto* self = static_cast<Dnd*>(data);
    self->mActiveAccepted = false;
    self->mActiveAction = WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
    self->destroy_offer(self->mActiveOffer);
}

void Dnd::handle_motion(void*, wl_data_device*, uint32_t, wl_fixed_t, wl_fixed_t) {}

void Dnd::handle_drop(void* data, wl_data_device*) {
    auto* self = static_cast<Dnd*>(data);
    wl_data_offer* offer = self->mActiveOffer;
    const bool accepted = self->mActiveAccepted;
    const bool copied = self->mActiveAction == WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
    self->mActiveOffer = nullptr;
    self->mActiveAccepted = false;
    self->mActiveAction = WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
    if (!offer)
        return;

    int fds[2] = {-1, -1};
    if (accepted && pipe2(fds, O_CLOEXEC) == 0) {
        wl_data_offer_receive(offer, kFileUriMime, fds[1]);
        close(fds[1]);
        // Flush before reading: the compositor cannot write the pipe until it
        // has actually received the wl_data_offer.receive request.
        flush_display(self->mWindow.display());
        std::vector<std::string> paths;
        try {
            const std::string raw = read_offer_fd(fds[0]);
            paths = parse_file_uri_list(raw);
        } catch (...) {
            paths.clear();
        }
        close(fds[0]);
        if (!paths.empty()) {
            try {
                self->mEvents.on_paths_dropped(paths);
            } catch (const std::exception& e) {
                // Events run in a Wayland callback; never let exceptions cross
                // the C ABI boundary.
                std::fprintf(stderr, "aether: drop handler failed: %s\n", e.what());
            } catch (...) {
                std::fprintf(stderr, "aether: drop handler failed\n");
            }
        }
    }
    if (accepted && copied && self->mManagerVersion >= 3)
        wl_data_offer_finish(offer);
    wl_data_offer_destroy(offer);
}

void Dnd::handle_selection(void* data, wl_data_device*, wl_data_offer* offer) {
    auto* self = static_cast<Dnd*>(data);
    // Clipboard is not used; destroy the offer we are handed.
    if (offer && offer == self->mPendingOffer) {
        self->mPendingOffer = nullptr;
        self->mPendingHasUriList = false;
    }
    if (offer && offer != self->mActiveOffer)
        wl_data_offer_destroy(offer);
}

void Dnd::handle_mime_types(void* data, wl_data_offer* offer, const char* mime_type) {
    auto* self = static_cast<Dnd*>(data);
    if (offer && offer == self->mPendingOffer && mime_type &&
        std::strcmp(mime_type, kFileUriMime) == 0)
        self->mPendingHasUriList = true;
}
void Dnd::handle_source_actions(void*, wl_data_offer*, uint32_t) {}
void Dnd::handle_action(void* data, wl_data_offer* offer, uint32_t action) {
    auto* self = static_cast<Dnd*>(data);
    if (offer && offer == self->mActiveOffer)
        self->mActiveAction = action;
}

} // namespace aether
