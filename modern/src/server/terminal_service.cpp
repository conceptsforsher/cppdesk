// SPDX-License-Identifier: AGPL-3.0-only
// terminal_service.cpp — C++20 implementation of modern src/server/terminal_service.rs
// and terminal_helper.rs using POSIX openpty/fork/exec/TIOCSWINSZ.
#include <rustdesk/server/terminal_service.hpp>

#if defined(__linux__) || defined(__APPLE__)
#if defined(__linux__)
#include <pty.h>
#else
#include <util.h>
#endif
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace rustdesk::server {

namespace {

constexpr size_t kMaxScrollbackBytes = 128 * 1024;

std::string resolve_default_shell(const std::string& requested) {
    if (!requested.empty()) return requested;
    if (const char* env_sh = std::getenv("SHELL"); env_sh && *env_sh) {
        return env_sh;
    }
    return "/bin/sh";
}

}  // namespace

struct TerminalService::Impl {
    struct Session {
        int32_t terminal_id = 0;
        std::string service_id;
        std::string shell;
        uint16_t rows = 24;
        uint16_t cols = 80;
        int master_fd = -1;
        pid_t child_pid = -1;
        bool persistent = false;
        std::atomic<bool> running{false};
        std::atomic<bool> stop_reader{false};
        mutable std::mutex cb_mu;
        TerminalOutputCallback callback;
        std::vector<uint8_t> scrollback;
        std::thread reader_thread;

        void append_scrollback_locked(const uint8_t* data, size_t len) {
            scrollback.insert(scrollback.end(), data, data + len);
            if (scrollback.size() > kMaxScrollbackBytes) {
                const size_t drop = scrollback.size() - kMaxScrollbackBytes;
                scrollback.erase(scrollback.begin(),
                                 scrollback.begin() + static_cast<std::ptrdiff_t>(drop));
            }
        }

        void terminate_and_join() {
            stop_reader.store(true, std::memory_order_release);
#if defined(__linux__) || defined(__APPLE__)
            if (child_pid > 0) {
                ::kill(-child_pid, SIGHUP);
                ::kill(child_pid, SIGHUP);
            }
            if (master_fd >= 0) {
                ::close(master_fd);
                master_fd = -1;
            }
#endif
            if (reader_thread.joinable()) {
                if (reader_thread.get_id() == std::this_thread::get_id()) {
                    reader_thread.detach();
                } else {
                    reader_thread.join();
                }
            }
#if defined(__linux__) || defined(__APPLE__)
            if (child_pid > 0) {
                int status = 0;
                for (int i = 0; i < 20; ++i) {
                    const pid_t r = ::waitpid(child_pid, &status, WNOHANG);
                    if (r == child_pid || r < 0) {
                        child_pid = -1;
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                if (child_pid > 0) {
                    ::kill(-child_pid, SIGKILL);
                    ::kill(child_pid, SIGKILL);
                    ::waitpid(child_pid, &status, 0);
                    child_pid = -1;
                }
            }
#endif
            running.store(false, std::memory_order_release);
        }

        ~Session() { terminate_and_join(); }
    };

    mutable std::mutex mu;
    std::unordered_map<int32_t, std::shared_ptr<Session>> sessions;
};

TerminalService::TerminalService() : impl_(std::make_unique<Impl>()) {}
TerminalService::~TerminalService() { close_all(); }

bool TerminalService::open_session(int32_t terminal_id, uint16_t rows, uint16_t cols,
                                   const std::string& shell, const std::string& service_id,
                                   bool persistent, TerminalOutputCallback on_output,
                                   std::string& err_out) {
#if defined(__linux__) || defined(__APPLE__)
    const uint16_t eff_rows = rows > 0 ? rows : 24;
    const uint16_t eff_cols = cols > 0 ? cols : 80;
    const std::string eff_shell = resolve_default_shell(shell);

    struct winsize ws{};
    ws.ws_row = eff_rows;
    ws.ws_col = eff_cols;

    int master_fd = -1;
    int slave_fd = -1;
    if (::openpty(&master_fd, &slave_fd, nullptr, nullptr, &ws) != 0) {
        err_out = std::string("openpty failed: ") + std::strerror(errno);
        return false;
    }
    ::fcntl(master_fd, F_SETFD, FD_CLOEXEC);
    ::fcntl(slave_fd, F_SETFD, FD_CLOEXEC);

    const pid_t pid = ::fork();
    if (pid < 0) {
        err_out = std::string("fork failed: ") + std::strerror(errno);
        ::close(master_fd);
        ::close(slave_fd);
        return false;
    }

    if (pid == 0) {
        // Child process: detach into new session & make slave PTY controlling tty.
        ::close(master_fd);
        ::setsid();
        ::ioctl(slave_fd, TIOCSCTTY, 0);
        ::dup2(slave_fd, STDIN_FILENO);
        ::dup2(slave_fd, STDOUT_FILENO);
        ::dup2(slave_fd, STDERR_FILENO);
        if (slave_fd > STDERR_FILENO) ::close(slave_fd);

        ::setenv("TERM", "xterm-256color", 1);
        ::execl(eff_shell.c_str(), eff_shell.c_str(), static_cast<char*>(nullptr));
        ::execl("/bin/sh", "/bin/sh", static_cast<char*>(nullptr));
        ::_exit(127);
    }

    ::close(slave_fd);
    const int flags = ::fcntl(master_fd, F_GETFL, 0);
    ::fcntl(master_fd, F_SETFL, flags | O_NONBLOCK);

    auto sess = std::make_shared<Impl::Session>();
    sess->terminal_id = terminal_id;
    sess->service_id = service_id;
    sess->shell = eff_shell;
    sess->rows = eff_rows;
    sess->cols = eff_cols;
    sess->master_fd = master_fd;
    sess->child_pid = pid;
    sess->persistent = persistent;
    sess->running.store(true, std::memory_order_release);
    sess->callback = std::move(on_output);

    std::shared_ptr<Impl::Session> old_sess;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        auto it = impl_->sessions.find(terminal_id);
        if (it != impl_->sessions.end()) old_sess = std::move(it->second);
        impl_->sessions[terminal_id] = sess;
    }
    if (old_sess) old_sess->terminate_and_join();

    sess->reader_thread = std::thread([sess]() {
        uint8_t buf[4096];
        int exit_code = 0;
        while (!sess->stop_reader.load(std::memory_order_acquire)) {
            const int fd = sess->master_fd;
            if (fd < 0) break;
            pollfd pfd{fd, POLLIN, 0};
            const int prc = ::poll(&pfd, 1, 50);
            if (prc > 0 && (pfd.revents & POLLIN)) {
                const ssize_t n = ::read(fd, buf, sizeof(buf));
                if (n > 0) {
                    TerminalOutputCallback cb;
                    {
                        std::lock_guard<std::mutex> lk(sess->cb_mu);
                        sess->append_scrollback_locked(buf, static_cast<size_t>(n));
                        cb = sess->callback;
                    }
                    if (cb) {
                        cb(sess->terminal_id, std::vector<uint8_t>(buf, buf + n), false, 0);
                    }
                } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                    break;
                }
            } else if (prc > 0 && (pfd.revents & (POLLHUP | POLLERR))) {
                break;
            }
            if (sess->child_pid > 0) {
                int st = 0;
                if (::waitpid(sess->child_pid, &st, WNOHANG) == sess->child_pid) {
                    if (WIFEXITED(st)) exit_code = WEXITSTATUS(st);
                    else if (WIFSIGNALED(st)) exit_code = 128 + WTERMSIG(st);
                    sess->child_pid = -1;
                    break;
                }
            }
        }
        sess->running.store(false, std::memory_order_release);
        TerminalOutputCallback cb;
        {
            std::lock_guard<std::mutex> lk(sess->cb_mu);
            cb = sess->callback;
        }
        if (cb && !sess->stop_reader.load(std::memory_order_acquire)) {
            cb(sess->terminal_id, {}, true, exit_code);
        }
    });

    return true;
#else
    (void)terminal_id;
    (void)rows;
    (void)cols;
    (void)shell;
    (void)service_id;
    (void)persistent;
    (void)on_output;
    err_out = "POSIX PTY unsupported on this platform";
    return false;
#endif
}

bool TerminalService::attach_session(int32_t terminal_id, TerminalOutputCallback on_output,
                                     std::vector<uint8_t>& out_scrollback) {
    std::shared_ptr<Impl::Session> sess;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        auto it = impl_->sessions.find(terminal_id);
        if (it == impl_->sessions.end()) return false;
        sess = it->second;
    }
    std::lock_guard<std::mutex> lk(sess->cb_mu);
    sess->callback = std::move(on_output);
    out_scrollback = sess->scrollback;
    return true;
}

bool TerminalService::write_input(int32_t terminal_id, const uint8_t* data, size_t len) {
#if defined(__linux__) || defined(__APPLE__)
    std::shared_ptr<Impl::Session> sess;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        auto it = impl_->sessions.find(terminal_id);
        if (it == impl_->sessions.end()) return false;
        sess = it->second;
    }
    if (sess->master_fd < 0 || !sess->running.load(std::memory_order_acquire)) return false;
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::write(sess->master_fd, data + sent, len - sent);
        if (n > 0) {
            sent += static_cast<size_t>(n);
        } else if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        } else {
            return false;
        }
    }
    return true;
#else
    (void)terminal_id;
    (void)data;
    (void)len;
    return false;
#endif
}

bool TerminalService::resize(int32_t terminal_id, uint16_t rows, uint16_t cols) {
#if defined(__linux__) || defined(__APPLE__)
    std::shared_ptr<Impl::Session> sess;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        auto it = impl_->sessions.find(terminal_id);
        if (it == impl_->sessions.end()) return false;
        sess = it->second;
    }
    if (sess->master_fd < 0) return false;
    struct winsize ws{};
    ws.ws_row = rows > 0 ? rows : 24;
    ws.ws_col = cols > 0 ? cols : 80;
    if (::ioctl(sess->master_fd, TIOCSWINSZ, &ws) != 0) return false;
    sess->rows = ws.ws_row;
    sess->cols = ws.ws_col;
    return true;
#else
    (void)terminal_id;
    (void)rows;
    (void)cols;
    return false;
#endif
}

bool TerminalService::close_session(int32_t terminal_id) {
    std::shared_ptr<Impl::Session> sess;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        auto it = impl_->sessions.find(terminal_id);
        if (it == impl_->sessions.end()) return false;
        sess = std::move(it->second);
        impl_->sessions.erase(it);
    }
    sess->terminate_and_join();
    return true;
}

void TerminalService::on_connection_closed() {
    std::vector<std::shared_ptr<Impl::Session>> to_close;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        for (auto it = impl_->sessions.begin(); it != impl_->sessions.end();) {
            if (it->second->persistent) {
                std::lock_guard<std::mutex> clk(it->second->cb_mu);
                it->second->callback = nullptr;
                ++it;
            } else {
                to_close.push_back(std::move(it->second));
                it = impl_->sessions.erase(it);
            }
        }
    }
    for (auto& s : to_close) s->terminate_and_join();
}

void TerminalService::close_all() {
    std::vector<std::shared_ptr<Impl::Session>> all;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        for (auto& [id, s] : impl_->sessions) all.push_back(std::move(s));
        impl_->sessions.clear();
    }
    for (auto& s : all) s->terminate_and_join();
}

std::vector<TerminalSessionInfo> TerminalService::list_sessions() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    std::vector<TerminalSessionInfo> out;
    out.reserve(impl_->sessions.size());
    for (const auto& [id, s] : impl_->sessions) {
        TerminalSessionInfo info;
        info.terminal_id = s->terminal_id;
        info.service_id = s->service_id;
        info.shell = s->shell;
        info.rows = s->rows;
        info.cols = s->cols;
        info.child_pid = static_cast<int32_t>(s->child_pid);
        info.persistent = s->persistent;
        info.running = s->running.load(std::memory_order_acquire);
        out.push_back(std::move(info));
    }
    return out;
}

std::optional<TerminalSessionInfo> TerminalService::session_info(int32_t terminal_id) const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto it = impl_->sessions.find(terminal_id);
    if (it == impl_->sessions.end()) return std::nullopt;
    const auto& s = it->second;
    TerminalSessionInfo info;
    info.terminal_id = s->terminal_id;
    info.service_id = s->service_id;
    info.shell = s->shell;
    info.rows = s->rows;
    info.cols = s->cols;
    info.child_pid = static_cast<int32_t>(s->child_pid);
    info.persistent = s->persistent;
    info.running = s->running.load(std::memory_order_acquire);
    return info;
}

std::optional<hbb::TerminalResponse> TerminalService::handle_action(
    const hbb::TerminalAction& action, TerminalOutputCallback on_output) {
    hbb::TerminalResponse resp;
    switch (action.union_case()) {
        case hbb::TerminalAction::kOpen: {
            const auto& op = action.open();
            std::string err;
            const bool ok = open_session(op.terminal_id(), static_cast<uint16_t>(op.rows()),
                                         static_cast<uint16_t>(op.cols()), "", "",
                                         false, std::move(on_output), err);
            auto* opened = resp.mutable_opened();
            opened->set_terminal_id(op.terminal_id());
            opened->set_success(ok);
            opened->set_message(ok ? "ok" : err);
            if (auto info = session_info(op.terminal_id())) {
                opened->set_pid(static_cast<uint32_t>(std::max(0, info->child_pid)));
            }
            return resp;
        }
        case hbb::TerminalAction::kResize: {
            const auto& rz = action.resize();
            (void)resize(rz.terminal_id(), static_cast<uint16_t>(rz.rows()),
                         static_cast<uint16_t>(rz.cols()));
            return std::nullopt;
        }
        case hbb::TerminalAction::kData: {
            const auto& dt = action.data();
            const std::string& bytes = dt.data();
            (void)write_input(dt.terminal_id(),
                              reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
            return std::nullopt;
        }
        case hbb::TerminalAction::kClose: {
            const int32_t tid = action.close().terminal_id();
            (void)close_session(tid);
            auto* cl = resp.mutable_closed();
            cl->set_terminal_id(tid);
            cl->set_exit_code(0);
            return resp;
        }
        default:
            return std::nullopt;
    }
}

}  // namespace rustdesk::server
