// clipboard.cpp — system clipboard implementation (Linux X11 / Win32 / macOS).
#include <rustdesk/clipboard.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#undef None
#undef Bool
#undef Status

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

namespace rustdesk {
namespace {

constexpr unsigned long kXNone = 0UL;

// Background thread owning the X11 CLIPBOARD selection (x11-clipboard / copypasta equivalent).
// Needed because in X11 data is stored in the owner window, whereas update_clipboard()
// creates a temporary ClipboardContext and immediately destroys it.
class X11SelectionOwner {
public:
    static X11SelectionOwner& instance() {
        static auto* owner = new X11SelectionOwner();
        return *owner;
    }

    void set_contents(const std::string& display_name, const std::string& text) {
        std::unique_lock<std::mutex> lock(mu_);
        if (running_ && display_name_ != display_name) {
            lock.unlock();
            shutdown();
            lock.lock();
        }
        if (!running_) {
            start_locked(display_name);
        }
        text_ = text;
        const uint64_t target_gen = ++requested_gen_;
        wake();
        cv_.wait_for(lock, std::chrono::milliseconds(1000),
                     [this, target_gen]() { return !running_ || served_gen_ >= target_gen; });
        if (!running_ && !last_error_.empty()) {
            throw std::runtime_error(last_error_);
        }
    }

    void shutdown() {
        std::thread to_join;
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (!running_ && !thread_.joinable()) {
                return;
            }
            stop_ = true;
            wake();
            to_join = std::move(thread_);
        }
        if (to_join.joinable()) {
            to_join.join();
        }
        std::lock_guard<std::mutex> lock(mu_);
        if (wake_pipe_[0] >= 0) {
            ::close(wake_pipe_[0]);
            wake_pipe_[0] = -1;
        }
        if (wake_pipe_[1] >= 0) {
            ::close(wake_pipe_[1]);
            wake_pipe_[1] = -1;
        }
        running_ = false;
        stop_ = false;
    }

private:
    void wake() {
        if (wake_pipe_[1] >= 0) {
            const char b = 1;
            const auto ignored = ::write(wake_pipe_[1], &b, 1);
            (void)ignored;
        }
    }

    void start_locked(const std::string& display_name) {
        if (wake_pipe_[0] < 0) {
            if (::pipe(wake_pipe_) != 0) {
                throw std::runtime_error("clipboard: pipe() failed");
            }
            ::fcntl(wake_pipe_[0], F_SETFL, O_NONBLOCK);
            ::fcntl(wake_pipe_[1], F_SETFL, O_NONBLOCK);
            ::fcntl(wake_pipe_[0], F_SETFD, FD_CLOEXEC);
            ::fcntl(wake_pipe_[1], F_SETFD, FD_CLOEXEC);
        }
        display_name_ = display_name;
        stop_ = false;
        running_ = true;
        last_error_.clear();
        thread_ = std::thread([this, display_name]() { loop(display_name); });
    }

    void loop(const std::string& display_name) {
        Display* dpy = XOpenDisplay(display_name.empty() ? nullptr : display_name.c_str());
        if (!dpy) {
            std::lock_guard<std::mutex> lock(mu_);
            last_error_ = "Failed to open X11 display for clipboard owner";
            running_ = false;
            cv_.notify_all();
            return;
        }
        Window win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 1, 1, 0, 0, 0);
        const Atom atom_clipboard = XInternAtom(dpy, "CLIPBOARD", False);
        const Atom atom_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
        const Atom atom_text = XInternAtom(dpy, "TEXT", False);
        const Atom atom_targets = XInternAtom(dpy, "TARGETS", False);
        const int xfd = ConnectionNumber(dpy);

        while (true) {
            uint64_t req = 0;
            bool should_stop = false;
            {
                std::lock_guard<std::mutex> lock(mu_);
                req = requested_gen_;
                should_stop = stop_;
            }
            if (should_stop) {
                break;
            }
            if (req != served_gen_) {
                XSetSelectionOwner(dpy, atom_clipboard, win, CurrentTime);
                XSync(dpy, False);
                {
                    std::lock_guard<std::mutex> lock(mu_);
                    served_gen_ = req;
                }
                cv_.notify_all();
            }

            while (XPending(dpy) > 0) {
                XEvent ev{};
                XNextEvent(dpy, &ev);
                if (ev.type == SelectionRequest) {
                    const XSelectionRequestEvent& r = ev.xselectionrequest;
                    XSelectionEvent reply{};
                    reply.type = SelectionNotify;
                    reply.display = r.display;
                    reply.requestor = r.requestor;
                    reply.selection = r.selection;
                    reply.target = r.target;
                    reply.time = r.time;
                    reply.property = kXNone;

                    const Atom prop = (r.property == kXNone) ? r.target : r.property;
                    if (r.selection == atom_clipboard) {
                        if (r.target == atom_targets) {
                            Atom supported[3] = {atom_targets, atom_utf8, XA_STRING};
                            XChangeProperty(dpy, r.requestor, prop, XA_ATOM, 32, PropModeReplace,
                                            reinterpret_cast<const unsigned char*>(supported), 3);
                            reply.property = prop;
                        } else if (r.target == atom_utf8 || r.target == XA_STRING ||
                                   r.target == atom_text) {
                            std::string copy;
                            {
                                std::lock_guard<std::mutex> lock(mu_);
                                copy = text_;
                            }
                            XChangeProperty(dpy, r.requestor, prop, r.target, 8, PropModeReplace,
                                            reinterpret_cast<const unsigned char*>(copy.data()),
                                            static_cast<int>(copy.size()));
                            reply.property = prop;
                        }
                    }
                    XSendEvent(dpy, r.requestor, False, 0, reinterpret_cast<XEvent*>(&reply));
                    XFlush(dpy);
                }
            }

            struct pollfd pfds[2] = {};
            pfds[0].fd = xfd;
            pfds[0].events = POLLIN;
            pfds[1].fd = wake_pipe_[0];
            pfds[1].events = POLLIN;
            const int pr = ::poll(pfds, 2, 100);
            if (pr < 0) {
                continue;
            }
            if ((pfds[0].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
                // X server closed — terminate the thread without calling XCloseDisplay.
                std::lock_guard<std::mutex> lock(mu_);
                running_ = false;
                cv_.notify_all();
                return;
            }
            if ((pfds[1].revents & POLLIN) != 0) {
                char buf[64];
                while (::read(wake_pipe_[0], buf, sizeof buf) > 0) {
                }
            }
        }

        XDestroyWindow(dpy, win);
        XCloseDisplay(dpy);
        std::lock_guard<std::mutex> lock(mu_);
        running_ = false;
        cv_.notify_all();
    }

    std::mutex mu_;
    std::condition_variable cv_;
    std::string display_name_;
    std::string text_;
    std::string last_error_;
    uint64_t requested_gen_ = 0;
    uint64_t served_gen_ = 0;
    int wake_pipe_[2] = {-1, -1};
    bool running_ = false;
    bool stop_ = false;
    std::thread thread_;
};

}  // namespace

struct ClipboardContext::Impl {
    Display* dpy = nullptr;
    Window win = 0;
    std::string display_name;
    Atom atom_clipboard = 0;
    Atom atom_utf8 = 0;
    Atom atom_incr = 0;
    Atom atom_prop = 0;

    ~Impl() {
        if (dpy) {
            if (win) {
                XDestroyWindow(dpy, win);
            }
            XCloseDisplay(dpy);
            dpy = nullptr;
        }
    }

    std::optional<std::string> request_target(Atom target) {
        XDeleteProperty(dpy, win, atom_prop);
        XConvertSelection(dpy, atom_clipboard, target, atom_prop, win, CurrentTime);
        XFlush(dpy);

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
        const int xfd = ConnectionNumber(dpy);
        XSelectionEvent sel{};
        bool got_notify = false;

        while (!got_notify) {
            while (XPending(dpy) > 0) {
                XEvent ev{};
                XNextEvent(dpy, &ev);
                if (ev.type == SelectionNotify && ev.xselection.selection == atom_clipboard) {
                    sel = ev.xselection;
                    got_notify = true;
                    break;
                }
            }
            if (got_notify) {
                break;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return std::nullopt;
            }
            const int rem = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            struct pollfd pfd{};
            pfd.fd = xfd;
            pfd.events = POLLIN;
            if (::poll(&pfd, 1, rem > 0 ? rem : 1) <= 0) {
                return std::nullopt;
            }
            if ((pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
                return std::nullopt;
            }
        }

        if (sel.property == kXNone) {
            return std::nullopt;
        }

        Atom actual_type = 0;
        int actual_format = 0;
        unsigned long nitems = 0;
        unsigned long bytes_after = 0;
        unsigned char* prop_data = nullptr;

        if (XGetWindowProperty(dpy, win, sel.property, 0, 1024L * 1024L, True, AnyPropertyType,
                               &actual_type, &actual_format, &nitems, &bytes_after,
                               &prop_data) != Success) {
            return std::nullopt;
        }

        if (actual_type == atom_incr) {
            if (prop_data) {
                XFree(prop_data);
            }
            std::string accumulated;
            const auto incr_deadline =
                std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
            while (std::chrono::steady_clock::now() < incr_deadline) {
                while (XPending(dpy) > 0) {
                    XEvent ev{};
                    XNextEvent(dpy, &ev);
                    if (ev.type == PropertyNotify && ev.xproperty.atom == sel.property &&
                        ev.xproperty.state == PropertyNewValue) {
                        unsigned char* chunk = nullptr;
                        if (XGetWindowProperty(dpy, win, sel.property, 0, 1024L * 1024L, True,
                                               AnyPropertyType, &actual_type, &actual_format,
                                               &nitems, &bytes_after, &chunk) == Success) {
                            if (nitems == 0) {
                                if (chunk) XFree(chunk);
                                return accumulated;
                            }
                            if (chunk && actual_format == 8) {
                                accumulated.append(reinterpret_cast<const char*>(chunk), nitems);
                            }
                            if (chunk) XFree(chunk);
                        }
                    }
                }
                struct pollfd pfd{};
                pfd.fd = xfd;
                pfd.events = POLLIN;
                ::poll(&pfd, 1, 50);
            }
            return accumulated;
        }

        std::string out;
        if (prop_data && actual_format == 8 && nitems > 0) {
            out.assign(reinterpret_cast<const char*>(prop_data), nitems);
        }
        if (prop_data) {
            XFree(prop_data);
        }
        return out;
    }
};

ClipboardContext ClipboardContext::create() {
    const char* env = std::getenv("DISPLAY");
    if (!env || env[0] == '\0') {
        throw std::runtime_error("DISPLAY environment variable is not set");
    }
    Display* dpy = XOpenDisplay(env);
    if (!dpy) {
        throw std::runtime_error(std::string("Failed to open X11 display: ") + env);
    }
    auto impl = std::make_unique<Impl>();
    impl->dpy = dpy;
    impl->display_name = env;
    impl->win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 1, 1, 0, 0, 0);
    XSelectInput(dpy, impl->win, PropertyChangeMask);
    impl->atom_clipboard = XInternAtom(dpy, "CLIPBOARD", False);
    impl->atom_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    impl->atom_incr = XInternAtom(dpy, "INCR", False);
    impl->atom_prop = XInternAtom(dpy, "CPPDESK_CLIPBOARD_DATA", False);
    return ClipboardContext(std::move(impl));
}

std::string ClipboardContext::get_contents() {
    if (!impl_ || !impl_->dpy) {
        throw std::runtime_error("ClipboardContext is closed");
    }
    if (XGetSelectionOwner(impl_->dpy, impl_->atom_clipboard) == kXNone) {
        return "";
    }
    if (auto utf8 = impl_->request_target(impl_->atom_utf8)) {
        return *utf8;
    }
    if (auto latin1 = impl_->request_target(XA_STRING)) {
        return *latin1;
    }
    return "";
}

void ClipboardContext::set_contents(const std::string& text) {
    if (!impl_) {
        throw std::runtime_error("ClipboardContext is closed");
    }
    X11SelectionOwner::instance().set_contents(impl_->display_name, text);
}

void ClipboardContext::shutdown_owner() {
    X11SelectionOwner::instance().shutdown();
}

#elif defined(_WIN32)

#include <windows.h>

namespace rustdesk {

struct ClipboardContext::Impl {};

ClipboardContext ClipboardContext::create() {
    return ClipboardContext(std::make_unique<Impl>());
}

std::string ClipboardContext::get_contents() {
    if (!OpenClipboard(nullptr)) {
        throw std::runtime_error("OpenClipboard failed");
    }
    std::string out;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const wchar_t* w = static_cast<const wchar_t*>(GlobalLock(h));
        if (w) {
            const int need = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
            if (need > 1) {
                out.resize(static_cast<size_t>(need - 1));
                WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), need, nullptr, nullptr);
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

void ClipboardContext::set_contents(const std::string& text) {
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (wlen <= 0) {
        return;
    }
    HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, static_cast<size_t>(wlen) * sizeof(wchar_t));
    if (!hmem) {
        throw std::runtime_error("GlobalAlloc failed");
    }
    wchar_t* dst = static_cast<wchar_t*>(GlobalLock(hmem));
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, dst, wlen);
    GlobalUnlock(hmem);
    if (!OpenClipboard(nullptr)) {
        GlobalFree(hmem);
        throw std::runtime_error("OpenClipboard failed");
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, hmem)) {
        GlobalFree(hmem);
    }
    CloseClipboard();
}

void ClipboardContext::shutdown_owner() {}

#elif defined(__APPLE__)

#include <cstdio>

namespace rustdesk {

struct ClipboardContext::Impl {};

ClipboardContext ClipboardContext::create() {
    return ClipboardContext(std::make_unique<Impl>());
}

std::string ClipboardContext::get_contents() {
    FILE* f = ::popen("pbpaste", "r");
    if (!f) {
        throw std::runtime_error("popen(pbpaste) failed");
    }
    std::string out;
    char buf[4096];
    while (const size_t n = std::fread(buf, 1, sizeof buf, f)) {
        out.append(buf, n);
    }
    ::pclose(f);
    return out;
}

void ClipboardContext::set_contents(const std::string& text) {
    FILE* f = ::popen("pbcopy", "w");
    if (!f) {
        throw std::runtime_error("popen(pbcopy) failed");
    }
    if (!text.empty()) {
        std::fwrite(text.data(), 1, text.size(), f);
    }
    ::pclose(f);
}

void ClipboardContext::shutdown_owner() {}

#else

namespace rustdesk {

struct ClipboardContext::Impl {};

ClipboardContext ClipboardContext::create() {
    throw std::runtime_error("Clipboard unsupported on this platform");
}
std::string ClipboardContext::get_contents() { return ""; }
void ClipboardContext::set_contents(const std::string&) {}
void ClipboardContext::shutdown_owner() {}

#endif

ClipboardContext::ClipboardContext(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
ClipboardContext::~ClipboardContext() = default;
ClipboardContext::ClipboardContext(ClipboardContext&& other) noexcept = default;
ClipboardContext& ClipboardContext::operator=(ClipboardContext&& other) noexcept = default;

}  // namespace rustdesk
