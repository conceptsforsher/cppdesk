// SPDX-License-Identifier: AGPL-3.0-only
// kcp_stream.cpp — translation of modern src/kcp_stream.rs (commit 8cf2266).
#include <rustdesk/kcp_stream.hpp>

#include <hbb_common/log_throttle.hpp>

#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace rustdesk {

namespace {

constexpr size_t kKcpHeaderBytes = 24;
constexpr uint8_t kCmdPush = 81;
constexpr uint8_t kCmdAck = 82;
constexpr uint8_t kCmdSyn = 85;
constexpr uint8_t kCmdSynAck = 86;
constexpr uint8_t kCmdFin = 87;
constexpr uint8_t kCmdPing = 88;
constexpr uint8_t kCmdPong = 89;

uint32_t read_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint16_t read_le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}
void write_le32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}
void write_le16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
}

struct KcpSegment {
    uint32_t conv = 0;
    uint8_t cmd = 0;
    uint8_t frg = 0;
    uint16_t wnd = 0;
    uint32_t ts = 0;
    uint32_t sn = 0;
    uint32_t una = 0;
    std::vector<uint8_t> data;

    std::vector<uint8_t> encode() const {
        std::vector<uint8_t> buf(kKcpHeaderBytes + data.size());
        write_le32(buf.data() + 0, conv);
        buf[4] = cmd;
        buf[5] = frg;
        write_le16(buf.data() + 6, wnd);
        write_le32(buf.data() + 8, ts);
        write_le32(buf.data() + 12, sn);
        write_le32(buf.data() + 16, una);
        write_le32(buf.data() + 20, static_cast<uint32_t>(data.size()));
        if (!data.empty()) std::memcpy(buf.data() + kKcpHeaderBytes, data.data(), data.size());
        return buf;
    }

    static std::optional<KcpSegment> decode(const uint8_t* p, size_t n) {
        if (n < kKcpHeaderBytes) return std::nullopt;
        const uint32_t len = read_le32(p + 20);
        if (kKcpHeaderBytes + len > n) return std::nullopt;
        KcpSegment seg;
        seg.conv = read_le32(p + 0);
        seg.cmd = p[4];
        seg.frg = p[5];
        seg.wnd = read_le16(p + 6);
        seg.ts = read_le32(p + 8);
        seg.sn = read_le32(p + 12);
        seg.una = read_le32(p + 16);
        seg.data.assign(p + kKcpHeaderBytes, p + kKcpHeaderBytes + len);
        return seg;
    }
};

uint32_t now_ms32() {
    return static_cast<uint32_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

}  // namespace

struct KcpStream::Impl {
    int fd = -1;
    KcpConfig cfg;
    size_t mss = 1376;

    std::mutex mu;
    std::condition_variable cv;
    bool handshake_done = false;
    bool local_closing = false;
    bool fin_sent = false;
    bool fin_acked = false;
    bool peer_fin_received = false;
    bool stopped = false;

    uint32_t snd_nxt = 0;
    uint32_t snd_una = 0;
    uint32_t rcv_nxt = 0;
    uint32_t cwnd = 64;
    uint32_t rto_ms = 60;
    uint32_t peer_wnd = 256;

    struct TxEntry {
        KcpSegment seg;
        uint32_t last_send_ms = 0;
        uint32_t xmit = 0;
        uint32_t fastack = 0;
    };
    std::deque<std::vector<uint8_t>> send_queue;
    std::map<uint32_t, TxEntry> snd_buf;
    std::map<uint32_t, KcpSegment> rcv_buf;

    std::vector<uint8_t> recv_stream_buf;
    hbb_common::BytesCodec codec;

    std::chrono::steady_clock::time_point last_rx_time = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point last_ping_time = std::chrono::steady_clock::now();
    std::thread io_thread;

    Impl(int udp_fd, KcpConfig c) : fd(udp_fd), cfg(c) {
        mss = (cfg.mtu > kKcpHeaderBytes) ? (cfg.mtu - kKcpHeaderBytes) : 512;
        cwnd = cfg.no_congestion_control ? cfg.snd_wnd : std::min<uint32_t>(32, cfg.snd_wnd);
    }

    ~Impl() { shutdown_and_join(); }

    void send_udp_locked(const KcpSegment& seg) {
        const auto bytes = seg.encode();
        (void)::send(fd, bytes.data(), bytes.size(), MSG_DONTWAIT);
    }

    void flush_locked() {
        const uint32_t now = now_ms32();
        const uint32_t effective_wnd =
            std::max<uint32_t>(1, std::min({cfg.snd_wnd, peer_wnd, cwnd}));

        // Move queued chunks into in-flight snd_buf up to effective_wnd.
        while (!send_queue.empty() && snd_buf.size() < effective_wnd) {
            KcpSegment seg;
            seg.conv = cfg.conv;
            seg.cmd = kCmdPush;
            seg.frg = 0;
            seg.wnd = static_cast<uint16_t>(cfg.rcv_wnd);
            seg.ts = now;
            seg.sn = snd_nxt++;
            seg.una = rcv_nxt;
            seg.data = std::move(send_queue.front());
            send_queue.pop_front();
            send_udp_locked(seg);
            snd_buf.emplace(seg.sn, TxEntry{std::move(seg), now, 1, 0});
        }

        // Retransmit timed-out or fast-retransmit segments.
        for (auto& [sn, entry] : snd_buf) {
            const bool timed_out = static_cast<int32_t>(now - entry.last_send_ms) >=
                                   static_cast<int32_t>(rto_ms);
            const bool fast_re = cfg.fast_resend > 0 && entry.fastack >= cfg.fast_resend;
            if (timed_out || fast_re) {
                entry.seg.ts = now;
                entry.seg.una = rcv_nxt;
                send_udp_locked(entry.seg);
                entry.last_send_ms = now;
                entry.xmit++;
                entry.fastack = 0;
                if (!cfg.no_congestion_control && timed_out) {
                    cwnd = std::max<uint32_t>(4, cwnd / 2);
                }
            }
        }

        // Once all queued and in-flight data is ACKed and local side closed, send FIN.
        if (local_closing && send_queue.empty() && snd_buf.empty() && !fin_acked) {
            KcpSegment fin;
            fin.conv = cfg.conv;
            fin.cmd = kCmdFin;
            fin.sn = snd_nxt;
            fin.una = rcv_nxt;
            fin.ts = now;
            fin.wnd = static_cast<uint16_t>(cfg.rcv_wnd);
            send_udp_locked(fin);
            fin_sent = true;
        }
    }

    void handle_packet_locked(const KcpSegment& seg) {
        if (seg.conv != cfg.conv) return;
        last_rx_time = std::chrono::steady_clock::now();
        peer_wnd = std::max<uint32_t>(1, seg.wnd);

        // Advance snd_una from cumulative una field.
        while (!snd_buf.empty() && static_cast<int32_t>(snd_buf.begin()->first - seg.una) < 0) {
            snd_buf.erase(snd_buf.begin());
        }
        snd_una = snd_buf.empty() ? snd_nxt : snd_buf.begin()->first;

        if (seg.cmd == kCmdSyn) {
            handshake_done = true;
            KcpSegment reply;
            reply.conv = cfg.conv;
            reply.cmd = kCmdSynAck;
            reply.wnd = static_cast<uint16_t>(cfg.rcv_wnd);
            reply.ts = seg.ts;
            reply.una = rcv_nxt;
            send_udp_locked(reply);
            cv.notify_all();
        } else if (seg.cmd == kCmdSynAck) {
            handshake_done = true;
            cv.notify_all();
        } else if (seg.cmd == kCmdPush) {
            // Send ACK immediately.
            KcpSegment ack;
            ack.conv = cfg.conv;
            ack.cmd = kCmdAck;
            ack.sn = seg.sn;
            ack.ts = seg.ts;
            ack.wnd = static_cast<uint16_t>(cfg.rcv_wnd);
            ack.una = rcv_nxt;
            if (static_cast<int32_t>(seg.sn - rcv_nxt) >= 0 && rcv_buf.find(seg.sn) == rcv_buf.end()) {
                rcv_buf.emplace(seg.sn, seg);
            }
            bool delivered = false;
            while (true) {
                auto it = rcv_buf.find(rcv_nxt);
                if (it == rcv_buf.end()) break;
                recv_stream_buf.insert(recv_stream_buf.end(),
                                       it->second.data.begin(), it->second.data.end());
                rcv_buf.erase(it);
                ++rcv_nxt;
                delivered = true;
            }
            ack.una = rcv_nxt;
            send_udp_locked(ack);
            if (delivered) cv.notify_all();
        } else if (seg.cmd == kCmdAck) {
            if (fin_sent && seg.sn == snd_nxt && send_queue.empty() && snd_buf.empty()) {
                fin_acked = true;
                cv.notify_all();
            } else {
                auto it = snd_buf.find(seg.sn);
                if (it != snd_buf.end()) {
                    snd_buf.erase(it);
                    if (!cfg.no_congestion_control && cwnd < cfg.snd_wnd) {
                        ++cwnd;
                    }
                }
                for (auto& [k, e] : snd_buf) {
                    if (static_cast<int32_t>(k - seg.sn) < 0) e.fastack++;
                }
                snd_una = snd_buf.empty() ? snd_nxt : snd_buf.begin()->first;
                cv.notify_all();
            }
        } else if (seg.cmd == kCmdFin) {
            KcpSegment ack;
            ack.conv = cfg.conv;
            ack.cmd = kCmdAck;
            ack.sn = seg.sn;
            ack.una = rcv_nxt;
            ack.wnd = static_cast<uint16_t>(cfg.rcv_wnd);
            send_udp_locked(ack);
            // Only mark EOF once all data before seg.sn has arrived!
            if (static_cast<int32_t>(rcv_nxt - seg.sn) >= 0) {
                peer_fin_received = true;
                cv.notify_all();
            }
        } else if (seg.cmd == kCmdPing) {
            KcpSegment pong;
            pong.conv = cfg.conv;
            pong.cmd = kCmdPong;
            pong.ts = seg.ts;
            pong.una = rcv_nxt;
            pong.wnd = static_cast<uint16_t>(cfg.rcv_wnd);
            send_udp_locked(pong);
        } else if (seg.cmd == kCmdPong) {
            // last_rx_time already updated above.
        }
    }

    void run_loop() {
        uint8_t buf[2048];
        while (true) {
            {
                std::lock_guard<std::mutex> lk(mu);
                if (stopped) break;
                flush_locked();
                // Keepalive ping every 2 seconds.
                const auto now_tp = std::chrono::steady_clock::now();
                if (handshake_done && !local_closing &&
                    now_tp - last_ping_time >= std::chrono::seconds(2)) {
                    KcpSegment ping;
                    ping.conv = cfg.conv;
                    ping.cmd = kCmdPing;
                    ping.ts = now_ms32();
                    ping.una = rcv_nxt;
                    ping.wnd = static_cast<uint16_t>(cfg.rcv_wnd);
                    send_udp_locked(ping);
                    last_ping_time = now_tp;
                }
            }
            pollfd pfd{fd, POLLIN, 0};
            const int rc = ::poll(&pfd, 1, static_cast<int>(cfg.interval_ms));
            if (rc > 0 && (pfd.revents & POLLIN)) {
                while (true) {
                    const ssize_t n = ::recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
                    if (n <= 0) break;
                    auto seg = KcpSegment::decode(buf, static_cast<size_t>(n));
                    if (!seg) continue;
                    std::lock_guard<std::mutex> lk(mu);
                    handle_packet_locked(*seg);
                    flush_locked();
                }
            }
        }
    }

    void shutdown_and_join() {
        {
            std::unique_lock<std::mutex> lk(mu);
            if (!stopped) {
                local_closing = true;
                flush_locked();
                // Wait up to 3 seconds for all queued frames + FIN to drain cleanly!
                cv.wait_for(lk, std::chrono::seconds(3), [&]() {
                    return stopped || (send_queue.empty() && snd_buf.empty() && fin_acked);
                });
                stopped = true;
            }
        }
        cv.notify_all();
        if (io_thread.joinable()) io_thread.join();
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }
};

KcpStream::KcpStream(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
KcpStream::~KcpStream() = default;
KcpStream::KcpStream(KcpStream&&) noexcept = default;
KcpStream& KcpStream::operator=(KcpStream&&) noexcept = default;

KcpStream KcpStream::connect(int connected_udp_fd,
                             std::chrono::milliseconds timeout,
                             KcpConfig cfg) {
    auto impl = std::make_unique<Impl>(connected_udp_fd, cfg);
    impl->io_thread = std::thread([p = impl.get()]() { p->run_loop(); });

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::unique_lock<std::mutex> lk(impl->mu);
    while (!impl->handshake_done && std::chrono::steady_clock::now() < deadline) {
        KcpSegment syn;
        syn.conv = cfg.conv;
        syn.cmd = kCmdSyn;
        syn.ts = now_ms32();
        syn.wnd = static_cast<uint16_t>(cfg.rcv_wnd);
        impl->send_udp_locked(syn);
        impl->cv.wait_for(lk, std::chrono::milliseconds(50),
                          [&]() { return impl->handshake_done; });
    }
    if (!impl->handshake_done) {
        lk.unlock();
        throw std::runtime_error("KcpStream::connect timed out");
    }
    lk.unlock();
    return KcpStream(std::move(impl));
}

KcpStream KcpStream::accept(int connected_udp_fd,
                            std::chrono::milliseconds timeout,
                            const std::optional<std::vector<uint8_t>>& init_packet,
                            KcpConfig cfg) {
    auto impl = std::make_unique<Impl>(connected_udp_fd, cfg);
    if (init_packet.has_value()) {
        if (auto seg = KcpSegment::decode(init_packet->data(), init_packet->size())) {
            std::lock_guard<std::mutex> lk(impl->mu);
            impl->handle_packet_locked(*seg);
        }
    }
    impl->io_thread = std::thread([p = impl.get()]() { p->run_loop(); });

    std::unique_lock<std::mutex> lk(impl->mu);
    const bool ok = impl->cv.wait_for(lk, timeout, [&]() { return impl->handshake_done; });
    if (!ok) {
        lk.unlock();
        throw std::runtime_error("KcpStream::accept timed out");
    }
    lk.unlock();
    return KcpStream(std::move(impl));
}

bool KcpStream::send_bytes(const std::vector<uint8_t>& payload) {
    if (!impl_) return false;
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->stopped || impl_->local_closing) return false;
    std::vector<uint8_t> framed;
    impl_->codec.encode(payload, framed);
    for (size_t off = 0; off < framed.size(); off += impl_->mss) {
        const size_t len = std::min(impl_->mss, framed.size() - off);
        impl_->send_queue.emplace_back(framed.begin() + static_cast<std::ptrdiff_t>(off),
                                       framed.begin() + static_cast<std::ptrdiff_t>(off + len));
    }
    impl_->flush_locked();
    return true;
}

std::optional<std::vector<uint8_t>> KcpStream::next_timeout(uint64_t timeout_ms) {
    if (!impl_) return std::nullopt;
    std::unique_lock<std::mutex> lk(impl_->mu);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (true) {
        if (auto frame = impl_->codec.decode(impl_->recv_stream_buf)) {
            return frame;
        }
        if (impl_->peer_fin_received || impl_->stopped) {
            return std::nullopt;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return std::nullopt;
        }
        impl_->cv.wait_until(lk, deadline);
    }
}

bool KcpStream::peer_closed() const {
    if (!impl_) return true;
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->peer_fin_received || impl_->stopped;
}

std::optional<std::chrono::milliseconds> KcpStream::peer_silent_for() const {
    if (!impl_) return std::nullopt;
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->stopped || impl_->peer_fin_received) return std::nullopt;
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - impl_->last_rx_time);
}

void KcpStream::close() {
    if (impl_) impl_->shutdown_and_join();
}

}  // namespace rustdesk
