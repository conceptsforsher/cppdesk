// SPDX-License-Identifier: AGPL-3.0-only
// connection.cpp — C++20 implementation of modern src/server/connection.rs
// (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/server/connection.hpp>

#include <hbb_common/compress.hpp>
#include <hbb_common/lib.hpp>
#include <hbb_common/permanent_password.hpp>
#include <hbb_common/transport_ext.hpp>
#include <rustdesk/rendezvous_mediator.hpp>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <openssl/sha.h>
#include <poll.h>
#include <sodium.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <thread>

namespace rustdesk::server {

namespace {

void ensure_sodium() {
    static const int rc = sodium_init();
    (void)rc;
}

std::string random_challenge(size_t len = 32) {
    ensure_sodium();
    static constexpr char kAlphabet[] =
        "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    std::string out(len, '0');
    std::vector<uint8_t> rnd(len);
    randombytes_buf(rnd.data(), rnd.size());
    for (size_t i = 0; i < len; ++i) {
        out[i] = kAlphabet[rnd[i] % (sizeof(kAlphabet) - 1)];
    }
    return out;
}

std::vector<uint8_t> sha256_vec(const uint8_t* data, size_t len) {
    std::vector<uint8_t> out(SHA256_DIGEST_LENGTH);
    SHA256(data, len, out.data());
    return out;
}

bool ct_equal(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.size() != b.size()) return false;
    if (a.empty()) return true;
    return sodium_memcmp(a.data(), b.data(), a.size()) == 0;
}

bool ip_allowed(const std::vector<std::string>& whitelist, const std::string& ip) {
    if (whitelist.empty()) return true;
    for (const auto& entry : whitelist) {
        if (entry == ip || entry == "*" || entry == "0.0.0.0/0") return true;
    }
    return false;
}

scrap::CodecFormat pick_codec_from_decoding(const hbb::SupportedDecoding& sd) {
    switch (sd.prefer()) {
        case hbb::SupportedDecoding::VP8: return scrap::CodecFormat::VP8;
        case hbb::SupportedDecoding::VP9: return scrap::CodecFormat::VP9;
        case hbb::SupportedDecoding::AV1: return scrap::CodecFormat::AV1;
        case hbb::SupportedDecoding::H264: return scrap::CodecFormat::H264;
        case hbb::SupportedDecoding::H265: return scrap::CodecFormat::H265;
        case hbb::SupportedDecoding::Auto:
        default:
            if (sd.ability_vp9() > 0) return scrap::CodecFormat::VP9;
            if (sd.ability_av1() > 0) return scrap::CodecFormat::AV1;
            if (sd.ability_h264() > 0) return scrap::CodecFormat::H264;
            if (sd.ability_vp8() > 0) return scrap::CodecFormat::VP8;
            return scrap::CodecFormat::VP9;
    }
}

ImageQualityPreset map_quality(hbb::ImageQuality q) {
    switch (q) {
        case hbb::ImageQuality::Low: return ImageQualityPreset::Low;
        case hbb::ImageQuality::Best: return ImageQualityPreset::Best;
        case hbb::ImageQuality::Balanced:
        case hbb::ImageQuality::NotSet:
        default: return ImageQualityPreset::Balanced;
    }
}

int connect_tcp_nonblocking(const std::string& host, uint16_t port, int timeout_ms) {
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    const std::string port_s = std::to_string(port);
    if (::getaddrinfo(host.c_str(), port_s.c_str(), &hints, &res) != 0 || !res) {
        return -1;
    }
    int sock = -1;
    for (auto* p = res; p != nullptr; p = p->ai_next) {
        const int fd = ::socket(p->ai_family, p->ai_socktype | SOCK_CLOEXEC, p->ai_protocol);
        if (fd < 0) continue;
        const int fl = ::fcntl(fd, F_GETFL, 0);
        ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        const int rc = ::connect(fd, p->ai_addr, p->ai_addrlen);
        if (rc == 0) {
            sock = fd;
            break;
        }
        if (errno == EINPROGRESS) {
            struct pollfd pfd{};
            pfd.fd = fd;
            pfd.events = POLLOUT;
            if (::poll(&pfd, 1, timeout_ms) > 0) {
                int so_err = 0;
                socklen_t len = sizeof(so_err);
                if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &len) == 0 && so_err == 0) {
                    sock = fd;
                    break;
                }
            }
        }
        ::close(fd);
    }
    ::freeaddrinfo(res);
    if (sock >= 0) {
        int one = 1;
        ::setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    }
    return sock;
}

std::vector<uint8_t> encode_bgra_as_ppm(const RawBgraFrame& frame) {
    std::ostringstream hdr;
    hdr << "P6\n" << frame.width << " " << frame.height << "\n255\n";
    const std::string h = hdr.str();
    const size_t pixels = static_cast<size_t>(frame.width) * static_cast<size_t>(frame.height);
    std::vector<uint8_t> out;
    out.reserve(h.size() + pixels * 3);
    out.insert(out.end(), h.begin(), h.end());
    for (size_t i = 0; i < pixels && (i * 4 + 2) < frame.bgra.size(); ++i) {
        out.push_back(frame.bgra[i * 4 + 2]);  // R
        out.push_back(frame.bgra[i * 4 + 1]);  // G
        out.push_back(frame.bgra[i * 4 + 0]);  // B
    }
    return out;
}

std::filesystem::path resolve_server_path(const std::string& root_override,
                                          const std::string& req_path) {
    if (req_path.empty()) {
        if (!root_override.empty()) return std::filesystem::path(root_override);
        return std::filesystem::path(base::fs::get_home_as_string());
    }
    if (!root_override.empty()) {
        const std::filesystem::path p(req_path);
        if (p.is_absolute()) {
            const std::string p_str = p.lexically_normal().string();
            const std::string r_str = std::filesystem::path(root_override).lexically_normal().string();
            if (p_str.rfind(r_str, 0) == 0) return p;
        }
        return base::fs::join_validated_path(std::filesystem::path(root_override), req_path);
    }
    return base::fs::get_path(req_path);
}

}  // namespace

std::vector<uint8_t> compute_h1_challenge_response(const std::array<uint8_t, 32>& h1,
                                                   const std::string& challenge) {
    std::vector<uint8_t> buf;
    buf.reserve(h1.size() + challenge.size());
    buf.insert(buf.end(), h1.begin(), h1.end());
    buf.insert(buf.end(), challenge.begin(), challenge.end());
    return sha256_vec(buf.data(), buf.size());
}

std::vector<uint8_t> compute_password_challenge_response(const std::string& password,
                                                         const std::string& salt,
                                                         const std::string& challenge) {
    const auto h1 = hbb_common::compute_permanent_password_h1(password, salt);
    return compute_h1_challenge_response(h1, challenge);
}

struct ServerConnection::PortForwardChannelState {
    int32_t channel_id = 0;
    int fd = -1;
    std::atomic<bool> closed{false};
    uint32_t rx_unacked = 0;
    std::thread reader_thread;

    ~PortForwardChannelState() {
        closed.store(true, std::memory_order_release);
        if (fd >= 0) {
            ::shutdown(fd, SHUT_RDWR);
            ::close(fd);
            fd = -1;
        }
        if (reader_thread.joinable()) reader_thread.join();
    }
};

ServerConnection::ServerConnection(int32_t conn_id, hbb_common::Stream stream,
                                   std::shared_ptr<ServerContext> ctx)
    : conn_id_(conn_id), stream_(std::move(stream)), ctx_(std::move(ctx)) {
    perms_ = ctx_->auth.default_permissions;
    if (const auto pa = stream_.peer_addr()) {
        peer_ip_ = pa->ip;
    } else {
        peer_ip_ = "127.0.0.1";
    }
}

ServerConnection::~ServerConnection() {
    stop_.store(true, std::memory_order_release);
    cleanup();
}

bool ServerConnection::send_message(const hbb::Message& msg) {
    std::lock_guard<std::mutex> lk(send_mu_);
    if (stop_.load(std::memory_order_acquire)) return false;
    try {
        const bool ok = stream_.send(msg);
        if (ok) ++tx_count_;
        return ok;
    } catch (...) {
        return false;
    }
}

bool ServerConnection::send_chat(const std::string& text) {
    hbb::Message msg;
    msg.mutable_misc()->mutable_chat_message()->set_text(text);
    return send_message(msg);
}

void ServerConnection::set_permission(hbb::PermissionInfo::Permission perm, bool enabled) {
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        switch (perm) {
            case hbb::PermissionInfo::Keyboard: perms_.keyboard = enabled; break;
            case hbb::PermissionInfo::Clipboard: perms_.clipboard = enabled; break;
            case hbb::PermissionInfo::Audio: perms_.audio = enabled; break;
            case hbb::PermissionInfo::File: perms_.file = enabled; break;
            case hbb::PermissionInfo::Restart: perms_.restart = enabled; break;
            case hbb::PermissionInfo::Recording: perms_.recording = enabled; break;
            case hbb::PermissionInfo::BlockInput: perms_.block_input = enabled; break;
            case hbb::PermissionInfo::PrivacyMode: perms_.privacy_mode = enabled; break;
            default: break;
        }
    }
    hbb::Message msg;
    auto* pi = msg.mutable_misc()->mutable_permission_info();
    pi->set_permission(perm);
    pi->set_enabled(enabled);
    (void)send_message(msg);
}

void ServerConnection::close(const std::string& reason) {
    if (!reason.empty() && !stop_.load(std::memory_order_acquire)) {
        hbb::Message msg;
        msg.mutable_misc()->set_close_reason(reason);
        (void)send_message(msg);
    }
    stop_.store(true, std::memory_order_release);
}

SessionSnapshot ServerConnection::snapshot() const {
    std::lock_guard<std::mutex> lk(state_mu_);
    SessionSnapshot s;
    s.conn_id = conn_id_;
    s.peer_id = peer_id_;
    s.peer_name = peer_name_;
    s.peer_ip = peer_ip_;
    s.kind = kind_;
    s.active = !stop_.load(std::memory_order_acquire);
    s.authorized = authorized_.load(std::memory_order_acquire);
    s.permissions = perms_;
    s.messages_rx = rx_count_.load(std::memory_order_acquire);
    s.messages_tx = tx_count_.load(std::memory_order_acquire);
    return s;
}

bool ServerConnection::run() {
    ensure_sodium();
    bool ok = false;
    try {
        if (run_handshake() && run_login(peer_ip_)) {
            ok = true;
            authorized_.store(true, std::memory_order_release);
            if (ctx_->auth.on_session_update) {
                ctx_->auth.on_session_update(snapshot());
            }
            run_dispatch_loop();
        }
    } catch (...) {
    }
    stop_.store(true, std::memory_order_release);
    cleanup();
    if (ctx_->auth.on_session_update) {
        ctx_->auth.on_session_update(snapshot());
    }
    return ok;
}

bool ServerConnection::run_handshake() {
    stream_.set_max_packet_length(16 * 1024);

    // Ensure host has an Ed25519 signing keypair.
    std::vector<uint8_t> sign_sk = ctx_->auth.ed25519_sk;
    std::vector<uint8_t> sign_pk = ctx_->auth.ed25519_pk;
    if (sign_sk.size() != crypto_sign_SECRETKEYBYTES ||
        sign_pk.size() != crypto_sign_PUBLICKEYBYTES) {
        sign_pk.resize(crypto_sign_PUBLICKEYBYTES);
        sign_sk.resize(crypto_sign_SECRETKEYBYTES);
        crypto_sign_keypair(sign_pk.data(), sign_sk.data());
    }

    // Generate ephemeral X25519 keypair for this session.
    std::vector<uint8_t> eph_pk(crypto_box_PUBLICKEYBYTES);
    std::vector<uint8_t> eph_sk(crypto_box_SECRETKEYBYTES);
    crypto_box_keypair(eph_pk.data(), eph_sk.data());

    const uint32_t advertised_kx =
        stream_.is_webrtc() ? 0u : hbb_common::kKxVersionLatest;

    hbb::IdPk id_pk;
    id_pk.set_id(ctx_->auth.id);
    id_pk.set_pk(eph_pk.data(), eph_pk.size());
    if (stream_.is_webrtc()) {
        if (const auto fp = stream_.dtls_fingerprint(/*local=*/true)) {
            id_pk.set_dtls_fingerprint(*fp);
        }
    }
    id_pk.set_kx_version(advertised_kx);

    const auto signed_blob = rendezvous::sign_id_pk(id_pk, sign_sk);
    hbb::Message out;
    out.mutable_signed_id()->set_id(signed_blob.data(), signed_blob.size());
    if (!send_message(out)) return false;

    // Receive client PublicKey message.
    const auto raw = stream_.next_timeout(10'000);
    if (!raw.has_value()) return false;
    hbb::Message in;
    if (!in.ParseFromArray(raw->data(), static_cast<int>(raw->size())) ||
        !in.has_public_key()) {
        return false;
    }
    const auto& pk_msg = in.public_key();

    if (!stream_.is_webrtc()) {
        const std::vector<uint8_t> their_pk(pk_msg.asymmetric_value().begin(),
                                            pk_msg.asymmetric_value().end());
        const std::vector<uint8_t> sym_box(pk_msg.symmetric_value().begin(),
                                           pk_msg.symmetric_value().end());
        const auto sym_key =
            hbb_common::StreamEncrypt::decode_box_key(sym_box, their_pk, eph_sk);
        const uint32_t picked = std::min(pk_msg.kx_version(), advertised_kx);
        hbb_common::KxTranscript transcript;
        transcript.initiator_pk = their_pk;
        transcript.responder_pk = eph_pk;
        transcript.advertised = advertised_kx;
        transcript.picked = picked;
        stream_.set_negotiated_key(sym_key, /*is_initiator=*/false, transcript);
    } else {
        // WebRTC is already DTLS 1.2 encrypted; verify peer DTLS cert is present
        // and latch peer_verified via set_key (upstream WebRTCStream::set_key parity).
        if (!stream_.dtls_fingerprint(/*local=*/false).has_value()) return false;
        stream_.set_key({});
    }

    stream_.set_max_packet_length(hbb_common::kMaxFrameLength);
    return true;
}

bool ServerConnection::run_login(const std::string& peer_ip) {
    const std::string challenge = random_challenge(32);
    {
        hbb::Message hash_msg;
        hash_msg.mutable_hash()->set_salt(ctx_->auth.salt);
        hash_msg.mutable_hash()->set_challenge(challenge);
        if (!send_message(hash_msg)) return false;
    }

    const auto raw = stream_.next_timeout(15'000);
    if (!raw.has_value()) return false;
    hbb::Message in;
    if (!in.ParseFromArray(raw->data(), static_cast<int>(raw->size())) ||
        !in.has_login_request()) {
        return false;
    }
    const auto& lr = in.login_request();

    {
        std::lock_guard<std::mutex> lk(state_mu_);
        peer_id_ = lr.my_id();
        peer_name_ = lr.my_name();
        peer_platform_ = lr.my_platform();
        if (lr.has_file_transfer()) kind_ = SessionKind::FileTransfer;
        else if (lr.has_port_forward()) kind_ = SessionKind::PortForward;
        else if (lr.has_view_camera()) kind_ = SessionKind::ViewCamera;
        else if (lr.has_terminal()) kind_ = SessionKind::Terminal;
        else kind_ = SessionKind::RemoteDesktop;

        if (lr.has_option()) {
            const auto& opt = lr.option();
            quality_ = map_quality(opt.image_quality());
            if (opt.custom_fps() > 0) fps_ = static_cast<uint32_t>(opt.custom_fps());
            if (opt.has_supported_decoding()) {
                codec_ = pick_codec_from_decoding(opt.supported_decoding());
            }
        }
    }

    auto send_err = [&](const std::string& err, bool enable_td = false) {
        hbb::Message resp;
        resp.mutable_login_response()->set_error(err);
        resp.mutable_login_response()->set_enable_trusted_devices(enable_td);
        resp.mutable_login_response()->set_trusted_device_v2_supported(
            ctx_->auth.enable_trusted_devices);
        (void)send_message(resp);
    };

    // 1. IP whitelist check.
    if (!ip_allowed(ctx_->auth.ip_whitelist, peer_ip)) {
        send_err("IP not in whitelist");
        return false;
    }

    // 2. Brute-force cooldown check.
    if (ctx_->login_checker) {
        const auto verdict = ctx_->login_checker->check(peer_ip);
        if (!verdict.allowed) {
            send_err("Too many failed login attempts. Retry after " +
                     std::to_string(verdict.retry_after_secs) + "s");
            return false;
        }
    }

    // 3. Verify credentials.
    const std::vector<uint8_t> client_pw(lr.password().begin(), lr.password().end());
    bool auth_ok = false;
    bool trusted_bypass_2fa = false;
    bool auth_by_pw = false;

    // 3a. Trusted Device v2 token check.
    if (ctx_->auth.enable_trusted_devices && !lr.trusted_device_v2_token().empty()) {
        const std::vector<uint8_t> tok(lr.trusted_device_v2_token().begin(),
                                       lr.trusted_device_v2_token().end());
        if (const auto verifier = trusted_devices::token_verifier(tok)) {
            std::lock_guard<std::mutex> lk(ctx_->trusted_mu);
            const auto ticket = ctx_->trusted_grants.begin(ctx_->trusted_scope);
            if (ctx_->trusted_grants.verify_digest(ticket, verifier, hbb_common::get_time())) {
                trusted_bypass_2fa = true;
            }
        }
    }

    // 3b. Permanent password (plain or "00"/"01" hashed storage).
    if (!auth_ok && !client_pw.empty() && !ctx_->auth.permanent_password.empty()) {
        std::optional<hbb_common::PermanentPasswordH1> h1;
        if (auto dec = hbb_common::decode_permanent_password_h1_from_storage(
                ctx_->auth.permanent_password)) {
            h1 = dec;
        } else if (auto dec2 = hbb_common::decode_permanent_password_h1_from_hashed_storage(
                       ctx_->auth.permanent_password)) {
            h1 = dec2;
        } else {
            h1 = hbb_common::compute_permanent_password_h1(ctx_->auth.permanent_password,
                                                           ctx_->auth.salt);
        }
        if (h1.has_value()) {
            const auto expected = compute_h1_challenge_response(*h1, challenge);
            if (ct_equal(client_pw, expected)) {
                auth_ok = true;
                auth_by_pw = true;
            }
        }
    }

    // 3c. Temporary password.
    if (!auth_ok && !client_pw.empty() && !ctx_->auth.temporary_password.empty()) {
        const auto expected = compute_password_challenge_response(
            ctx_->auth.temporary_password, ctx_->auth.salt, challenge);
        if (ct_equal(client_pw, expected)) {
            auth_ok = true;
            auth_by_pw = true;
        }
    }

    // 3d. OS Login (real PAM).
    if (!auth_ok && ctx_->auth.allow_os_login && lr.has_os_login() &&
        !lr.os_login().username().empty()) {
        if (platform::verify_os_password(lr.os_login().username(), lr.os_login().password())) {
            auth_ok = true;
            auth_by_pw = true;
        }
    }

    // 3e. Trusted device alone (when client omits password in trusted reconnect).
    if (!auth_ok && trusted_bypass_2fa) {
        auth_ok = true;
    }

    // 3f. Click-to-accept Connection Manager approval.
    if (ctx_->auth.approve_mode == ApproveMode::ClickOnly) {
        auth_ok = false;
    }
    if (!auth_ok && ctx_->auth.approve_mode != ApproveMode::PasswordOnly &&
        ctx_->auth.on_incoming_approval) {
        IncomingSessionInfo info;
        info.conn_id = conn_id_;
        info.peer_id = lr.my_id();
        info.peer_name = lr.my_name();
        info.peer_platform = lr.my_platform();
        info.peer_ip = peer_ip;
        info.peer_version = lr.version();
        info.kind = kind_;
        info.authenticated_by_password = auth_by_pw;
        info.authenticated_by_trusted_device = trusted_bypass_2fa;
        info.is_webrtc = stream_.is_webrtc();
        info.is_websocket = stream_.is_websocket();
        if (ctx_->auth.on_incoming_approval(info)) {
            auth_ok = true;
        }
    }

    if (!auth_ok) {
        if (ctx_->login_checker) {
            (void)ctx_->login_checker->record_failure(peer_ip);
        }
        send_err("Wrong Password");
        return false;
    }

    // 4. Optional 2FA TOTP step (bypassed if already authenticated as trusted device).
    std::vector<uint8_t> issued_td_token;
    if (ctx_->auth.totp.has_value() && !trusted_bypass_2fa) {
        send_err("2FA_REQUIRED", ctx_->auth.enable_trusted_devices);
        const auto raw2 = stream_.next_timeout(60'000);
        if (!raw2.has_value()) return false;
        hbb::Message m2;
        if (!m2.ParseFromArray(raw2->data(), static_cast<int>(raw2->size())) ||
            !m2.has_auth_2fa()) {
            send_err("2FA verification expected");
            return false;
        }
        const auto& a2 = m2.auth_2fa();
        if (!ctx_->auth.totp->check_current(a2.code())) {
            if (ctx_->login_checker) (void)ctx_->login_checker->record_failure(peer_ip);
            send_err("Wrong 2FA Code");
            return false;
        }
        if (a2.trust_this_device() && ctx_->auth.enable_trusted_devices &&
            lr.trusted_device_v2_supported()) {
            const auto raw_tok = trusted_devices::random_token();
            issued_td_token.assign(raw_tok.begin(), raw_tok.end());
            if (const auto verifier = trusted_devices::token_verifier(issued_td_token)) {
                std::lock_guard<std::mutex> lk(ctx_->trusted_mu);
                const auto ticket = ctx_->trusted_grants.begin(ctx_->trusted_scope);
                trusted_devices::DeviceInfo di;
                di.time = hbb_common::get_time();
                di.expires_at = trusted_devices::policy::expires_at(
                    di.time, trusted_devices::kDefaultDays);
                di.id = lr.my_id();
                di.name = lr.my_name();
                di.platform = lr.my_platform();
                ctx_->trusted_grants.enroll_digest(ticket, *verifier, std::move(di));
            }
        }
    }

    if (ctx_->login_checker) {
        ctx_->login_checker->record_success(peer_ip);
    }

    // 5. Send LoginResponse with PeerInfo.
    hbb::Message resp;
    auto* lresp = resp.mutable_login_response();
    if (ctx_->display) {
        *lresp->mutable_peer_info() =
            ctx_->display->build_peer_info(ctx_->auth.version, current_display_);
    } else {
        auto* pi = lresp->mutable_peer_info();
        pi->set_username(platform::get_active_username());
        pi->set_hostname(platform::get_hostname());
        pi->set_platform(platform::get_platform_name());
        pi->set_version(ctx_->auth.version);
    }
    lresp->set_enable_trusted_devices(ctx_->auth.enable_trusted_devices);
    lresp->set_trusted_device_v2_supported(ctx_->auth.enable_trusted_devices);
    if (!issued_td_token.empty()) {
        lresp->set_trusted_device_v2_token(issued_td_token.data(), issued_td_token.size());
    }
    if (!send_message(resp)) return false;

    // 6. Subscribe to Video & Audio services for desktop sessions (or CameraService for ViewCamera).
    auto make_video_sink = [this]() {
        return [this](int32_t /*cid*/, const hbb::Message& vmsg) {
            if (ctx_->recorder && vmsg.has_video_frame()) {
                const auto pol = ctx_->recorder->policy();
                if (pol.auto_record_incoming && !pol.output_dir.empty()) {
                    const auto& vf = vmsg.video_frame();
                    const hbb::EncodedVideoFrames* list = nullptr;
                    scrap::CodecFormat fmt = codec_;
                    switch (vf.union_case()) {
                        case hbb::VideoFrame::kVp9S: list = &vf.vp9s(); fmt = scrap::CodecFormat::VP9; break;
                        case hbb::VideoFrame::kVp8S: list = &vf.vp8s(); fmt = scrap::CodecFormat::VP8; break;
                        case hbb::VideoFrame::kAv1S: list = &vf.av1s(); fmt = scrap::CodecFormat::AV1; break;
                        case hbb::VideoFrame::kH264S: list = &vf.h264s(); fmt = scrap::CodecFormat::H264; break;
                        case hbb::VideoFrame::kH265S: list = &vf.h265s(); fmt = scrap::CodecFormat::H265; break;
                        default: break;
                    }
                    if (list && list->frames_size() > 0) {
                        if (!ctx_->recorder->is_recording(conn_id_)) {
                            uint32_t rw = 640;
                            uint32_t rh = 360;
                            if (ctx_->display) {
                                const auto ds = ctx_->display->enumerate_displays();
                                for (const auto& d : ds) {
                                    if (d.index == current_display_ && d.width > 0 && d.height > 0) {
                                        rw = static_cast<uint32_t>(d.width);
                                        rh = static_cast<uint32_t>(d.height);
                                        break;
                                    }
                                }
                            }
                            (void)ctx_->recorder->start_recording(
                                conn_id_, peer_id_, rw, rh, fmt,
                                static_cast<size_t>(std::max<int32_t>(0, current_display_)));
                        }
                        for (int i = 0; i < list->frames_size(); ++i) {
                            const auto& ef = list->frames(i);
                            (void)ctx_->recorder->write_frame(
                                conn_id_, reinterpret_cast<const uint8_t*>(ef.data().data()),
                                ef.data().size(), ef.key());
                        }
                    }
                }
            }
            (void)send_message(vmsg);
        };
    };

    if (kind_ == SessionKind::RemoteDesktop) {
        if (ctx_->video) {
            ctx_->video->add_subscriber(
                conn_id_, current_display_, codec_, quality_, fps_, make_video_sink());
            subscribed_video_ = true;
        }
        if (ctx_->audio && perms_.audio) {
            hbb::Message afmt;
            *afmt.mutable_misc()->mutable_audio_format() = ctx_->audio->format_proto();
            (void)send_message(afmt);
            ctx_->audio->add_subscriber(
                conn_id_, [this](int32_t /*cid*/, const hbb::Message& amsg) {
                    (void)send_message(amsg);
                });
            subscribed_audio_ = true;
        }
    } else if (kind_ == SessionKind::ViewCamera) {
        if (ctx_->camera) {
            ctx_->camera->add_subscriber(
                conn_id_, 0, codec_, [this](int32_t /*cid*/, const hbb::Message& cmsg) {
                    (void)send_message(cmsg);
                });
            subscribed_camera_ = true;
        }
    }
    return true;
}

void ServerConnection::run_dispatch_loop() {
    while (!stop_.load(std::memory_order_acquire)) {
        if (stream_.peer_closed()) break;
        const auto raw = stream_.next_timeout(200);
        if (!raw.has_value()) {
            if (stream_.peer_closed()) break;
            continue;
        }
        hbb::Message msg;
        if (!msg.ParseFromArray(raw->data(), static_cast<int>(raw->size()))) {
            continue;
        }
        ++rx_count_;
        handle_message(msg);
    }
}

void ServerConnection::handle_message(const hbb::Message& msg) {
    switch (msg.union_case()) {
        case hbb::Message::kTestDelay: {
            const auto& td = msg.test_delay();
            if (td.from_client()) {
                if (ctx_->video && td.last_delay() > 0) {
                    ctx_->video->on_delay_sample(conn_id_, td.last_delay());
                }
                hbb::Message echo;
                auto* etd = echo.mutable_test_delay();
                etd->set_time(td.time());
                etd->set_from_client(false);
                etd->set_last_delay(td.last_delay());
                if (ctx_->video) {
                    etd->set_target_bitrate(ctx_->video->qos().snapshot().effective_bitrate_kbps);
                }
                (void)send_message(echo);
            }
            break;
        }
        case hbb::Message::kMouseEvent: {
            bool allowed = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                allowed = perms_.keyboard;
            }
            if (ctx_->input) {
                (void)ctx_->input->handle_mouse_event(conn_id_, msg.mouse_event(), allowed);
            }
            if (ctx_->video) ctx_->video->on_input_activity();
            break;
        }
        case hbb::Message::kKeyEvent: {
            bool allowed = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                allowed = perms_.keyboard;
            }
            if (ctx_->input) {
                (void)ctx_->input->handle_key_event(conn_id_, msg.key_event(), allowed);
            }
            if (ctx_->video) ctx_->video->on_input_activity();
            break;
        }
        case hbb::Message::kClipboard: {
            bool allowed = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                allowed = perms_.clipboard;
            }
            if (allowed && ctx_->clipboard) {
                (void)ctx_->clipboard->apply_remote_clipboard(conn_id_, msg.clipboard());
            }
            break;
        }
        case hbb::Message::kMultiClipboards: {
            bool allowed = false;
            {
                std::lock_guard<std::mutex> lk(state_mu_);
                allowed = perms_.clipboard;
            }
            if (allowed && ctx_->clipboard) {
                (void)ctx_->clipboard->apply_remote_multi_clipboard(conn_id_,
                                                                    msg.multi_clipboards());
            }
            break;
        }
        case hbb::Message::kCliprdr: {
            handle_cliprdr(msg.cliprdr());
            break;
        }
        case hbb::Message::kFileAction: {
            handle_file_action(msg.file_action());
            break;
        }
        case hbb::Message::kFileResponse: {
            // Client -> Server file upload blocks & completion.
            const auto& fr = msg.file_response();
            if (fr.has_block()) {
                auto it = write_jobs_.find(fr.block().id());
                if (it != write_jobs_.end()) {
                    try {
                        (void)it->second.write(fr.block());
                    } catch (const std::exception& e) {
                        hbb::Message em;
                        auto* fe = em.mutable_file_response()->mutable_error();
                        fe->set_id(fr.block().id());
                        fe->set_file_num(fr.block().file_num());
                        fe->set_error(e.what());
                        (void)send_message(em);
                    }
                }
            } else if (fr.has_done()) {
                auto it = write_jobs_.find(fr.done().id());
                if (it != write_jobs_.end()) {
                    it->second.modify_time();
                    write_jobs_.erase(it);
                }
                hbb::Message ack;
                auto* dn = ack.mutable_file_response()->mutable_done();
                dn->set_id(fr.done().id());
                dn->set_file_num(fr.done().file_num());
                (void)send_message(ack);
            }
            break;
        }
        case hbb::Message::kTerminalAction: {
            handle_terminal_action(msg.terminal_action());
            break;
        }
        case hbb::Message::kPortForwardChannel: {
            handle_port_forward_channel(msg.port_forward_channel());
            break;
        }
        case hbb::Message::kScreenshotRequest: {
            const auto& sr = msg.screenshot_request();
            hbb::Message resp;
            auto* out = resp.mutable_screenshot_response();
            out->set_sid(sr.sid());
            if (ctx_->video) {
                if (auto frame = ctx_->video->capture_screenshot(sr.display())) {
                    const auto ppm = encode_bgra_as_ppm(*frame);
                    out->set_data(ppm.data(), ppm.size());
                } else {
                    out->set_msg("Capture failed");
                }
            } else {
                out->set_msg("Video service unavailable");
            }
            (void)send_message(resp);
            break;
        }
        case hbb::Message::kMisc: {
            handle_misc(msg.misc());
            break;
        }
        case hbb::Message::kVoiceCallRequest: {
            const auto& vcr = msg.voice_call_request();
            hbb::Message resp;
            if (ctx_->voice_call) {
                *resp.mutable_voice_call_response() =
                    ctx_->voice_call->on_incoming_request(conn_id_, vcr, perms_.audio);
            } else {
                auto* vresp = resp.mutable_voice_call_response();
                vresp->set_accepted(vcr.is_connect() && perms_.audio);
                vresp->set_req_timestamp(vcr.req_timestamp());
                vresp->set_ack_timestamp(hbb_common::get_time());
            }
            (void)send_message(resp);
            break;
        }
        case hbb::Message::kAudioFrame: {
            if (ctx_->voice_call && perms_.audio) {
                (void)ctx_->voice_call->on_remote_audio_frame(conn_id_, msg.audio_frame());
            }
            break;
        }
        case hbb::Message::kSwitchSidesResponse: {
            if (ctx_->switch_sides) {
                if (ctx_->switch_sides->verify_and_consume(msg.switch_sides_response()).has_value()) {
                    hbb::Message ack;
                    ack.mutable_misc()->mutable_switch_back();
                    (void)send_message(ack);
                }
            }
            break;
        }
        default:
            break;
    }
}

void ServerConnection::handle_file_action(const hbb::FileAction& fa) {
    bool allowed = false;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        allowed = perms_.file;
    }
    if (!allowed) {
        hbb::Message em;
        em.mutable_file_response()->mutable_error()->set_error("File transfer disabled");
        (void)send_message(em);
        return;
    }

    auto send_file_err = [&](int32_t id, int32_t file_num, const std::string& what) {
        hbb::Message em;
        auto* fe = em.mutable_file_response()->mutable_error();
        fe->set_id(id);
        fe->set_file_num(file_num);
        fe->set_error(what);
        (void)send_message(em);
    };

    try {
        switch (fa.union_case()) {
            case hbb::FileAction::kReadDir: {
                const auto p = resolve_server_path(ctx_->auth.file_root_dir, fa.read_dir().path());
                auto fd = base::fs::read_dir(p, fa.read_dir().include_hidden());
                hbb::Message resp;
                *resp.mutable_file_response()->mutable_dir() = std::move(fd);
                (void)send_message(resp);
                break;
            }
            case hbb::FileAction::kAllFiles: {
                const auto p =
                    resolve_server_path(ctx_->auth.file_root_dir, fa.all_files().path());
                const auto files =
                    base::fs::get_recursive_files(p.string(), fa.all_files().include_hidden());
                hbb::Message resp;
                auto* dir = resp.mutable_file_response()->mutable_dir();
                dir->set_id(fa.all_files().id());
                dir->set_path(p.string());
                for (const auto& f : files) *dir->add_entries() = f;
                (void)send_message(resp);
                break;
            }
            case hbb::FileAction::kReadEmptyDirs: {
                const auto p = resolve_server_path(ctx_->auth.file_root_dir,
                                                   fa.read_empty_dirs().path());
                const auto dirs = base::fs::get_empty_dirs_recursive(
                    p.string(), fa.read_empty_dirs().include_hidden());
                hbb::Message resp;
                auto* out = resp.mutable_file_response()->mutable_empty_dirs();
                out->set_path(p.string());
                for (const auto& d : dirs) *out->add_empty_dirs() = d;
                (void)send_message(resp);
                break;
            }
            case hbb::FileAction::kCreate: {
                const auto p = resolve_server_path(ctx_->auth.file_root_dir, fa.create().path());
                base::fs::create_dir(p.string());
                hbb::Message resp;
                resp.mutable_file_response()->mutable_done()->set_id(fa.create().id());
                (void)send_message(resp);
                break;
            }
            case hbb::FileAction::kRemoveFile: {
                const auto p =
                    resolve_server_path(ctx_->auth.file_root_dir, fa.remove_file().path());
                base::fs::remove_file(p.string());
                hbb::Message resp;
                auto* dn = resp.mutable_file_response()->mutable_done();
                dn->set_id(fa.remove_file().id());
                dn->set_file_num(fa.remove_file().file_num());
                (void)send_message(resp);
                break;
            }
            case hbb::FileAction::kRemoveDir: {
                const auto p =
                    resolve_server_path(ctx_->auth.file_root_dir, fa.remove_dir().path());
                if (fa.remove_dir().recursive()) {
                    std::filesystem::remove_all(p);
                } else {
                    base::fs::remove_all_empty_dir(p.string());
                }
                hbb::Message resp;
                resp.mutable_file_response()->mutable_done()->set_id(fa.remove_dir().id());
                (void)send_message(resp);
                break;
            }
            case hbb::FileAction::kRename: {
                const auto p = resolve_server_path(ctx_->auth.file_root_dir, fa.rename().path());
                base::fs::rename_file(p.string(), fa.rename().new_name());
                hbb::Message resp;
                resp.mutable_file_response()->mutable_done()->set_id(fa.rename().id());
                (void)send_message(resp);
                break;
            }
            case hbb::FileAction::kSend: {
                // Client requests downloading file(s) from server.
                const auto& req = fa.send();
                const auto p = resolve_server_path(ctx_->auth.file_root_dir, req.path());
                auto job = base::fs::TransferJob::new_read(req.id(), p.string(),
                                                           req.include_hidden());
                job.set_file_num(req.file_num());
                // Stream all blocks immediately for the requested file(s).
                while (auto blk = job.read()) {
                    hbb::Message bmsg;
                    *bmsg.mutable_file_response()->mutable_block() = std::move(*blk);
                    if (!send_message(bmsg)) break;
                }
                hbb::Message done;
                auto* dn = done.mutable_file_response()->mutable_done();
                dn->set_id(req.id());
                dn->set_file_num(job.file_num());
                (void)send_message(done);
                break;
            }
            case hbb::FileAction::kReceive: {
                // Client initiates uploading file(s) to server.
                const auto& req = fa.receive();
                auto p = resolve_server_path(ctx_->auth.file_root_dir, req.path());
                std::vector<hbb::FileEntry> entries(req.files().begin(), req.files().end());
                std::error_code ec;
                if (!entries.empty() && !entries[0].name().empty() &&
                    (std::filesystem::is_directory(p, ec) ||
                     p.filename() != entries[0].name())) {
                    std::filesystem::create_directories(p, ec);
                    p = base::fs::join_validated_path(p, entries[0].name());
                }
                auto job = base::fs::TransferJob::new_write(req.id(), p.string(),
                                                            std::move(entries));
                job.set_file_num(req.file_num());
                write_jobs_.insert_or_assign(req.id(), std::move(job));
                break;
            }
            case hbb::FileAction::kCancel: {
                write_jobs_.erase(fa.cancel().id());
                read_jobs_.erase(fa.cancel().id());
                break;
            }
            default:
                break;
        }
    } catch (const std::exception& e) {
        send_file_err(0, 0, e.what());
    }
}

void ServerConnection::handle_terminal_action(const hbb::TerminalAction& ta) {
    bool allowed = false;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        allowed = perms_.terminal;
    }
    if (!allowed || !ctx_->terminal) {
        hbb::Message em;
        em.mutable_terminal_response()->mutable_error()->set_message("Terminal disabled");
        (void)send_message(em);
        return;
    }

    auto on_output = [this](int32_t tid, const std::vector<uint8_t>& data, bool exited,
                            int32_t exit_code) {
        if (!data.empty()) {
            hbb::Message dmsg;
            auto* td = dmsg.mutable_terminal_response()->mutable_data();
            td->set_terminal_id(tid);
            if (data.size() >= 256) {
                const auto z = hbb_common::compress(data);
                td->set_data(z.data(), z.size());
                td->set_compressed(true);
            } else {
                td->set_data(data.data(), data.size());
                td->set_compressed(false);
            }
            (void)send_message(dmsg);
        }
        if (exited) {
            hbb::Message cmsg;
            auto* tc = cmsg.mutable_terminal_response()->mutable_closed();
            tc->set_terminal_id(tid);
            tc->set_exit_code(exit_code);
            (void)send_message(cmsg);
        }
    };

    if (auto immediate = ctx_->terminal->handle_action(ta, std::move(on_output))) {
        hbb::Message resp;
        *resp.mutable_terminal_response() = std::move(*immediate);
        (void)send_message(resp);
    }
}

void ServerConnection::handle_port_forward_channel(const hbb::PortForwardChannel& pf) {
    bool allowed = false;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        allowed = perms_.port_forward;
    }
    if (!allowed) return;

    switch (pf.union_case()) {
        case hbb::PortForwardChannel::kOpen: {
            const auto& op = pf.open();
            const int32_t ch_id = op.channel_id();
            const int fd =
                connect_tcp_nonblocking(op.host(), static_cast<uint16_t>(op.port()), 5000);
            hbb::Message resp;
            auto* opened = resp.mutable_port_forward_channel()->mutable_opened();
            opened->set_channel_id(ch_id);
            if (fd < 0) {
                opened->set_success(false);
                opened->set_message("Failed to connect to " + op.host() + ":" +
                                    std::to_string(op.port()));
                (void)send_message(resp);
                return;
            }
            opened->set_success(true);
            opened->set_window(256 * 1024);
            (void)send_message(resp);

            auto st = std::make_shared<PortForwardChannelState>();
            st->channel_id = ch_id;
            st->fd = fd;
            st->reader_thread = std::thread([this, st]() {
                uint8_t buf[16384];
                while (!st->closed.load(std::memory_order_acquire) &&
                       !stop_.load(std::memory_order_acquire)) {
                    struct pollfd pfd{};
                    pfd.fd = st->fd;
                    pfd.events = POLLIN;
                    const int prc = ::poll(&pfd, 1, 50);
                    if (prc < 0) break;
                    if (prc == 0) continue;
                    const ssize_t n = ::recv(st->fd, buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    hbb::Message dm;
                    auto* d = dm.mutable_port_forward_channel()->mutable_data();
                    d->set_channel_id(st->channel_id);
                    d->set_data(buf, static_cast<size_t>(n));
                    if (!send_message(dm)) break;
                }
                if (!st->closed.exchange(true, std::memory_order_acq_rel) &&
                    !stop_.load(std::memory_order_acquire)) {
                    hbb::Message cm;
                    cm.mutable_port_forward_channel()->mutable_close()->set_channel_id(
                        st->channel_id);
                    (void)send_message(cm);
                }
            });
            std::lock_guard<std::mutex> lk(pf_mu_);
            pf_channels_[ch_id] = std::move(st);
            break;
        }
        case hbb::PortForwardChannel::kData: {
            const auto& d = pf.data();
            std::shared_ptr<PortForwardChannelState> st;
            {
                std::lock_guard<std::mutex> lk(pf_mu_);
                auto it = pf_channels_.find(d.channel_id());
                if (it != pf_channels_.end()) st = it->second;
            }
            if (st && st->fd >= 0 && !st->closed.load(std::memory_order_acquire)) {
                size_t off = 0;
                const auto& bytes = d.data();
                while (off < bytes.size()) {
                    const ssize_t n =
                        ::send(st->fd, bytes.data() + off, bytes.size() - off, MSG_NOSIGNAL);
                    if (n > 0) {
                        off += static_cast<size_t>(n);
                    } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        struct pollfd pfd{st->fd, POLLOUT, 0};
                        if (::poll(&pfd, 1, 2000) <= 0) break;
                    } else {
                        break;
                    }
                }
                if (off > 0) {
                    st->rx_unacked += static_cast<uint32_t>(off);
                    if (st->rx_unacked >= 64 * 1024) {
                        const uint32_t delta = st->rx_unacked;
                        st->rx_unacked = 0;
                        hbb::Message wum;
                        auto* wu = wum.mutable_port_forward_channel()->mutable_window_update();
                        wu->set_channel_id(d.channel_id());
                        wu->set_delta(delta);
                        (void)send_message(wum);
                    }
                }
            }
            break;
        }
        case hbb::PortForwardChannel::kWindowUpdate: {
            // Client acknowledged received bytes and refilled receive window credits.
            break;
        }
        case hbb::PortForwardChannel::kClose: {
            std::shared_ptr<PortForwardChannelState> st;
            {
                std::lock_guard<std::mutex> lk(pf_mu_);
                auto it = pf_channels_.find(pf.close().channel_id());
                if (it != pf_channels_.end()) {
                    st = std::move(it->second);
                    pf_channels_.erase(it);
                }
            }
            if (st) {
                st->closed.store(true, std::memory_order_release);
                if (st->fd >= 0) ::shutdown(st->fd, SHUT_RDWR);
            }
            break;
        }
        default:
            break;
    }
}

void ServerConnection::handle_cliprdr(const hbb::Cliprdr& cr) {
    bool allowed = false;
    {
        std::lock_guard<std::mutex> lk(state_mu_);
        allowed = perms_.clipboard;
    }
    if (!allowed) return;

    if (ctx_->clip_bridge) {
        const bool bridge_sends = ctx_->clip_bridge->has_sender();
        const auto replies = ctx_->clip_bridge->handle_incoming(conn_id_, cr);
        if (!bridge_sends) {
            for (const auto& r : replies) {
                hbb::Message rm;
                *rm.mutable_cliprdr() = r;
                (void)send_message(rm);
            }
        }
    }

    if (!ctx_->clipboard) return;

    switch (cr.union_case()) {
        case hbb::Cliprdr::kReady:
            ctx_->clipboard->handle_cliprdr(conn_id_,
                                            clipboard::ClipboardFile{clipboard::ClipboardFileMonitorReady{}});
            break;
        case hbb::Cliprdr::kFormatList: {
            clipboard::ClipboardFileFormatList fl;
            for (int i = 0; i < cr.format_list().formats_size(); ++i) {
                const auto& f = cr.format_list().formats(i);
                fl.format_list.emplace_back(f.id(), f.format());
            }
            ctx_->clipboard->handle_cliprdr(conn_id_, clipboard::ClipboardFile{std::move(fl)});
            break;
        }
        case hbb::Cliprdr::kFormatListResponse:
            ctx_->clipboard->handle_cliprdr(
                conn_id_, clipboard::ClipboardFile{clipboard::ClipboardFileFormatListResponse{
                              cr.format_list_response().msg_flags()}});
            break;
        case hbb::Cliprdr::kFormatDataRequest:
            ctx_->clipboard->handle_cliprdr(
                conn_id_, clipboard::ClipboardFile{clipboard::ClipboardFileFormatDataRequest{
                              cr.format_data_request().requested_format_id()}});
            break;
        case hbb::Cliprdr::kFormatDataResponse: {
            const auto& r = cr.format_data_response();
            ctx_->clipboard->handle_cliprdr(
                conn_id_, clipboard::ClipboardFile{clipboard::ClipboardFileFormatDataResponse{
                              r.msg_flags(),
                              std::vector<uint8_t>(r.format_data().begin(), r.format_data().end())}});
            break;
        }
        case hbb::Cliprdr::kFileContentsRequest: {
            const auto& r = cr.file_contents_request();
            clipboard::ClipboardFileContentsRequest out;
            out.stream_id = r.stream_id();
            out.list_index = r.list_index();
            out.dw_flags = r.dw_flags();
            out.n_position_low = r.n_position_low();
            out.n_position_high = r.n_position_high();
            out.cb_requested = r.cb_requested();
            out.have_clip_data_id = r.have_clip_data_id();
            out.clip_data_id = r.clip_data_id();
            ctx_->clipboard->handle_cliprdr(conn_id_, clipboard::ClipboardFile{out});
            break;
        }
        case hbb::Cliprdr::kTryEmpty:
            ctx_->clipboard->handle_cliprdr(conn_id_,
                                            clipboard::ClipboardFile{clipboard::ClipboardFileTryEmpty{}});
            break;
        default:
            break;
    }
}

void ServerConnection::handle_misc(const hbb::Misc& misc) {
    switch (misc.union_case()) {
        case hbb::Misc::kChatMessage: {
            if (ctx_->auth.on_chat_message) {
                ctx_->auth.on_chat_message(conn_id_, misc.chat_message().text());
            }
            break;
        }
        case hbb::Misc::kSwitchDisplay: {
            const int32_t d = misc.switch_display().display();
            current_display_ = d;
            if (ctx_->video) ctx_->video->switch_display(conn_id_, d);
            if (ctx_->display) {
                if (auto sd = ctx_->display->build_switch_display(d)) {
                    hbb::Message resp;
                    *resp.mutable_misc()->mutable_switch_display() = std::move(*sd);
                    (void)send_message(resp);
                }
            }
            break;
        }
        case hbb::Misc::kMessageQuery: {
            const int32_t d = misc.message_query().switch_display();
            if (ctx_->display) {
                if (auto sd = ctx_->display->build_switch_display(d)) {
                    hbb::Message resp;
                    *resp.mutable_misc()->mutable_switch_display() = std::move(*sd);
                    (void)send_message(resp);
                }
            }
            break;
        }
        case hbb::Misc::kRefreshVideo:
        case hbb::Misc::kRefreshVideoDisplay: {
            if (ctx_->video) ctx_->video->request_keyframe(conn_id_);
            break;
        }
        case hbb::Misc::kOption: {
            const auto& opt = misc.option();
            if (opt.image_quality() != hbb::ImageQuality::NotSet) {
                quality_ = map_quality(opt.image_quality());
            }
            if (opt.custom_fps() > 0) fps_ = static_cast<uint32_t>(opt.custom_fps());
            if (opt.has_supported_decoding()) {
                codec_ = pick_codec_from_decoding(opt.supported_decoding());
            }
            if (opt.block_input() != hbb::OptionMessage::NotSet && ctx_->input &&
                perms_.block_input) {
                const bool blk = (opt.block_input() == hbb::OptionMessage::Yes);
                ctx_->input->set_input_blocked(blk);
                hbb::Message bn;
                bn.mutable_misc()->mutable_back_notification()->set_block_input_state(
                    blk ? hbb::BackNotification::BlkOnSucceeded
                        : hbb::BackNotification::BlkOffSucceeded);
                (void)send_message(bn);
            }
            if (subscribed_video_ && ctx_->video) {
                ctx_->video->add_subscriber(
                    conn_id_, current_display_, codec_, quality_, fps_,
                    [this](int32_t /*cid*/, const hbb::Message& vmsg) {
                        (void)send_message(vmsg);
                    });
            }
            break;
        }
        case hbb::Misc::kTogglePrivacyMode: {
            const auto& tpm = misc.toggle_privacy_mode();
            hbb::Message resp;
            auto* bn = resp.mutable_misc()->mutable_back_notification();
            bn->set_impl_key(tpm.impl_key());
            if (!perms_.privacy_mode || !ctx_->privacy) {
                bn->set_privacy_mode_state(hbb::BackNotification::PrvOnFailedDenied);
                (void)send_message(resp);
                break;
            }
            if (tpm.on()) {
                std::string err;
                if (ctx_->privacy->turn_on(conn_id_, tpm.impl_key(), err)) {
                    bn->set_privacy_mode_state(hbb::BackNotification::PrvOnSucceeded);
                } else {
                    const auto st = ctx_->privacy->state_for(conn_id_);
                    bn->set_privacy_mode_state(
                        st == privacy_mode::PrivacyModeState::OnByOther
                            ? hbb::BackNotification::PrvOnByOther
                            : hbb::BackNotification::PrvOnFailed);
                    bn->set_details(err);
                }
            } else {
                if (ctx_->privacy->turn_off(conn_id_)) {
                    bn->set_privacy_mode_state(hbb::BackNotification::PrvOffSucceeded);
                } else {
                    bn->set_privacy_mode_state(hbb::BackNotification::PrvOffFailed);
                }
            }
            (void)send_message(resp);
            break;
        }
        case hbb::Misc::kToggleVirtualDisplay: {
            const auto& tvd = misc.toggle_virtual_display();
            if (ctx_->virtual_display) {
                std::string err;
                if (tvd.on()) {
                    (void)ctx_->virtual_display->plug_in(conn_id_, 1920, 1080, 60, err);
                } else {
                    (void)ctx_->virtual_display->plug_out(static_cast<uint32_t>(tvd.display()),
                                                          err);
                }
                if (ctx_->display) {
                    hbb::Message pi_msg;
                    *pi_msg.mutable_peer_info() =
                        ctx_->display->build_peer_info(ctx_->auth.version, current_display_);
                    (void)send_message(pi_msg);
                }
            }
            break;
        }
        case hbb::Misc::kRequestCursorData: {
            if (ctx_->video) {
                if (auto cd = ctx_->video->cached_cursor_data(misc.request_cursor_data())) {
                    hbb::Message cm;
                    *cm.mutable_cursor_data() = std::move(*cd);
                    (void)send_message(cm);
                }
            }
            break;
        }
        case hbb::Misc::kElevationRequest: {
            hbb::Message resp;
            if (ctx_->elevation) {
                const auto er = ctx_->elevation->handle_request(misc.elevation_request());
                resp.mutable_misc()->set_elevation_response(er.granted ? "OK" : er.message);
            } else {
                resp.mutable_misc()->set_elevation_response("Elevation service unavailable");
            }
            (void)send_message(resp);
            break;
        }
        case hbb::Misc::kPluginRequest: {
            const auto& preq = misc.plugin_request();
            if (ctx_->plugins) {
                auto [ok_bytes, failure] = ctx_->plugins->dispatch(preq);
                if (failure.has_value()) {
                    hbb::Message resp;
                    *resp.mutable_misc()->mutable_plugin_failure() = std::move(*failure);
                    (void)send_message(resp);
                } else if (ok_bytes.has_value()) {
                    hbb::Message resp;
                    auto* pr = resp.mutable_misc()->mutable_plugin_request();
                    pr->set_id(preq.id());
                    pr->set_content(ok_bytes->data(), ok_bytes->size());
                    (void)send_message(resp);
                }
            } else {
                hbb::Message resp;
                auto* pf = resp.mutable_misc()->mutable_plugin_failure();
                pf->set_id(preq.id());
                pf->set_msg("Plugin registry unavailable");
                (void)send_message(resp);
            }
            break;
        }
        case hbb::Misc::kChangeDisplayResolution: {
            const auto& dr = misc.change_display_resolution();
            if (dr.has_resolution() && dr.resolution().width() > 0 && dr.resolution().height() > 0) {
                (void)platform::change_display_resolution(
                    dr.display(), static_cast<uint32_t>(dr.resolution().width()),
                    static_cast<uint32_t>(dr.resolution().height()));
            }
            break;
        }
        case hbb::Misc::kCloseReason: {
            stop_.store(true, std::memory_order_release);
            break;
        }
        default:
            break;
    }
}

void ServerConnection::cleanup() {
    if (subscribed_video_ && ctx_ && ctx_->video) {
        ctx_->video->remove_subscriber(conn_id_);
        subscribed_video_ = false;
    }
    if (subscribed_camera_ && ctx_ && ctx_->camera) {
        ctx_->camera->remove_subscriber(conn_id_);
        subscribed_camera_ = false;
    }
    if (subscribed_audio_ && ctx_ && ctx_->audio) {
        ctx_->audio->remove_subscriber(conn_id_);
        subscribed_audio_ = false;
    }
    if (ctx_ && ctx_->recorder && ctx_->recorder->is_recording(conn_id_)) {
        (void)ctx_->recorder->stop_recording(conn_id_);
    }
    if (ctx_ && ctx_->switch_sides) {
        ctx_->switch_sides->cancel_for_connection(conn_id_);
    }
    if (ctx_ && ctx_->voice_call) {
        ctx_->voice_call->on_connection_closed(conn_id_);
    }
    if (ctx_ && ctx_->clip_bridge) {
        ctx_->clip_bridge->on_connection_closed(conn_id_);
    }
    if (ctx_ && ctx_->input) {
        ctx_->input->on_connection_closed(conn_id_);
    }
    if (ctx_ && ctx_->privacy) {
        ctx_->privacy->on_connection_closed(conn_id_);
    }
    if (ctx_ && ctx_->terminal) {
        ctx_->terminal->on_connection_closed();
    }
    if (ctx_ && ctx_->virtual_display) {
        (void)ctx_->virtual_display->plug_out_for_connection(conn_id_);
    }
    std::unordered_map<int32_t, std::shared_ptr<PortForwardChannelState>> chans;
    {
        std::lock_guard<std::mutex> lk(pf_mu_);
        chans.swap(pf_channels_);
    }
    for (auto& [id, st] : chans) {
        st->closed.store(true, std::memory_order_release);
        if (st->fd >= 0) ::shutdown(st->fd, SHUT_RDWR);
    }
    chans.clear();
    write_jobs_.clear();
    read_jobs_.clear();
}

}  // namespace rustdesk::server
