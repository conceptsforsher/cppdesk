// SPDX-License-Identifier: AGPL-3.0-only
// port_forward_mux.cpp — C++20 implementation of modern src/port_forward_mux.rs
// and src/server/port_forward_mux.rs (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/port_forward_mux.hpp>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <thread>

namespace rustdesk::port_forward {

ChannelFlowControl::ChannelFlowControl(uint32_t initial_window)
    : initial_window_(std::max<uint32_t>(4096, initial_window)) {}

void ChannelFlowControl::set_peer_window(uint32_t window) {
    send_window_ = (window > 0) ? window : initial_window_;
}

void ChannelFlowControl::on_peer_window_update(uint32_t delta) {
    const uint64_t next = static_cast<uint64_t>(send_window_) + static_cast<uint64_t>(delta);
    send_window_ = static_cast<uint32_t>(std::min<uint64_t>(next, 64ULL * 1024ULL * 1024ULL));
}

uint32_t ChannelFlowControl::consume_send_window(uint32_t requested) {
    const uint32_t granted = std::min(requested, send_window_);
    send_window_ -= granted;
    return granted;
}

uint32_t ChannelFlowControl::record_received_bytes(uint32_t n) {
    recv_unacked_ += n;
    const uint32_t threshold = std::max<uint32_t>(2048, initial_window_ / 2);
    if (recv_unacked_ >= threshold) {
        const uint32_t delta = recv_unacked_;
        recv_unacked_ = 0;
        return delta;
    }
    return 0;
}

struct PortForwardMuxClient::Impl {
    SendProtoFn sender;
    uint32_t initial_window = kDefaultChannelWindow;
    std::atomic<bool> stop{false};
    std::atomic<int32_t> next_channel_id{1};

    struct Channel {
        int32_t id = 0;
        int fd = -1;
        std::string remote_host;
        uint16_t remote_port = 0;
        std::mutex mu;
        std::condition_variable cv;
        bool opened = false;
        bool open_failed = false;
        bool closed = false;
        ChannelFlowControl flow;
        uint64_t bytes_tx = 0;
        uint64_t bytes_rx = 0;
        uint64_t wu_sent = 0;
        uint64_t wu_rx = 0;
        std::thread reader_thread;

        explicit Channel(uint32_t win) : flow(win) {}
        ~Channel() {
            {
                std::lock_guard<std::mutex> lk(mu);
                closed = true;
            }
            cv.notify_all();
            if (fd >= 0) {
                ::shutdown(fd, SHUT_RDWR);
                ::close(fd);
                fd = -1;
            }
            if (reader_thread.joinable()) reader_thread.join();
        }
    };

    struct Listener {
        int listen_fd = -1;
        uint16_t local_port = 0;
        std::string remote_host;
        uint16_t remote_port = 0;
        std::thread accept_thread;
    };

    mutable std::mutex mu;
    std::unordered_map<int32_t, std::shared_ptr<Channel>> channels;
    std::vector<std::unique_ptr<Listener>> listeners;

    bool send_proto(const hbb::Message& m) {
        SendProtoFn fn;
        {
            std::lock_guard<std::mutex> lk(mu);
            fn = sender;
        }
        return fn ? fn(m) : false;
    }

    void spawn_channel_for_fd(int cfd, const std::string& rhost, uint16_t rport) {
        int one = 1;
        ::setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        const int fl = ::fcntl(cfd, F_GETFL, 0);
        ::fcntl(cfd, F_SETFL, fl | O_NONBLOCK);

        const int32_t cid = next_channel_id.fetch_add(1, std::memory_order_acq_rel);
        auto ch = std::make_shared<Channel>(initial_window);
        ch->id = cid;
        ch->fd = cfd;
        ch->remote_host = rhost;
        ch->remote_port = rport;

        {
            std::lock_guard<std::mutex> lk(mu);
            channels[cid] = ch;
        }

        hbb::Message open_msg;
        auto* op = open_msg.mutable_port_forward_channel()->mutable_open();
        op->set_channel_id(cid);
        op->set_host(rhost);
        op->set_port(static_cast<int32_t>(rport));
        op->set_window(initial_window);
        if (!send_proto(open_msg)) {
            std::lock_guard<std::mutex> lk(mu);
            channels.erase(cid);
            return;
        }

        ch->reader_thread = std::thread([this, ch]() {
            // Wait until server sends PortForwardOpened.
            {
                std::unique_lock<std::mutex> lk(ch->mu);
                ch->cv.wait_for(lk, std::chrono::seconds(5), [&]() {
                    return ch->opened || ch->open_failed || ch->closed ||
                           stop.load(std::memory_order_acquire);
                });
                if (!ch->opened || ch->open_failed || ch->closed ||
                    stop.load(std::memory_order_acquire)) {
                    return;
                }
            }

            uint8_t buf[16384];
            while (!stop.load(std::memory_order_acquire)) {
                uint32_t allow = 0;
                {
                    std::unique_lock<std::mutex> lk(ch->mu);
                    if (ch->closed) break;
                    allow = ch->flow.available_send_window();
                    if (allow == 0) {
                        ch->cv.wait_for(lk, std::chrono::milliseconds(50), [&]() {
                            return ch->closed || stop.load(std::memory_order_acquire) ||
                                   ch->flow.available_send_window() > 0;
                        });
                        continue;
                    }
                }

                struct pollfd pfd{ch->fd, POLLIN, 0};
                const int prc = ::poll(&pfd, 1, 50);
                if (prc < 0) break;
                if (prc == 0) continue;

                const size_t to_read =
                    std::min<size_t>(sizeof(buf), static_cast<size_t>(allow));
                const ssize_t n = ::recv(ch->fd, buf, to_read, 0);
                if (n <= 0) {
                    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
                    break;
                }

                {
                    std::lock_guard<std::mutex> lk(ch->mu);
                    (void)ch->flow.consume_send_window(static_cast<uint32_t>(n));
                    ch->bytes_tx += static_cast<uint64_t>(n);
                }

                hbb::Message dm;
                auto* d = dm.mutable_port_forward_channel()->mutable_data();
                d->set_channel_id(ch->id);
                d->set_data(buf, static_cast<size_t>(n));
                if (!send_proto(dm)) break;
            }

            bool need_close_msg = false;
            {
                std::lock_guard<std::mutex> lk(ch->mu);
                if (!ch->closed) {
                    ch->closed = true;
                    need_close_msg = true;
                }
            }
            if (need_close_msg && !stop.load(std::memory_order_acquire)) {
                hbb::Message cm;
                cm.mutable_port_forward_channel()->mutable_close()->set_channel_id(ch->id);
                (void)send_proto(cm);
            }
        });
    }
};

PortForwardMuxClient::PortForwardMuxClient(SendProtoFn sender, uint32_t initial_window)
    : impl_(std::make_unique<Impl>()) {
    impl_->sender = std::move(sender);
    impl_->initial_window = initial_window;
}

PortForwardMuxClient::~PortForwardMuxClient() { stop_all(); }

void PortForwardMuxClient::set_sender(SendProtoFn sender) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->sender = std::move(sender);
}

uint16_t PortForwardMuxClient::start_listener(const std::string& bind_ip, uint16_t local_port,
                                              const std::string& remote_host,
                                              uint16_t remote_port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(local_port);
    if (bind_ip.empty() || bind_ip == "0.0.0.0") {
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (::inet_pton(AF_INET, bind_ip.c_str(), &addr.sin_addr) != 1) {
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    }

    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(fd, 32) != 0) {
        ::close(fd);
        return 0;
    }

    socklen_t alen = sizeof(addr);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &alen) != 0) {
        ::close(fd);
        return 0;
    }
    const uint16_t bound_port = ntohs(addr.sin_port);

    auto lis = std::make_unique<Impl::Listener>();
    lis->listen_fd = fd;
    lis->local_port = bound_port;
    lis->remote_host = remote_host;
    lis->remote_port = remote_port;
    auto* raw_lis = lis.get();

    lis->accept_thread = std::thread([this, raw_lis]() {
        while (!impl_->stop.load(std::memory_order_acquire)) {
            struct pollfd pfd{raw_lis->listen_fd, POLLIN, 0};
            if (::poll(&pfd, 1, 50) <= 0) continue;
            const int cfd = ::accept(raw_lis->listen_fd, nullptr, nullptr);
            if (cfd < 0) continue;
            impl_->spawn_channel_for_fd(cfd, raw_lis->remote_host, raw_lis->remote_port);
        }
    });

    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->listeners.push_back(std::move(lis));
    return bound_port;
}

void PortForwardMuxClient::stop_all() {
    impl_->stop.store(true, std::memory_order_release);

    std::vector<std::unique_ptr<Impl::Listener>> lvec;
    std::unordered_map<int32_t, std::shared_ptr<Impl::Channel>> cmap;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        lvec.swap(impl_->listeners);
        cmap.swap(impl_->channels);
    }

    for (auto& l : lvec) {
        if (l->listen_fd >= 0) {
            ::shutdown(l->listen_fd, SHUT_RDWR);
            ::close(l->listen_fd);
            l->listen_fd = -1;
        }
        if (l->accept_thread.joinable()) l->accept_thread.join();
    }
    for (auto& [cid, ch] : cmap) {
        {
            std::lock_guard<std::mutex> lk(ch->mu);
            ch->closed = true;
        }
        ch->cv.notify_all();
        if (ch->fd >= 0) ::shutdown(ch->fd, SHUT_RDWR);
    }
    cmap.clear();
}

void PortForwardMuxClient::on_remote_channel_msg(const hbb::PortForwardChannel& pf) {
    auto get_ch = [&](int32_t cid) -> std::shared_ptr<Impl::Channel> {
        std::lock_guard<std::mutex> lk(impl_->mu);
        auto it = impl_->channels.find(cid);
        return it == impl_->channels.end() ? nullptr : it->second;
    };

    switch (pf.union_case()) {
        case hbb::PortForwardChannel::kOpened: {
            const auto& op = pf.opened();
            if (auto ch = get_ch(op.channel_id())) {
                {
                    std::lock_guard<std::mutex> lk(ch->mu);
                    if (op.success()) {
                        ch->opened = true;
                        ch->flow.set_peer_window(op.window());
                    } else {
                        ch->open_failed = true;
                        ch->closed = true;
                    }
                }
                ch->cv.notify_all();
            }
            break;
        }
        case hbb::PortForwardChannel::kWindowUpdate: {
            const auto& wu = pf.window_update();
            if (auto ch = get_ch(wu.channel_id())) {
                {
                    std::lock_guard<std::mutex> lk(ch->mu);
                    ch->flow.on_peer_window_update(wu.delta());
                    ++ch->wu_rx;
                }
                ch->cv.notify_all();
            }
            break;
        }
        case hbb::PortForwardChannel::kData: {
            const auto& d = pf.data();
            if (auto ch = get_ch(d.channel_id())) {
                const auto& bytes = d.data();
                size_t off = 0;
                while (off < bytes.size() && ch->fd >= 0) {
                    const ssize_t n =
                        ::send(ch->fd, bytes.data() + off, bytes.size() - off, MSG_NOSIGNAL);
                    if (n > 0) {
                        off += static_cast<size_t>(n);
                    } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        struct pollfd pfd{ch->fd, POLLOUT, 0};
                        if (::poll(&pfd, 1, 2000) <= 0) break;
                    } else {
                        break;
                    }
                }
                uint32_t wu_delta = 0;
                {
                    std::lock_guard<std::mutex> lk(ch->mu);
                    ch->bytes_rx += bytes.size();
                    wu_delta = ch->flow.record_received_bytes(static_cast<uint32_t>(bytes.size()));
                    if (wu_delta > 0) ++ch->wu_sent;
                }
                if (wu_delta > 0) {
                    hbb::Message wum;
                    auto* wu = wum.mutable_port_forward_channel()->mutable_window_update();
                    wu->set_channel_id(ch->id);
                    wu->set_delta(wu_delta);
                    (void)impl_->send_proto(wum);
                }
            }
            break;
        }
        case hbb::PortForwardChannel::kClose: {
            if (auto ch = get_ch(pf.close().channel_id())) {
                {
                    std::lock_guard<std::mutex> lk(ch->mu);
                    ch->closed = true;
                }
                ch->cv.notify_all();
                if (ch->fd >= 0) ::shutdown(ch->fd, SHUT_RDWR);
            }
            break;
        }
        default:
            break;
    }
}

std::vector<MuxChannelStats> PortForwardMuxClient::channel_stats() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    std::vector<MuxChannelStats> out;
    out.reserve(impl_->channels.size());
    for (const auto& [cid, ch] : impl_->channels) {
        std::lock_guard<std::mutex> clk(ch->mu);
        MuxChannelStats s;
        s.channel_id = ch->id;
        s.remote_host = ch->remote_host;
        s.remote_port = ch->remote_port;
        s.opened = ch->opened;
        s.closed = ch->closed;
        s.send_window_avail = ch->flow.available_send_window();
        s.bytes_tx = ch->bytes_tx;
        s.bytes_rx = ch->bytes_rx;
        s.window_updates_sent = ch->wu_sent;
        s.window_updates_rx = ch->wu_rx;
        out.push_back(std::move(s));
    }
    return out;
}

size_t PortForwardMuxClient::active_channel_count() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    size_t n = 0;
    for (const auto& [cid, ch] : impl_->channels) {
        std::lock_guard<std::mutex> clk(ch->mu);
        if (!ch->closed) ++n;
    }
    return n;
}

}  // namespace rustdesk::port_forward
