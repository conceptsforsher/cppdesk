// SPDX-License-Identifier: AGPL-3.0-only
// port_forward.cpp — C++20 implementation of modern src/port_forward.rs and
// src/port_forward_mux.rs (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/port_forward.hpp>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>

namespace rustdesk::port_forward {

namespace {

constexpr size_t kMuxHeaderLen = 16;  // magic(2) + ver(1) + op(1) + sid(4) + param(4) + len(4)

void write_be32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

int dial_tcp(const std::string& host, uint16_t port) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* list = nullptr;
    const std::string port_str = std::to_string(port);
    if (::getaddrinfo(host.c_str(), port_str.c_str(), &hints, &list) != 0 || !list) {
        return -1;
    }
    int fd = -1;
    for (addrinfo* rp = list; rp; rp = rp->ai_next) {
        const int s = ::socket(rp->ai_family, rp->ai_socktype | SOCK_CLOEXEC, rp->ai_protocol);
        if (s < 0) continue;
        int one = 1;
        ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        if (::connect(s, rp->ai_addr, rp->ai_addrlen) == 0) {
            fd = s;
            break;
        }
        ::close(s);
    }
    ::freeaddrinfo(list);
    return fd;
}

bool send_all_fd(int fd, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

int bind_listen_tcp(const std::string& bind_ip, uint16_t port, uint16_t& out_port) {
    const bool is_v6 = (bind_ip.find(':') != std::string::npos);
    const int fd = ::socket(is_v6 ? AF_INET6 : AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    if (is_v6) {
        sockaddr_in6 sa{};
        sa.sin6_family = AF_INET6;
        sa.sin6_port = htons(port);
        if (::inet_pton(AF_INET6, bind_ip.c_str(), &sa.sin6_addr) != 1 ||
            ::bind(fd, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) != 0) {
            ::close(fd);
            return -1;
        }
        socklen_t len = sizeof(sa);
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&sa), &len) == 0) {
            out_port = ntohs(sa.sin6_port);
        }
    } else {
        sockaddr_in sa{};
        sa.sin_family = AF_INET;
        sa.sin_port = htons(port);
        if (::inet_pton(AF_INET, bind_ip.c_str(), &sa.sin_addr) != 1 ||
            ::bind(fd, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) != 0) {
            ::close(fd);
            return -1;
        }
        socklen_t len = sizeof(sa);
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&sa), &len) == 0) {
            out_port = ntohs(sa.sin_port);
        }
    }

    if (::listen(fd, 64) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

}  // namespace

// --- MuxFrame ----------------------------------------------------------------

std::vector<uint8_t> MuxFrame::encode() const {
    std::vector<uint8_t> out(kMuxHeaderLen + payload.size());
    out[0] = kMuxMagic0;
    out[1] = kMuxMagic1;
    out[2] = kMuxVersion;
    out[3] = static_cast<uint8_t>(op);
    write_be32(out.data() + 4, stream_id);
    write_be32(out.data() + 8, param);
    write_be32(out.data() + 12, static_cast<uint32_t>(payload.size()));
    if (!payload.empty()) {
        std::memcpy(out.data() + kMuxHeaderLen, payload.data(), payload.size());
    }
    return out;
}

std::optional<MuxFrame> MuxFrame::decode(const uint8_t* data, size_t len, size_t& consumed) {
    consumed = 0;
    if (!data || len < kMuxHeaderLen) return std::nullopt;
    if (data[0] != kMuxMagic0 || data[1] != kMuxMagic1 || data[2] != kMuxVersion) {
        return std::nullopt;
    }
    const uint32_t plen = read_be32(data + 12);
    if (plen > kMuxMaxPayload * 4 || kMuxHeaderLen + plen > len) {
        return std::nullopt;
    }
    MuxFrame f;
    f.op = static_cast<MuxOp>(data[3]);
    f.stream_id = read_be32(data + 4);
    f.param = read_be32(data + 8);
    if (plen > 0) {
        f.payload.assign(data + kMuxHeaderLen, data + kMuxHeaderLen + plen);
    }
    consumed = kMuxHeaderLen + plen;
    return f;
}

// --- PortForwardRule ---------------------------------------------------------

std::string PortForwardRule::to_string() const {
    return std::to_string(local_port) + ":" + remote_host + ":" + std::to_string(remote_port);
}

std::optional<PortForwardRule> PortForwardRule::parse(const std::string& spec) {
    // Format: local_port:remote_host:remote_port (supports [ipv6])
    const size_t c1 = spec.find(':');
    if (c1 == std::string::npos) return std::nullopt;
    const size_t c2 = spec.rfind(':');
    if (c2 == c1 || c2 + 1 >= spec.size()) return std::nullopt;
    try {
        const long lp = std::stol(spec.substr(0, c1));
        const long rp = std::stol(spec.substr(c2 + 1));
        if (lp < 0 || lp > 65535 || rp <= 0 || rp > 65535) return std::nullopt;
        std::string host = spec.substr(c1 + 1, c2 - c1 - 1);
        if (host.empty()) host = "127.0.0.1";
        if (host.size() >= 2 && host.front() == '[' && host.back() == ']') {
            host = host.substr(1, host.size() - 2);
        }
        PortForwardRule r;
        r.local_port = static_cast<uint16_t>(lp);
        r.remote_host = host;
        r.remote_port = static_cast<uint16_t>(rp);
        r.is_rdp = (rp == 3389);
        return r;
    } catch (...) {
        return std::nullopt;
    }
}

// --- PortForwardMux ----------------------------------------------------------

struct PortForwardMux::Impl {
    struct StreamInfo {
        bool open = true;
        uint32_t send_window = kMuxDefaultWindow;
    };

    FrameSink sink;
    bool is_client = true;
    mutable std::mutex mu;
    uint32_t next_id = 1;
    std::unordered_map<uint32_t, StreamInfo> streams;
    std::vector<uint8_t> rx_buf;
    MuxStats stats{};
    OpenHandler on_open;
    DataHandler on_data;
    CloseHandler on_close;

    bool emit_frame(const MuxFrame& f) {
        if (!sink) return false;
        return sink(f.encode());
    }
};

PortForwardMux::PortForwardMux(FrameSink sink, bool is_client)
    : impl_(std::make_unique<Impl>()) {
    impl_->sink = std::move(sink);
    impl_->is_client = is_client;
    impl_->next_id = is_client ? 1u : 2u;  // Odd for client, even for server
}

PortForwardMux::~PortForwardMux() = default;

void PortForwardMux::set_open_handler(OpenHandler handler) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->on_open = std::move(handler);
}

void PortForwardMux::set_data_handler(DataHandler handler) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->on_data = std::move(handler);
}

void PortForwardMux::set_close_handler(CloseHandler handler) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->on_close = std::move(handler);
}

uint32_t PortForwardMux::open_stream(const std::string& target_host, uint16_t target_port) {
    uint32_t sid = 0;
    MuxFrame f;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        sid = impl_->next_id;
        impl_->next_id += 2;
        impl_->streams[sid] = Impl::StreamInfo{true, kMuxDefaultWindow};
        ++impl_->stats.streams_opened;
        impl_->stats.active_streams = impl_->streams.size();

        f.op = MuxOp::Open;
        f.stream_id = sid;
        f.param = target_port;
        f.payload.assign(target_host.begin(), target_host.end());
    }
    impl_->emit_frame(f);
    return sid;
}

bool PortForwardMux::send_data(uint32_t stream_id, const uint8_t* data, size_t len) {
    size_t off = 0;
    while (off < len || len == 0) {
        const size_t chunk = std::min(kMuxMaxPayload, len - off);
        MuxFrame f;
        f.op = MuxOp::Data;
        f.stream_id = stream_id;
        if (chunk > 0) {
            f.payload.assign(data + off, data + off + chunk);
        }
        {
            std::lock_guard<std::mutex> lk(impl_->mu);
            auto it = impl_->streams.find(stream_id);
            if (it == impl_->streams.end() || !it->second.open) return false;
            if (it->second.send_window >= chunk) {
                it->second.send_window -= static_cast<uint32_t>(chunk);
            } else {
                it->second.send_window = 0;
            }
            impl_->stats.bytes_tx += chunk;
        }
        if (!impl_->emit_frame(f)) return false;
        off += chunk;
        if (len == 0) break;
    }
    return true;
}

bool PortForwardMux::send_window_update(uint32_t stream_id, uint32_t delta) {
    MuxFrame f;
    f.op = MuxOp::WindowUpdate;
    f.stream_id = stream_id;
    f.param = delta;
    return impl_->emit_frame(f);
}

bool PortForwardMux::close_stream(uint32_t stream_id) {
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        auto it = impl_->streams.find(stream_id);
        if (it != impl_->streams.end()) {
            impl_->streams.erase(it);
            ++impl_->stats.streams_closed;
            impl_->stats.active_streams = impl_->streams.size();
        }
    }
    MuxFrame f;
    f.op = MuxOp::Close;
    f.stream_id = stream_id;
    return impl_->emit_frame(f);
}

bool PortForwardMux::send_ping(uint32_t nonce) {
    MuxFrame f;
    f.op = MuxOp::Ping;
    f.param = nonce;
    return impl_->emit_frame(f);
}

size_t PortForwardMux::feed_bytes(const uint8_t* data, size_t len) {
    std::vector<MuxFrame> frames;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (data && len > 0) {
            impl_->rx_buf.insert(impl_->rx_buf.end(), data, data + len);
        }
        size_t pos = 0;
        while (pos < impl_->rx_buf.size()) {
            size_t consumed = 0;
            auto f = MuxFrame::decode(impl_->rx_buf.data() + pos, impl_->rx_buf.size() - pos,
                                      consumed);
            if (!f.has_value()) break;
            pos += consumed;
            frames.push_back(std::move(*f));
        }
        if (pos > 0) {
            impl_->rx_buf.erase(impl_->rx_buf.begin(),
                                impl_->rx_buf.begin() + static_cast<std::ptrdiff_t>(pos));
        }
    }

    for (const auto& f : frames) {
        if (f.op == MuxOp::Ping) {
            MuxFrame pong;
            pong.op = MuxOp::Pong;
            pong.param = f.param;
            impl_->emit_frame(pong);
        } else if (f.op == MuxOp::Open) {
            const std::string host(f.payload.begin(), f.payload.end());
            const uint16_t port = static_cast<uint16_t>(f.param & 0xFFFFu);
            OpenHandler oh;
            {
                std::lock_guard<std::mutex> lk(impl_->mu);
                impl_->streams[f.stream_id] = Impl::StreamInfo{true, kMuxDefaultWindow};
                ++impl_->stats.streams_opened;
                impl_->stats.active_streams = impl_->streams.size();
                oh = impl_->on_open;
            }
            bool ok = true;
            if (oh) ok = oh(f.stream_id, host, port);
            MuxFrame ack;
            ack.op = ok ? MuxOp::OpenAck : MuxOp::Close;
            ack.stream_id = f.stream_id;
            ack.param = ok ? 0u : 1u;
            impl_->emit_frame(ack);
            if (!ok) {
                std::lock_guard<std::mutex> lk(impl_->mu);
                impl_->streams.erase(f.stream_id);
                impl_->stats.active_streams = impl_->streams.size();
            }
        } else if (f.op == MuxOp::Data) {
            DataHandler dh;
            {
                std::lock_guard<std::mutex> lk(impl_->mu);
                impl_->stats.bytes_rx += f.payload.size();
                dh = impl_->on_data;
            }
            if (dh) dh(f.stream_id, f.payload);
            if (f.payload.size() >= kMuxMaxPayload / 2) {
                send_window_update(f.stream_id, static_cast<uint32_t>(f.payload.size()));
            }
        } else if (f.op == MuxOp::WindowUpdate) {
            std::lock_guard<std::mutex> lk(impl_->mu);
            auto it = impl_->streams.find(f.stream_id);
            if (it != impl_->streams.end()) {
                it->second.send_window += f.param;
            }
        } else if (f.op == MuxOp::Close) {
            CloseHandler ch;
            {
                std::lock_guard<std::mutex> lk(impl_->mu);
                if (impl_->streams.erase(f.stream_id) > 0) {
                    ++impl_->stats.streams_closed;
                    impl_->stats.active_streams = impl_->streams.size();
                }
                ch = impl_->on_close;
            }
            if (ch) ch(f.stream_id);
        }
    }
    return frames.size();
}

bool PortForwardMux::is_stream_open(uint32_t stream_id) const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto it = impl_->streams.find(stream_id);
    return it != impl_->streams.end() && it->second.open;
}

uint32_t PortForwardMux::stream_send_window(uint32_t stream_id) const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto it = impl_->streams.find(stream_id);
    return it == impl_->streams.end() ? 0 : it->second.send_window;
}

MuxStats PortForwardMux::stats() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->stats;
}

// --- TcpPortForwarder --------------------------------------------------------

struct TcpPortForwarder::Impl {
    int listen_fd = -1;
    uint16_t bound_port = 0;
    std::atomic<bool> running{false};
    std::atomic<uint64_t> total_conns{0};
    std::thread accept_thread;
    std::mutex mu;
    std::unordered_map<uint32_t, int> stream_to_fd;
    std::vector<std::thread> workers;

    void stop() {
        running.store(false, std::memory_order_release);
        if (listen_fd >= 0) {
            ::shutdown(listen_fd, SHUT_RDWR);
            ::close(listen_fd);
            listen_fd = -1;
        }
        if (accept_thread.joinable()) accept_thread.join();
        {
            std::lock_guard<std::mutex> lk(mu);
            for (auto& [sid, fd] : stream_to_fd) {
                ::shutdown(fd, SHUT_RDWR);
                ::close(fd);
            }
            stream_to_fd.clear();
        }
        for (auto& w : workers) {
            if (w.joinable()) w.join();
        }
        workers.clear();
    }
};

TcpPortForwarder::TcpPortForwarder() : impl_(std::make_unique<Impl>()) {}
TcpPortForwarder::~TcpPortForwarder() { stop(); }

bool TcpPortForwarder::start_via_mux(const std::string& bind_ip, uint16_t local_port,
                                     const std::string& remote_host, uint16_t remote_port,
                                     PortForwardMux& mux) {
    stop();
    uint16_t port = 0;
    const int lfd = bind_listen_tcp(bind_ip, local_port, port);
    if (lfd < 0) return false;

    impl_->listen_fd = lfd;
    impl_->bound_port = port;
    impl_->running.store(true, std::memory_order_release);

    mux.set_data_handler([this](uint32_t sid, const std::vector<uint8_t>& data) {
        int fd = -1;
        {
            std::lock_guard<std::mutex> lk(impl_->mu);
            auto it = impl_->stream_to_fd.find(sid);
            if (it != impl_->stream_to_fd.end()) fd = it->second;
        }
        if (fd >= 0 && !data.empty()) {
            (void)send_all_fd(fd, data.data(), data.size());
        }
    });

    mux.set_close_handler([this](uint32_t sid) {
        int fd = -1;
        {
            std::lock_guard<std::mutex> lk(impl_->mu);
            auto it = impl_->stream_to_fd.find(sid);
            if (it != impl_->stream_to_fd.end()) {
                fd = it->second;
                impl_->stream_to_fd.erase(it);
            }
        }
        if (fd >= 0) {
            ::shutdown(fd, SHUT_RDWR);
            ::close(fd);
        }
    });

    impl_->accept_thread = std::thread([this, remote_host, remote_port, &mux]() {
        while (impl_->running.load(std::memory_order_acquire)) {
            pollfd pfd{impl_->listen_fd, POLLIN, 0};
            if (::poll(&pfd, 1, 50) <= 0) continue;
            const int cfd = ::accept4(impl_->listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
            if (cfd < 0) continue;
            ++impl_->total_conns;
            const uint32_t sid = mux.open_stream(remote_host, remote_port);
            {
                std::lock_guard<std::mutex> lk(impl_->mu);
                impl_->stream_to_fd[sid] = cfd;
            }
            impl_->workers.emplace_back([this, sid, cfd, &mux]() {
                uint8_t buf[16384];
                while (impl_->running.load(std::memory_order_acquire)) {
                    pollfd rp{cfd, POLLIN, 0};
                    const int prc = ::poll(&rp, 1, 50);
                    if (prc == 0) continue;
                    if (prc < 0) break;
                    const ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    if (!mux.send_data(sid, buf, static_cast<size_t>(n))) break;
                }
                mux.close_stream(sid);
                std::lock_guard<std::mutex> lk(impl_->mu);
                auto it = impl_->stream_to_fd.find(sid);
                if (it != impl_->stream_to_fd.end()) {
                    ::close(it->second);
                    impl_->stream_to_fd.erase(it);
                }
            });
        }
    });
    return true;
}

bool TcpPortForwarder::start_direct(const std::string& bind_ip, uint16_t local_port,
                                    const std::string& remote_host, uint16_t remote_port) {
    stop();
    uint16_t port = 0;
    const int lfd = bind_listen_tcp(bind_ip, local_port, port);
    if (lfd < 0) return false;

    impl_->listen_fd = lfd;
    impl_->bound_port = port;
    impl_->running.store(true, std::memory_order_release);

    impl_->accept_thread = std::thread([this, remote_host, remote_port]() {
        while (impl_->running.load(std::memory_order_acquire)) {
            pollfd pfd{impl_->listen_fd, POLLIN, 0};
            if (::poll(&pfd, 1, 50) <= 0) continue;
            const int cfd = ::accept4(impl_->listen_fd, nullptr, nullptr, SOCK_CLOEXEC);
            if (cfd < 0) continue;
            const int rfd = dial_tcp(remote_host, remote_port);
            if (rfd < 0) {
                ::close(cfd);
                continue;
            }
            ++impl_->total_conns;
            impl_->workers.emplace_back([this, cfd, rfd]() {
                uint8_t buf[16384];
                while (impl_->running.load(std::memory_order_acquire)) {
                    pollfd pfds[2] = {{cfd, POLLIN, 0}, {rfd, POLLIN, 0}};
                    const int prc = ::poll(pfds, 2, 50);
                    if (prc == 0) continue;
                    if (prc < 0) break;
                    if (pfds[0].revents & POLLIN) {
                        const ssize_t n = ::recv(cfd, buf, sizeof(buf), 0);
                        if (n <= 0 || !send_all_fd(rfd, buf, static_cast<size_t>(n))) break;
                    }
                    if (pfds[1].revents & POLLIN) {
                        const ssize_t n = ::recv(rfd, buf, sizeof(buf), 0);
                        if (n <= 0 || !send_all_fd(cfd, buf, static_cast<size_t>(n))) break;
                    }
                    if ((pfds[0].revents | pfds[1].revents) & (POLLHUP | POLLERR)) break;
                }
                ::close(cfd);
                ::close(rfd);
            });
        }
    });
    return true;
}

void TcpPortForwarder::stop() { impl_->stop(); }
bool TcpPortForwarder::is_running() const { return impl_->running.load(std::memory_order_acquire); }
uint16_t TcpPortForwarder::bound_port() const { return impl_->bound_port; }
uint64_t TcpPortForwarder::total_connections() const {
    return impl_->total_conns.load(std::memory_order_acquire);
}

// --- MuxTcpTargetBridge ------------------------------------------------------

struct MuxTcpTargetBridge::Impl {
    PortForwardMux& mux;
    std::atomic<bool> stop_flag{false};
    mutable std::mutex mu;
    std::unordered_map<uint32_t, int> targets;
    std::vector<std::thread> readers;

    explicit Impl(PortForwardMux& m) : mux(m) {}

    void stop_all() {
        stop_flag.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(mu);
            for (auto& [sid, fd] : targets) {
                ::shutdown(fd, SHUT_RDWR);
                ::close(fd);
            }
            targets.clear();
        }
        for (auto& t : readers) {
            if (t.joinable()) t.join();
        }
        readers.clear();
    }
};

MuxTcpTargetBridge::MuxTcpTargetBridge(PortForwardMux& mux) : impl_(std::make_unique<Impl>(mux)) {}
MuxTcpTargetBridge::~MuxTcpTargetBridge() { stop_all(); }

void MuxTcpTargetBridge::attach() {
    impl_->mux.set_open_handler(
        [this](uint32_t sid, const std::string& host, uint16_t port) -> bool {
            const int fd = dial_tcp(host, port);
            if (fd < 0) return false;
            {
                std::lock_guard<std::mutex> lk(impl_->mu);
                impl_->targets[sid] = fd;
            }
            impl_->readers.emplace_back([this, sid, fd]() {
                uint8_t buf[16384];
                while (!impl_->stop_flag.load(std::memory_order_acquire)) {
                    pollfd pfd{fd, POLLIN, 0};
                    const int prc = ::poll(&pfd, 1, 50);
                    if (prc == 0) continue;
                    if (prc < 0) break;
                    const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    if (!impl_->mux.send_data(sid, buf, static_cast<size_t>(n))) break;
                }
                impl_->mux.close_stream(sid);
                std::lock_guard<std::mutex> lk(impl_->mu);
                auto it = impl_->targets.find(sid);
                if (it != impl_->targets.end()) {
                    ::close(it->second);
                    impl_->targets.erase(it);
                }
            });
            return true;
        });

    impl_->mux.set_data_handler([this](uint32_t sid, const std::vector<uint8_t>& data) {
        int fd = -1;
        {
            std::lock_guard<std::mutex> lk(impl_->mu);
            auto it = impl_->targets.find(sid);
            if (it != impl_->targets.end()) fd = it->second;
        }
        if (fd >= 0 && !data.empty()) {
            (void)send_all_fd(fd, data.data(), data.size());
        }
    });

    impl_->mux.set_close_handler([this](uint32_t sid) {
        int fd = -1;
        {
            std::lock_guard<std::mutex> lk(impl_->mu);
            auto it = impl_->targets.find(sid);
            if (it != impl_->targets.end()) {
                fd = it->second;
                impl_->targets.erase(it);
            }
        }
        if (fd >= 0) {
            ::shutdown(fd, SHUT_RDWR);
            ::close(fd);
        }
    });
}

void MuxTcpTargetBridge::stop_all() { impl_->stop_all(); }

size_t MuxTcpTargetBridge::active_targets() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->targets.size();
}

}  // namespace rustdesk::port_forward
