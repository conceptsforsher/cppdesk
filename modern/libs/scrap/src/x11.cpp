// SPDX-License-Identifier: AGPL-3.0-only
// x11.cpp — port of libs/scrap/src/{x11,common/x11}.rs (XCB + RandR + MIT-SHM).
#include <scrap/scrap.hpp>

#include <sys/ipc.h>
#include <sys/shm.h>
#include <xcb/randr.h>
#include <xcb/shm.h>
#include <xcb/xcb.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <vector>

namespace scrap {
namespace {

struct X11Server {
    xcb_connection_t* raw = nullptr;
    int screenp = 0;
    const xcb_setup_t* setup = nullptr;

    X11Server() = default;
    ~X11Server() {
        if (raw) {
            xcb_disconnect(raw);
            raw = nullptr;
        }
    }
    X11Server(const X11Server&) = delete;
    X11Server& operator=(const X11Server&) = delete;

    static std::shared_ptr<X11Server> connect_default() {
        auto srv = std::make_shared<X11Server>();
        srv->raw = xcb_connect(nullptr, &srv->screenp);
        if (!srv->raw || xcb_connection_has_error(srv->raw) != 0) {
            throw std::runtime_error("connection refused");
        }
        srv->setup = xcb_get_setup(srv->raw);
        if (!srv->setup) {
            throw std::runtime_error("connection refused");
        }
        return srv;
    }
};

}  // namespace

struct Display::Impl {
    std::shared_ptr<X11Server> server;
    bool is_default = false;
    Rect rect{};
    xcb_window_t root = 0;
};

Display::Display() = default;
Display::Display(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
Display::~Display() = default;

std::vector<Display> Display::all() {
    auto server = X11Server::connect_default();
    std::vector<Display> result;

    xcb_screen_iterator_t outer = xcb_setup_roots_iterator(server->setup);
    int screen_idx = 0;
    for (; outer.rem > 0; xcb_screen_next(&outer), ++screen_idx) {
        const xcb_screen_t* scr = outer.data;
        if (!scr) {
            continue;
        }
        const xcb_window_t root = scr->root;
        bool added_from_randr = false;

        xcb_generic_error_t* err = nullptr;
        const auto cookie = xcb_randr_get_monitors_unchecked(server->raw, root, 1);
        xcb_randr_get_monitors_reply_t* reply =
            xcb_randr_get_monitors_reply(server->raw, cookie, &err);
        if (reply && !err) {
            auto inner = xcb_randr_get_monitors_monitors_iterator(reply);
            for (; inner.rem > 0; xcb_randr_monitor_info_next(&inner)) {
                const xcb_randr_monitor_info_t* data = inner.data;
                if (!data || data->width == 0 || data->height == 0) {
                    continue;
                }
                auto impl = std::make_shared<Impl>();
                impl->server = server;
                impl->is_default = (data->primary != 0);
                impl->rect = Rect{data->x, data->y, data->width, data->height};
                impl->root = root;
                result.emplace_back(std::move(impl));
                added_from_randr = true;
            }
        }
        if (err) {
            std::free(err);
        }
        if (reply) {
            // Free the reply AFTER the iterator traversal finishes (fixes upstream UAF).
            std::free(reply);
        }

        // Fallback path for minimal X servers (e.g. Xvfb without RandR monitors).
        if (!added_from_randr && scr->width_in_pixels > 0 && scr->height_in_pixels > 0) {
            auto impl = std::make_shared<Impl>();
            impl->server = server;
            impl->is_default = (screen_idx == server->screenp);
            impl->rect = Rect{0, 0, scr->width_in_pixels, scr->height_in_pixels};
            impl->root = root;
            result.emplace_back(std::move(impl));
        }
    }

    return result;
}

Display Display::primary() {
    auto displays = all();
    if (displays.empty()) {
        throw std::runtime_error("not found");
    }
    for (auto& d : displays) {
        if (d.is_primary()) {
            return d;
        }
    }
    return displays.front();
}

size_t Display::width() const { return impl_ ? impl_->rect.w : 0; }
size_t Display::height() const { return impl_ ? impl_->rect.h : 0; }
std::pair<int64_t, int64_t> Display::origin() const {
    return impl_ ? std::make_pair(static_cast<int64_t>(impl_->rect.x),
                                  static_cast<int64_t>(impl_->rect.y))
                 : std::make_pair(int64_t(0), int64_t(0));
}
bool Display::is_online() const { return impl_ != nullptr; }
bool Display::is_primary() const { return impl_ && impl_->is_default; }
std::string Display::name() const { return ""; }

// --- Capturer -----------------------------------------------------------------

struct Capturer::Impl {
    Display display;
    int shmid = -1;
    uint32_t xcbid = 0;
    const uint8_t* buffer = nullptr;
    size_t size = 0;
    bool use_shm = false;
    bool use_yuv = false;
    std::vector<uint8_t> fallback_bgra;
    std::vector<uint8_t> yuv;

    ~Impl() {
        if (use_shm && display.impl() && display.impl()->server && display.impl()->server->raw) {
            xcb_shm_detach(display.impl()->server->raw, xcbid);
        }
        if (buffer) {
            ::shmdt(buffer);
            buffer = nullptr;
        }
        if (shmid >= 0) {
            ::shmctl(shmid, IPC_RMID, nullptr);
            shmid = -1;
        }
    }
};

Capturer::Capturer(Display display, bool use_yuv) : impl_(std::make_unique<Impl>()) {
    if (!display.impl() || !display.impl()->server) {
        throw std::runtime_error("invalid X11 display");
    }
    impl_->display = std::move(display);
    impl_->use_yuv = use_yuv;

    const Rect rect = impl_->display.impl()->rect;
    impl_->size = static_cast<size_t>(rect.w) * static_cast<size_t>(rect.h) * 4;
    if (impl_->size == 0) {
        throw std::runtime_error("zero-sized display");
    }

    xcb_connection_t* conn = impl_->display.impl()->server->raw;

    // Check MIT-SHM support and try to attach a shared memory segment.
    const xcb_query_extension_reply_t* ext = xcb_get_extension_data(conn, &xcb_shm_id);
    if (ext && ext->present) {
        const int shmid = ::shmget(IPC_PRIVATE, impl_->size, IPC_CREAT | 0777);
        if (shmid != -1) {
            void* mem = ::shmat(shmid, nullptr, SHM_RDONLY);
            if (mem != reinterpret_cast<void*>(-1)) {
                const uint32_t seg = xcb_generate_id(conn);
                xcb_void_cookie_t ck =
                    xcb_shm_attach_checked(conn, seg, static_cast<uint32_t>(shmid), 0);
                xcb_generic_error_t* attach_err = xcb_request_check(conn, ck);
                if (!attach_err) {
                    impl_->shmid = shmid;
                    impl_->xcbid = seg;
                    impl_->buffer = static_cast<const uint8_t*>(mem);
                    impl_->use_shm = true;
                } else {
                    std::free(attach_err);
                    ::shmdt(mem);
                    ::shmctl(shmid, IPC_RMID, nullptr);
                }
            } else {
                ::shmctl(shmid, IPC_RMID, nullptr);
            }
        }
    }

    if (!impl_->use_shm) {
        impl_->fallback_bgra.resize(impl_->size, 0);
    }
}

Capturer::~Capturer() = default;
Capturer::Capturer(Capturer&& other) noexcept = default;
Capturer& Capturer::operator=(Capturer&& other) noexcept = default;

size_t Capturer::width() const { return impl_ ? impl_->display.width() : 0; }
size_t Capturer::height() const { return impl_ ? impl_->display.height() : 0; }

FrameView Capturer::frame(uint32_t /*timeout_ms*/) {
    const auto& d = *impl_->display.impl();
    const Rect rect = d.rect;
    xcb_connection_t* conn = d.server->raw;

    const uint8_t* raw_ptr = nullptr;
    size_t raw_len = 0;

    if (impl_->use_shm) {
        const auto cookie = xcb_shm_get_image_unchecked(
            conn, d.root, rect.x, rect.y, rect.w, rect.h, ~uint32_t(0),
            XCB_IMAGE_FORMAT_Z_PIXMAP, impl_->xcbid, 0);
        xcb_generic_error_t* err = nullptr;
        auto* reply = xcb_shm_get_image_reply(conn, cookie, &err);
        if (err) {
            std::free(err);
        }
        if (!reply) {
            throw std::runtime_error("xcb_shm_get_image failed");
        }
        std::free(reply);
        raw_ptr = impl_->buffer;
        raw_len = impl_->size;
    } else {
        const auto cookie = xcb_get_image_unchecked(
            conn, XCB_IMAGE_FORMAT_Z_PIXMAP, d.root, rect.x, rect.y, rect.w, rect.h, ~uint32_t(0));
        xcb_generic_error_t* err = nullptr;
        auto* reply = xcb_get_image_reply(conn, cookie, &err);
        if (err) {
            std::free(err);
        }
        if (!reply) {
            throw std::runtime_error("xcb_get_image failed");
        }
        const uint8_t* data = xcb_get_image_data(reply);
        const int len = xcb_get_image_data_length(reply);
        if (data && len > 0) {
            const size_t copy_len = std::min(impl_->fallback_bgra.size(), static_cast<size_t>(len));
            std::memcpy(impl_->fallback_bgra.data(), data, copy_len);
        }
        std::free(reply);
        raw_ptr = impl_->fallback_bgra.data();
        raw_len = impl_->fallback_bgra.size();
    }

    if (impl_->use_yuv) {
        bgra_to_i420(rect.w, rect.h, raw_ptr, raw_len, impl_->yuv);
        return FrameView{impl_->yuv.data(), impl_->yuv.size()};
    }
    return FrameView{raw_ptr, raw_len};
}

bool Capturer::is_gdi() const { return false; }
bool Capturer::set_gdi() { return false; }
void Capturer::cancel_gdi() {}

}  // namespace scrap
