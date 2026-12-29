// SPDX-License-Identifier: AGPL-3.0-only
// drm_ipc.cpp — C++20 implementation of modern src/server/drm_capturer.rs and
// src/ipc/drm.rs (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/server/drm_ipc.hpp>

#include <rustdesk/ipc_auth.hpp>

#if defined(__linux__)
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#if defined(CPPDESK_HAS_LIBDRM)
#include <xf86drm.h>
#include <xf86drmMode.h>
#endif
#endif

#include <atomic>
#include <cstring>
#include <thread>

namespace rustdesk::server {

namespace {

constexpr uint32_t kDrmIpcMagic = 0x44524D31u;  // "DRM1"

struct WireReq {
    uint32_t magic = kDrmIpcMagic;
    uint32_t display_index = 0;
};

struct WireResp {
    uint32_t magic = kDrmIpcMagic;
    uint32_t ok = 0;
    uint32_t has_memfd = 0;
    DrmFrameMeta meta{};
};

#if defined(__linux__)
bool send_with_optional_fd(int sock, const void* buf, size_t len, int pass_fd) {
    struct iovec iov{};
    iov.iov_base = const_cast<void*>(buf);
    iov.iov_len = len;
    struct msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;

    alignas(struct cmsghdr) char cbuf[CMSG_SPACE(sizeof(int))]{};
    if (pass_fd >= 0) {
        msg.msg_control = cbuf;
        msg.msg_controllen = sizeof(cbuf);
        struct cmsghdr* cm = CMSG_FIRSTHDR(&msg);
        cm->cmsg_level = SOL_SOCKET;
        cm->cmsg_type = SCM_RIGHTS;
        cm->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(cm), &pass_fd, sizeof(int));
    }
    return ::sendmsg(sock, &msg, MSG_NOSIGNAL) == static_cast<ssize_t>(len);
}

bool recv_with_optional_fd(int sock, void* buf, size_t len, int& out_fd) {
    out_fd = -1;
    struct iovec iov{};
    iov.iov_base = buf;
    iov.iov_len = len;
    struct msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;

    alignas(struct cmsghdr) char cbuf[CMSG_SPACE(sizeof(int))]{};
    msg.msg_control = cbuf;
    msg.msg_controllen = sizeof(cbuf);

    const ssize_t n = ::recvmsg(sock, &msg, MSG_WAITALL);
    if (n != static_cast<ssize_t>(len)) return false;

    for (struct cmsghdr* cm = CMSG_FIRSTHDR(&msg); cm != nullptr; cm = CMSG_NXTHDR(&msg, cm)) {
        if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS &&
            cm->cmsg_len >= CMSG_LEN(sizeof(int))) {
            std::memcpy(&out_fd, CMSG_DATA(cm), sizeof(int));
            break;
        }
    }
    return true;
}

bool send_all(int fd, const uint8_t* p, size_t n) {
    size_t off = 0;
    while (off < n) {
        const ssize_t w = ::send(fd, p + off, n - off, MSG_NOSIGNAL);
        if (w <= 0) return false;
        off += static_cast<size_t>(w);
    }
    return true;
}

bool recv_all(int fd, uint8_t* p, size_t n) {
    size_t off = 0;
    while (off < n) {
        const ssize_t r = ::recv(fd, p + off, n - off, 0);
        if (r <= 0) return false;
        off += static_cast<size_t>(r);
    }
    return true;
}
#endif

}  // namespace

std::vector<DrmConnectorDisplay> probe_drm_displays() {
    std::vector<DrmConnectorDisplay> out;
#if defined(__linux__) && defined(CPPDESK_HAS_LIBDRM)
    std::error_code ec;
    if (!std::filesystem::exists("/dev/dri", ec)) return out;
    for (const auto& entry : std::filesystem::directory_iterator("/dev/dri", ec)) {
        const std::string name = entry.path().filename().string();
        if (name.rfind("card", 0) != 0) continue;
        const int fd = ::open(entry.path().c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;

        drmModeRes* res = drmModeGetResources(fd);
        if (res) {
            for (int i = 0; i < res->count_connectors; ++i) {
                drmModeConnector* conn = drmModeGetConnector(fd, res->connectors[i]);
                if (!conn) continue;
                if (conn->connection == DRM_MODE_CONNECTED && conn->encoder_id != 0) {
                    drmModeEncoder* enc = drmModeGetEncoder(fd, conn->encoder_id);
                    if (enc && enc->crtc_id != 0) {
                        drmModeCrtc* crtc = drmModeGetCrtc(fd, enc->crtc_id);
                        if (crtc && crtc->mode_valid) {
                            DrmConnectorDisplay d;
                            d.card_path = entry.path().string();
                            d.connector_id = conn->connector_id;
                            d.crtc_id = crtc->crtc_id;
                            d.fb_id = crtc->buffer_id;
                            d.x = static_cast<int32_t>(crtc->x);
                            d.y = static_cast<int32_t>(crtc->y);
                            d.width = crtc->width;
                            d.height = crtc->height;
                            d.refresh_hz = crtc->mode.vrefresh > 0 ? crtc->mode.vrefresh : 60;
                            d.name = name + "-conn-" + std::to_string(conn->connector_id);
                            out.push_back(std::move(d));
                        }
                        if (crtc) drmModeFreeCrtc(crtc);
                    }
                    if (enc) drmModeFreeEncoder(enc);
                }
                drmModeFreeConnector(conn);
            }
            drmModeFreeResources(res);
        }
        ::close(fd);
    }
#endif
    return out;
}

struct DrmIpcServer::Impl {
    int listen_fd = -1;
    std::filesystem::path sock_path;
    FrameProviderFn provider;
    bool require_same_exe = false;
    std::atomic<bool> running{false};
    std::atomic<uint64_t> served{0};
    std::thread accept_thread;
};

DrmIpcServer::DrmIpcServer() : impl_(std::make_unique<Impl>()) {}
DrmIpcServer::~DrmIpcServer() { stop(); }

bool DrmIpcServer::start(const std::filesystem::path& socket_path, FrameProviderFn provider,
                         bool require_same_exe) {
#if !defined(__linux__)
    (void)socket_path;
    (void)provider;
    (void)require_same_exe;
    return false;
#else
    if (impl_->running.load(std::memory_order_acquire)) return true;

    std::error_code ec;
    std::filesystem::remove(socket_path, ec);

    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::string sp = socket_path.string();
    if (sp.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        return false;
    }
    std::strncpy(addr.sun_path, sp.c_str(), sizeof(addr.sun_path) - 1);

    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(fd, 8) != 0) {
        ::close(fd);
        return false;
    }

    impl_->listen_fd = fd;
    impl_->sock_path = socket_path;
    impl_->provider = std::move(provider);
    impl_->require_same_exe = require_same_exe;
    impl_->running.store(true, std::memory_order_release);

    impl_->accept_thread = std::thread([this]() {
        while (impl_->running.load(std::memory_order_acquire)) {
            struct pollfd pfd{impl_->listen_fd, POLLIN, 0};
            if (::poll(&pfd, 1, 50) <= 0) continue;
            const int cfd = ::accept(impl_->listen_fd, nullptr, nullptr);
            if (cfd < 0) continue;

            // Fail-closed kernel SO_PEERCRED + optional executable authentication!
            const auto verdict = ipc::auth::verify_unix_ipc_peer(
                cfd, ipc::auth::IpcChannelKind::DrmCapture, std::nullopt, impl_->require_same_exe);
            if (!verdict.allowed) {
                ::close(cfd);
                continue;
            }

            while (impl_->running.load(std::memory_order_acquire)) {
                struct pollfd cpfd{cfd, POLLIN, 0};
                const int pr = ::poll(&cpfd, 1, 50);
                if (pr < 0) break;
                if (pr == 0) continue;

                WireReq req{};
                if (!recv_all(cfd, reinterpret_cast<uint8_t*>(&req), sizeof(req)) ||
                    req.magic != kDrmIpcMagic) {
                    break;
                }

                WireResp resp{};
                auto frame = impl_->provider ? impl_->provider(req.display_index) : std::nullopt;
                if (!frame.has_value() || frame->pixels.empty()) {
                    resp.ok = 0;
                    (void)send_with_optional_fd(cfd, &resp, sizeof(resp), -1);
                    continue;
                }

                resp.ok = 1;
                resp.meta = frame->meta;
                resp.meta.byte_len = static_cast<uint32_t>(frame->pixels.size());

                // Zero-copy transfer via Linux memfd_create + SCM_RIGHTS!
                int mfd = ::memfd_create("cppdesk_drm_frame", MFD_CLOEXEC);
                if (mfd >= 0 &&
                    ::ftruncate(mfd, static_cast<off_t>(frame->pixels.size())) == 0) {
                    void* mapped = ::mmap(nullptr, frame->pixels.size(), PROT_READ | PROT_WRITE,
                                          MAP_SHARED, mfd, 0);
                    if (mapped != MAP_FAILED) {
                        std::memcpy(mapped, frame->pixels.data(), frame->pixels.size());
                        ::munmap(mapped, frame->pixels.size());
                        resp.has_memfd = 1;
                        (void)send_with_optional_fd(cfd, &resp, sizeof(resp), mfd);
                        ::close(mfd);
                        ++impl_->served;
                        continue;
                    }
                }
                if (mfd >= 0) ::close(mfd);

                // Inline fallback if memfd unavailable.
                resp.has_memfd = 0;
                if (send_with_optional_fd(cfd, &resp, sizeof(resp), -1) &&
                    send_all(cfd, frame->pixels.data(), frame->pixels.size())) {
                    ++impl_->served;
                }
            }
            ::close(cfd);
        }
    });
    return true;
#endif
}

void DrmIpcServer::stop() {
    if (!impl_->running.exchange(false, std::memory_order_acq_rel)) return;
#if defined(__linux__)
    if (impl_->listen_fd >= 0) {
        ::shutdown(impl_->listen_fd, SHUT_RDWR);
        ::close(impl_->listen_fd);
        impl_->listen_fd = -1;
    }
#endif
    if (impl_->accept_thread.joinable()) impl_->accept_thread.join();
    std::error_code ec;
    if (!impl_->sock_path.empty()) std::filesystem::remove(impl_->sock_path, ec);
}

bool DrmIpcServer::is_running() const { return impl_->running.load(std::memory_order_acquire); }
uint64_t DrmIpcServer::frames_served() const { return impl_->served.load(std::memory_order_acquire); }

DrmIpcClient::~DrmIpcClient() { disconnect(); }

bool DrmIpcClient::connect(const std::filesystem::path& socket_path) {
    disconnect();
#if !defined(__linux__)
    (void)socket_path;
    return false;
#else
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::string sp = socket_path.string();
    if (sp.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        return false;
    }
    std::strncpy(addr.sun_path, sp.c_str(), sizeof(addr.sun_path) - 1);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return false;
    }
    fd_ = fd;
    return true;
#endif
}

void DrmIpcClient::disconnect() {
#if defined(__linux__)
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
#endif
}

std::optional<DrmCapturedFrame> DrmIpcClient::request_frame(uint32_t display_idx) {
#if !defined(__linux__)
    (void)display_idx;
    return std::nullopt;
#else
    if (fd_ < 0) return std::nullopt;
    WireReq req{};
    req.display_index = display_idx;
    if (!send_all(fd_, reinterpret_cast<const uint8_t*>(&req), sizeof(req))) return std::nullopt;

    WireResp resp{};
    int mfd = -1;
    if (!recv_with_optional_fd(fd_, &resp, sizeof(resp), mfd) ||
        resp.magic != kDrmIpcMagic || resp.ok == 0 || resp.meta.byte_len == 0) {
        if (mfd >= 0) ::close(mfd);
        return std::nullopt;
    }

    DrmCapturedFrame out;
    out.meta = resp.meta;
    out.pixels.resize(resp.meta.byte_len);

    if (resp.has_memfd && mfd >= 0) {
        void* mapped = ::mmap(nullptr, resp.meta.byte_len, PROT_READ, MAP_SHARED, mfd, 0);
        ::close(mfd);
        if (mapped == MAP_FAILED) return std::nullopt;
        std::memcpy(out.pixels.data(), mapped, resp.meta.byte_len);
        ::munmap(mapped, resp.meta.byte_len);
        return out;
    }
    if (mfd >= 0) ::close(mfd);
    if (!recv_all(fd_, out.pixels.data(), out.pixels.size())) return std::nullopt;
    return out;
#endif
}

}  // namespace rustdesk::server
