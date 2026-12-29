// SPDX-License-Identifier: AGPL-3.0-only
// client.cpp — C++20 implementation of modern src/client.rs + src/client/io_loop.rs
// + src/client/file_trait.rs (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/client/client.hpp>
#include <rustdesk/client/client_engines.hpp>

#include <base/fs.hpp>
#include <hbb_common/compress.hpp>
#include <hbb_common/lib.hpp>
#include <hbb_common/transport_ext.hpp>
#include <hbb_common/webrtc.hpp>
#include <rustdesk/rendezvous_mediator.hpp>
#include <rustdesk/server/connection.hpp>

#include <sodium.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace rustdesk::client {

namespace {

void ensure_sodium() {
    static const int rc = sodium_init();
    (void)rc;
}

std::string to_upper_fp(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

hbb::SupportedDecoding::PreferCodec map_prefer_codec(scrap::CodecFormat fmt) {
    switch (fmt) {
        case scrap::CodecFormat::VP8: return hbb::SupportedDecoding::VP8;
        case scrap::CodecFormat::VP9: return hbb::SupportedDecoding::VP9;
        case scrap::CodecFormat::AV1: return hbb::SupportedDecoding::AV1;
        case scrap::CodecFormat::H264: return hbb::SupportedDecoding::H264;
        case scrap::CodecFormat::H265: return hbb::SupportedDecoding::H265;
    }
    return hbb::SupportedDecoding::VP9;
}

}  // namespace

struct RustDeskClient::Impl {
    mutable std::mutex send_mu;
    mutable std::mutex state_mu;
    std::condition_variable sync_cv;

    std::optional<hbb_common::Stream> stream;
    ClientCallbacks callbacks;
    hbb::PeerInfo peer_info;
    std::vector<uint8_t> issued_td_token;
    uint32_t negotiated_kx = 0;

    std::atomic<bool> connected{false};
    std::atomic<bool> stop{false};
    std::thread io_thread;

    // Video decoders (lazily initialized on first frame of each codec).
    std::unique_ptr<scrap::Decoder> vp8_dec;
    std::unique_ptr<scrap::Decoder> vp9_dec;
    std::unique_ptr<scrap::AomDecoder> av1_dec;
    std::unique_ptr<scrap::FfmpegDecoder> h264_dec;
    std::unique_ptr<scrap::FfmpegDecoder> h265_dec;
    std::optional<DecodedFrame> latest_frame;
    std::unique_ptr<scrap::WebmRecorder> recorder;
    std::filesystem::path pending_record_path;
    bool recording_requested = false;
    std::chrono::steady_clock::time_point record_start;

    // Audio decoder & bounded LRU cursor shape cache (RustDesk 1.5.0+ cursor_id protocol).
    ClientAudioHandler audio;
    CursorStore cursor_store{64};

    // Quality & delay stats.
    QualityStats stats;

    // Synchronous file-transfer helpers (protected by state_mu + sync_cv).
    std::optional<hbb::FileDirectory> pending_dir;
    bool waiting_dir = false;
    struct DownloadWait {
        int32_t job_id = 0;
        std::ofstream ofs;
        bool done = false;
        std::string error;
    };
    std::unordered_map<int32_t, std::shared_ptr<DownloadWait>> downloads;
    std::unordered_map<int32_t, bool> upload_done;

    bool send_locked(const hbb::Message& msg) {
        if (!stream.has_value() || stop.load(std::memory_order_acquire)) return false;
        try {
            return stream->send(msg);
        } catch (...) {
            return false;
        }
    }

    bool send(const hbb::Message& msg) {
        std::lock_guard<std::mutex> lk(send_mu);
        return send_locked(msg);
    }

    void decode_and_deliver_frames(scrap::CodecFormat codec, int32_t display,
                                   const hbb::EncodedVideoFrames& frames) {
        for (int i = 0; i < frames.frames_size(); ++i) {
            const auto& ef = frames.frames(i);
            const auto* data = reinterpret_cast<const uint8_t*>(ef.data().data());
            const size_t len = ef.data().size();
            if (len == 0) continue;

            std::vector<scrap::Image> imgs;
            try {
                switch (codec) {
                    case scrap::CodecFormat::VP8:
                        if (!vp8_dec) {
                            vp8_dec = std::make_unique<scrap::Decoder>(scrap::VideoCodecId::VP8, 2);
                        }
                        imgs = vp8_dec->decode(data, len);
                        break;
                    case scrap::CodecFormat::VP9:
                        if (!vp9_dec) {
                            vp9_dec = std::make_unique<scrap::Decoder>(scrap::VideoCodecId::VP9, 2);
                        }
                        imgs = vp9_dec->decode(data, len);
                        break;
                    case scrap::CodecFormat::AV1:
                        if (!av1_dec) {
                            av1_dec = std::make_unique<scrap::AomDecoder>(2);
                        }
                        imgs = av1_dec->decode(data, len);
                        break;
                    case scrap::CodecFormat::H264:
                        if (!h264_dec) {
                            h264_dec =
                                std::make_unique<scrap::FfmpegDecoder>(scrap::CodecFormat::H264, 2);
                        }
                        imgs = h264_dec->decode(data, len);
                        break;
                    case scrap::CodecFormat::H265:
                        if (!h265_dec) {
                            h265_dec =
                                std::make_unique<scrap::FfmpegDecoder>(scrap::CodecFormat::H265, 2);
                        }
                        imgs = h265_dec->decode(data, len);
                        break;
                }
            } catch (...) {
                continue;
            }

            std::vector<DecodedFrame> decoded_batch;
            {
                std::lock_guard<std::mutex> lk(state_mu);
                stats.video_bytes_rx += len;

                for (const auto& img : imgs) {
                    if (img.is_null()) continue;
                    DecodedFrame df;
                    df.width = static_cast<uint32_t>(img.width());
                    df.height = static_cast<uint32_t>(img.height());
                    df.display = display;
                    df.codec = codec;
                    df.pts = ef.pts();
                    df.keyframe = ef.key();
                    img.rgb(/*stride_align=*/1, /*rgba=*/true, df.bgra);

                    if (recording_requested && !recorder) {
                        recorder = std::make_unique<scrap::WebmRecorder>(
                            pending_record_path, df.width, df.height, codec);
                        record_start = std::chrono::steady_clock::now();
                    }
                    if (recorder) {
                        const auto ts = static_cast<uint64_t>(
                            std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - record_start)
                                .count());
                        (void)recorder->write_video_frame(data, len, ts, ef.key());
                    }

                    latest_frame = df;
                    ++stats.frames_decoded;
                    decoded_batch.push_back(std::move(df));
                }
            }

            if (callbacks.on_video_frame) {
                for (const auto& df : decoded_batch) {
                    callbacks.on_video_frame(df);
                }
            }
        }
    }

    void handle_incoming(const hbb::Message& msg) {
        switch (msg.union_case()) {
            case hbb::Message::kVideoFrame: {
                const auto& vf = msg.video_frame();
                switch (vf.union_case()) {
                    case hbb::VideoFrame::kVp9S:
                        decode_and_deliver_frames(scrap::CodecFormat::VP9, vf.display(), vf.vp9s());
                        break;
                    case hbb::VideoFrame::kVp8S:
                        decode_and_deliver_frames(scrap::CodecFormat::VP8, vf.display(), vf.vp8s());
                        break;
                    case hbb::VideoFrame::kAv1S:
                        decode_and_deliver_frames(scrap::CodecFormat::AV1, vf.display(), vf.av1s());
                        break;
                    case hbb::VideoFrame::kH264S:
                        decode_and_deliver_frames(scrap::CodecFormat::H264, vf.display(), vf.h264s());
                        break;
                    case hbb::VideoFrame::kH265S:
                        decode_and_deliver_frames(scrap::CodecFormat::H265, vf.display(), vf.h265s());
                        break;
                    default:
                        break;
                }
                break;
            }
            case hbb::Message::kCursorPosition: {
                if (callbacks.on_cursor_pos) {
                    callbacks.on_cursor_pos(msg.cursor_position().x(), msg.cursor_position().y());
                }
                break;
            }
            case hbb::Message::kCursorData: {
                cursor_store.put(msg.cursor_data());
                if (callbacks.on_cursor_data) callbacks.on_cursor_data(msg.cursor_data());
                break;
            }
            case hbb::Message::kCursorId: {
                hbb::Message req;
                if (cursor_store.select_cursor(msg.cursor_id(), req)) {
                    if (callbacks.on_cursor_data) {
                        if (auto cur = cursor_store.current_cursor()) {
                            callbacks.on_cursor_data(*cur);
                        }
                    }
                } else {
                    (void)send(req);
                }
                break;
            }
            case hbb::Message::kAudioFrame: {
                const auto& af = msg.audio_frame();
                auto pcm = audio.decode_packet(
                    reinterpret_cast<const uint8_t*>(af.data().data()), af.data().size());
                {
                    std::lock_guard<std::mutex> lk(state_mu);
                    stats.audio_frames_decoded = audio.frames_decoded();
                    stats.last_audio_rms = audio.last_rms();
                }
                if (!pcm.empty() && callbacks.on_audio_pcm) {
                    callbacks.on_audio_pcm(pcm, audio.sample_rate(), audio.channels());
                }
                break;
            }
            case hbb::Message::kTestDelay: {
                const auto& td = msg.test_delay();
                if (!td.from_client()) {
                    const int64_t now = hbb_common::get_time();
                    const uint32_t rtt =
                        now >= td.time() ? static_cast<uint32_t>(now - td.time()) : 0u;
                    std::lock_guard<std::mutex> lk(state_mu);
                    stats.last_rtt_ms = rtt;
                    stats.target_bitrate_kbps = td.target_bitrate();
                }
                break;
            }
            case hbb::Message::kClipboard: {
                if (callbacks.on_clipboard) callbacks.on_clipboard(msg.clipboard());
                break;
            }
            case hbb::Message::kCliprdr: {
                if (callbacks.on_cliprdr) callbacks.on_cliprdr(msg.cliprdr());
                break;
            }
            case hbb::Message::kVoiceCallResponse: {
                if (callbacks.on_voice_call_response) {
                    callbacks.on_voice_call_response(msg.voice_call_response());
                }
                break;
            }
            case hbb::Message::kPeerInfo: {
                {
                    std::lock_guard<std::mutex> lk(state_mu);
                    peer_info = msg.peer_info();
                }
                if (callbacks.on_peer_info) callbacks.on_peer_info(msg.peer_info());
                break;
            }
            case hbb::Message::kFileResponse: {
                const auto& fr = msg.file_response();
                {
                    std::lock_guard<std::mutex> lk(state_mu);
                    if (fr.has_dir() && waiting_dir) {
                        pending_dir = fr.dir();
                        waiting_dir = false;
                        sync_cv.notify_all();
                    } else if (fr.has_block()) {
                        auto it = downloads.find(fr.block().id());
                        if (it != downloads.end()) {
                            std::vector<uint8_t> raw(fr.block().data().begin(),
                                                     fr.block().data().end());
                            if (fr.block().compressed()) {
                                raw = hbb_common::decompress(raw);
                            }
                            it->second->ofs.write(reinterpret_cast<const char*>(raw.data()),
                                                  static_cast<std::streamsize>(raw.size()));
                        }
                    } else if (fr.has_done()) {
                        auto it = downloads.find(fr.done().id());
                        if (it != downloads.end()) {
                            it->second->ofs.flush();
                            it->second->ofs.close();
                            it->second->done = true;
                            sync_cv.notify_all();
                        }
                        upload_done[fr.done().id()] = true;
                        sync_cv.notify_all();
                    } else if (fr.has_error()) {
                        auto it = downloads.find(fr.error().id());
                        if (it != downloads.end()) {
                            it->second->error = fr.error().error();
                            it->second->done = true;
                            sync_cv.notify_all();
                        }
                    }
                }
                if (callbacks.on_file_response) callbacks.on_file_response(fr);
                break;
            }
            case hbb::Message::kTerminalResponse: {
                if (callbacks.on_terminal_response) {
                    callbacks.on_terminal_response(msg.terminal_response());
                }
                break;
            }
            case hbb::Message::kPortForwardChannel: {
                if (callbacks.on_port_forward) callbacks.on_port_forward(msg.port_forward_channel());
                break;
            }
            case hbb::Message::kScreenshotResponse: {
                if (callbacks.on_screenshot) callbacks.on_screenshot(msg.screenshot_response());
                break;
            }
            case hbb::Message::kMisc: {
                const auto& m = msg.misc();
                if (m.has_audio_format()) {
                    audio.configure(m.audio_format().sample_rate(), m.audio_format().channels());
                } else if (m.has_chat_message()) {
                    if (callbacks.on_chat) callbacks.on_chat(m.chat_message().text());
                } else if (m.has_back_notification()) {
                    if (callbacks.on_back_notification) {
                        callbacks.on_back_notification(m.back_notification());
                    }
                } else if (m.has_permission_info()) {
                    if (callbacks.on_permission_info) {
                        callbacks.on_permission_info(m.permission_info());
                    }
                } else if (m.has_elevation_response()) {
                    if (callbacks.on_elevation_response) {
                        callbacks.on_elevation_response(m.elevation_response());
                    }
                } else if (m.has_plugin_request()) {
                    if (callbacks.on_plugin_response) {
                        callbacks.on_plugin_response(m.plugin_request());
                    }
                } else if (m.has_plugin_failure()) {
                    if (callbacks.on_plugin_failure) {
                        callbacks.on_plugin_failure(m.plugin_failure());
                    }
                } else if (m.has_close_reason()) {
                    stop.store(true, std::memory_order_release);
                    connected.store(false, std::memory_order_release);
                    if (callbacks.on_disconnected) callbacks.on_disconnected(m.close_reason());
                }
                break;
            }
            default:
                break;
        }
    }

    void run_io_loop() {
        std::string disconnect_reason;
        while (!stop.load(std::memory_order_acquire)) {
            if (!stream.has_value() || stream->peer_closed()) {
                disconnect_reason = "Peer closed connection";
                break;
            }
            std::optional<std::vector<uint8_t>> raw;
            try {
                raw = stream->next_timeout(150);
            } catch (const std::exception& e) {
                disconnect_reason = e.what();
                break;
            }
            if (!raw.has_value()) {
                if (stream->peer_closed()) {
                    disconnect_reason = "Peer closed connection";
                    break;
                }
                continue;
            }
            hbb::Message msg;
            if (!msg.ParseFromArray(raw->data(), static_cast<int>(raw->size()))) continue;
            handle_incoming(msg);
        }
        connected.store(false, std::memory_order_release);
        if (callbacks.on_disconnected && !disconnect_reason.empty() &&
            !stop.load(std::memory_order_acquire)) {
            callbacks.on_disconnected(disconnect_reason);
        }
    }
};

RustDeskClient::RustDeskClient() : impl_(std::make_unique<Impl>()) {}
RustDeskClient::~RustDeskClient() { disconnect(); }

ClientConnectResult RustDeskClient::connect_tcp(const std::string& host_port,
                                                const ClientConnectOptions& opts) {
    try {
        auto tcp = hbb_common::connect_tcp_target(host_port, opts.connect_timeout_ms);
        return connect_stream(hbb_common::Stream::from(std::move(tcp)), opts);
    } catch (const std::exception& e) {
        ClientConnectResult r;
        r.error = e.what();
        return r;
    }
}

ClientConnectResult RustDeskClient::connect_ws(const std::string& ws_url,
                                               const ClientConnectOptions& opts) {
    try {
        auto ws = hbb_common::connect_ws_target(ws_url, opts.connect_timeout_ms);
        return connect_stream(hbb_common::Stream::from_ws(std::move(ws)), opts);
    } catch (const std::exception& e) {
        ClientConnectResult r;
        r.error = e.what();
        return r;
    }
}

ClientConnectResult RustDeskClient::connect_webrtc(
    const std::function<std::string(const std::string& offer_endpoint)>& exchange_sdp,
    const ClientConnectOptions& opts, const std::string& bind_ip) {
    try {
        hbb_common::WebRtcOptions wopts;
        wopts.role = hbb_common::WebRtcRole::Offerer;
        wopts.bind_ip = bind_ip;
        wopts.bind_port = 0;
        wopts.gather_stun = false;
        auto rtc = hbb_common::WebRTCStream::create(wopts);
        const std::string answer = exchange_sdp(rtc.local_endpoint());
        if (answer.empty()) {
            ClientConnectResult r;
            r.error = "Empty WebRTC answer endpoint";
            return r;
        }
        rtc.set_remote_endpoint(answer);
        if (!rtc.wait_connected(opts.connect_timeout_ms)) {
            rtc.close();
            ClientConnectResult r;
            r.error = "WebRTC DTLS handshake timed out";
            return r;
        }
        return connect_stream(hbb_common::Stream::from_webrtc(std::move(rtc)), opts);
    } catch (const std::exception& e) {
        ClientConnectResult r;
        r.error = e.what();
        return r;
    }
}

ClientConnectResult RustDeskClient::connect_stream(hbb_common::Stream stream,
                                                   const ClientConnectOptions& opts) {
    disconnect();
    ensure_sodium();

    ClientConnectResult res;
    impl_->stop.store(false, std::memory_order_release);
    impl_->callbacks = opts.callbacks;
    impl_->stream.emplace(std::move(stream));
    impl_->stream->set_max_packet_length(16 * 1024);

    try {
        // 1. Receive SignedId from server.
        const auto raw_sid = impl_->stream->next_timeout(opts.connect_timeout_ms);
        if (!raw_sid.has_value()) {
            res.error = "Timeout waiting for SignedId";
            disconnect();
            return res;
        }
        hbb::Message m_sid;
        if (!m_sid.ParseFromArray(raw_sid->data(), static_cast<int>(raw_sid->size())) ||
            !m_sid.has_signed_id()) {
            res.error = "Expected SignedId";
            disconnect();
            return res;
        }

        const std::vector<uint8_t> signed_blob(m_sid.signed_id().id().begin(),
                                               m_sid.signed_id().id().end());
        hbb::IdPk id_pk;
        if (opts.expected_server_ed25519_pk.size() == crypto_sign_PUBLICKEYBYTES) {
            const auto verified =
                rendezvous::verify_and_parse_id_pk(signed_blob, opts.expected_server_ed25519_pk);
            if (!verified.has_value()) {
                res.error = "Server Ed25519 SignedId verification failed";
                disconnect();
                return res;
            }
            id_pk = *verified;
        } else {
            // Unpinned host: strip 64-byte Ed25519 signature prefix to read IdPk.
            if (signed_blob.size() <= crypto_sign_BYTES ||
                !id_pk.ParseFromArray(signed_blob.data() + crypto_sign_BYTES,
                                      static_cast<int>(signed_blob.size() - crypto_sign_BYTES))) {
                res.error = "Malformed SignedId payload";
                disconnect();
                return res;
            }
        }

        // 2. Key Exchange / WebRTC DTLS fingerprint verification.
        if (impl_->stream->is_webrtc()) {
            const auto remote_fp = impl_->stream->dtls_fingerprint(/*local=*/false);
            if (!remote_fp.has_value() || id_pk.dtls_fingerprint().empty() ||
                to_upper_fp(*remote_fp) != to_upper_fp(id_pk.dtls_fingerprint())) {
                res.error = "WebRTC DTLS certificate fingerprint does not match SignedId";
                disconnect();
                return res;
            }
            res.verified_remote_dtls_fp = *remote_fp;
            res.negotiated_kx_version = 0;
            impl_->stream->set_key({});

            hbb::Message pk_msg;
            pk_msg.mutable_public_key()->set_kx_version(0);
            if (!impl_->send(pk_msg)) {
                res.error = "Failed to send WebRTC PublicKey ack";
                disconnect();
                return res;
            }
        } else {
            const std::vector<uint8_t> server_eph_pk(id_pk.pk().begin(), id_pk.pk().end());
            if (server_eph_pk.size() != crypto_box_PUBLICKEYBYTES) {
                res.error = "Invalid server ephemeral X25519 key";
                disconnect();
                return res;
            }
            std::vector<uint8_t> my_eph_pk(crypto_box_PUBLICKEYBYTES);
            std::vector<uint8_t> my_eph_sk(crypto_box_SECRETKEYBYTES);
            crypto_box_keypair(my_eph_pk.data(), my_eph_sk.data());

            std::vector<uint8_t> sym_key(crypto_secretbox_KEYBYTES);
            randombytes_buf(sym_key.data(), sym_key.size());

            std::vector<uint8_t> sealed(sym_key.size() + crypto_box_MACBYTES);
            const uint8_t zero_nonce[crypto_box_NONCEBYTES]{};
            if (crypto_box_easy(sealed.data(), sym_key.data(), sym_key.size(), zero_nonce,
                                server_eph_pk.data(), my_eph_sk.data()) != 0) {
                res.error = "crypto_box_easy failed";
                disconnect();
                return res;
            }

            const uint32_t picked = hbb_common::kx_version_for(id_pk.kx_version());
            hbb::Message pk_msg;
            auto* p = pk_msg.mutable_public_key();
            p->set_asymmetric_value(my_eph_pk.data(), my_eph_pk.size());
            p->set_symmetric_value(sealed.data(), sealed.size());
            p->set_kx_version(picked);
            if (!impl_->send(pk_msg)) {
                res.error = "Failed to send PublicKey";
                disconnect();
                return res;
            }

            hbb_common::KxTranscript transcript;
            transcript.initiator_pk = my_eph_pk;
            transcript.responder_pk = server_eph_pk;
            transcript.advertised = id_pk.kx_version();
            transcript.picked = picked;
            impl_->stream->set_negotiated_key(sym_key, /*is_initiator=*/true, transcript);
            res.negotiated_kx_version = picked;
            impl_->negotiated_kx = picked;
        }

        impl_->stream->set_max_packet_length(hbb_common::kMaxFrameLength);

        // 3. Receive Hash { salt, challenge }.
        const auto raw_hash = impl_->stream->next_timeout(opts.connect_timeout_ms);
        if (!raw_hash.has_value()) {
            res.error = "Timeout waiting for Hash challenge";
            disconnect();
            return res;
        }
        hbb::Message m_hash;
        if (!m_hash.ParseFromArray(raw_hash->data(), static_cast<int>(raw_hash->size())) ||
            !m_hash.has_hash()) {
            res.error = "Expected Hash challenge";
            disconnect();
            return res;
        }
        const std::string salt = m_hash.hash().salt();
        const std::string challenge = m_hash.hash().challenge();

        // 4. Build and send LoginRequest.
        hbb::Message lr_msg;
        auto* lr = lr_msg.mutable_login_request();
        lr->set_username(opts.remote_id);
        lr->set_my_id(opts.my_id);
        lr->set_my_name(opts.my_name);
        lr->set_my_platform(opts.my_platform);
        lr->set_version(opts.version);
        lr->set_trusted_device_v2_supported(true);
        if (!opts.password.empty()) {
            const auto resp_hash =
                server::compute_password_challenge_response(opts.password, salt, challenge);
            lr->set_password(resp_hash.data(), resp_hash.size());
        }
        if (!opts.os_username.empty()) {
            lr->mutable_os_login()->set_username(opts.os_username);
            lr->mutable_os_login()->set_password(opts.os_password);
        }
        if (!opts.trusted_device_v2_token.empty()) {
            lr->set_trusted_device_v2_token(opts.trusted_device_v2_token.data(),
                                            opts.trusted_device_v2_token.size());
        }
        switch (opts.mode) {
            case ClientMode::FileTransfer: lr->mutable_file_transfer(); break;
            case ClientMode::PortForward: lr->mutable_port_forward()->set_multiplex(true); break;
            case ClientMode::ViewCamera: lr->mutable_view_camera(); break;
            case ClientMode::Terminal: lr->mutable_terminal(); break;
            case ClientMode::RemoteDesktop:
            default: break;
        }
        auto* opt = lr->mutable_option();
        opt->set_image_quality(opts.quality);
        opt->set_custom_fps(opts.custom_fps);
        auto* sd = opt->mutable_supported_decoding();
        sd->set_ability_vp8(1);
        sd->set_ability_vp9(1);
        sd->set_ability_av1(1);
        sd->set_ability_h264(1);
        sd->set_ability_h265(1);
        sd->set_prefer(map_prefer_codec(opts.preferred_codec));

        if (!impl_->send(lr_msg)) {
            res.error = "Failed to send LoginRequest";
            disconnect();
            return res;
        }

        // 5. Receive LoginResponse (handling optional 2FA challenge).
        auto wait_login_resp = [&]() -> std::optional<hbb::LoginResponse> {
            const auto raw = impl_->stream->next_timeout(opts.connect_timeout_ms);
            if (!raw.has_value()) return std::nullopt;
            hbb::Message m;
            if (!m.ParseFromArray(raw->data(), static_cast<int>(raw->size())) ||
                !m.has_login_response()) {
                return std::nullopt;
            }
            return m.login_response();
        };

        auto lresp = wait_login_resp();
        if (!lresp.has_value()) {
            res.error = "Timeout waiting for LoginResponse";
            disconnect();
            return res;
        }

        if (lresp->has_error() && lresp->error() == "2FA_REQUIRED") {
            res.two_fa_required = true;
            res.enable_trusted_devices = lresp->enable_trusted_devices();
            if (opts.totp_code.empty()) {
                res.error = "2FA_REQUIRED";
                disconnect();
                return res;
            }
            hbb::Message a2_msg;
            auto* a2 = a2_msg.mutable_auth_2fa();
            a2->set_code(opts.totp_code);
            a2->set_trust_this_device(opts.trust_this_device);
            if (!impl_->send(a2_msg)) {
                res.error = "Failed to send Auth2FA";
                disconnect();
                return res;
            }
            lresp = wait_login_resp();
            if (!lresp.has_value()) {
                res.error = "Timeout waiting for 2FA LoginResponse";
                disconnect();
                return res;
            }
        }

        if (lresp->has_error()) {
            res.error = lresp->error();
            disconnect();
            return res;
        }

        res.success = true;
        res.enable_trusted_devices = lresp->enable_trusted_devices();
        if (lresp->has_peer_info()) {
            res.peer_info = lresp->peer_info();
            std::lock_guard<std::mutex> lk(impl_->state_mu);
            impl_->peer_info = lresp->peer_info();
        }
        if (!lresp->trusted_device_v2_token().empty()) {
            res.issued_trusted_device_v2_token.assign(lresp->trusted_device_v2_token().begin(),
                                                      lresp->trusted_device_v2_token().end());
            std::lock_guard<std::mutex> lk(impl_->state_mu);
            impl_->issued_td_token = res.issued_trusted_device_v2_token;
        }

        impl_->connected.store(true, std::memory_order_release);
        if (impl_->callbacks.on_peer_info) impl_->callbacks.on_peer_info(res.peer_info);
        impl_->io_thread = std::thread([this]() { impl_->run_io_loop(); });
        return res;
    } catch (const std::exception& e) {
        res.error = e.what();
        disconnect();
        return res;
    }
}

ClientConnectResult RustDeskClient::connect_raced(
    const std::vector<TransportCandidate>& candidates, const ClientConnectOptions& opts,
    uint64_t race_timeout_ms) {
    auto outcome = ConnectionRacer::race(candidates, race_timeout_ms);
    if (!outcome.connected || !outcome.stream.has_value()) {
        ClientConnectResult r;
        r.error = outcome.errors.empty() ? "All transport candidates failed" : outcome.errors.front();
        return r;
    }
    return connect_stream(std::move(*outcome.stream), opts);
}

void RustDeskClient::disconnect(const std::string& reason) {
    if (!reason.empty() && impl_->connected.load(std::memory_order_acquire)) {
        hbb::Message msg;
        msg.mutable_misc()->set_close_reason(reason);
        (void)impl_->send(msg);
    }
    impl_->stop.store(true, std::memory_order_release);
    impl_->connected.store(false, std::memory_order_release);
    if (impl_->io_thread.joinable()) impl_->io_thread.join();
    stop_recording();
    impl_->stream.reset();
}

bool RustDeskClient::is_connected() const {
    return impl_->connected.load(std::memory_order_acquire);
}

bool RustDeskClient::send_message(const hbb::Message& msg) { return impl_->send(msg); }

bool RustDeskClient::send_mouse_move(int32_t x, int32_t y) {
    hbb::Message msg;
    auto* m = msg.mutable_mouse_event();
    m->set_mask(0);
    m->set_x(x);
    m->set_y(y);
    return impl_->send(msg);
}

bool RustDeskClient::send_mouse_button(int32_t button_mask, bool down, int32_t x, int32_t y) {
    hbb::Message msg;
    auto* m = msg.mutable_mouse_event();
    m->set_mask((button_mask << 3) | (down ? 1 : 2));
    m->set_x(x);
    m->set_y(y);
    return impl_->send(msg);
}

bool RustDeskClient::send_mouse_scroll(int32_t dx, int32_t dy) {
    hbb::Message msg;
    auto* m = msg.mutable_mouse_event();
    m->set_mask(3);
    m->set_x(dx);
    m->set_y(dy);
    return impl_->send(msg);
}

bool RustDeskClient::send_key_char(uint32_t ch, bool down, bool press) {
    hbb::Message msg;
    auto* k = msg.mutable_key_event();
    k->set_down(down);
    k->set_press(press);
    k->set_chr(ch);
    return impl_->send(msg);
}

bool RustDeskClient::send_key_control(hbb::ControlKey key, bool down, bool press) {
    hbb::Message msg;
    auto* k = msg.mutable_key_event();
    k->set_down(down);
    k->set_press(press);
    k->set_control_key(key);
    return impl_->send(msg);
}

bool RustDeskClient::send_clipboard_text(const std::string& text, bool compress_large) {
    hbb::Clipboard cb;
    cb.set_format(hbb::ClipboardFormat::Text);
    if (compress_large && text.size() >= 512) {
        const auto z = hbb_common::compress(
            std::vector<uint8_t>(text.begin(), text.end()));
        cb.set_compress(true);
        cb.set_content(z.data(), z.size());
    } else {
        cb.set_compress(false);
        cb.set_content(text);
    }
    return send_clipboard(cb);
}

bool RustDeskClient::send_clipboard(const hbb::Clipboard& cb) {
    hbb::Message msg;
    *msg.mutable_clipboard() = cb;
    return impl_->send(msg);
}

bool RustDeskClient::send_chat(const std::string& text) {
    hbb::Message msg;
    msg.mutable_misc()->mutable_chat_message()->set_text(text);
    return impl_->send(msg);
}

bool RustDeskClient::switch_display(int32_t display_idx) {
    hbb::Message msg;
    msg.mutable_misc()->mutable_switch_display()->set_display(display_idx);
    return impl_->send(msg);
}

bool RustDeskClient::refresh_video() {
    hbb::Message msg;
    msg.mutable_misc()->set_refresh_video(true);
    return impl_->send(msg);
}

bool RustDeskClient::send_option(const hbb::OptionMessage& opt) {
    hbb::Message msg;
    *msg.mutable_misc()->mutable_option() = opt;
    return impl_->send(msg);
}

bool RustDeskClient::toggle_privacy_mode(bool on, const std::string& impl_key) {
    hbb::Message msg;
    auto* tpm = msg.mutable_misc()->mutable_toggle_privacy_mode();
    tpm->set_on(on);
    tpm->set_impl_key(impl_key);
    return impl_->send(msg);
}

bool RustDeskClient::toggle_virtual_display(int32_t display_idx, bool on) {
    hbb::Message msg;
    auto* tvd = msg.mutable_misc()->mutable_toggle_virtual_display();
    tvd->set_display(display_idx);
    tvd->set_on(on);
    return impl_->send(msg);
}

bool RustDeskClient::send_test_delay() {
    hbb::Message msg;
    auto* td = msg.mutable_test_delay();
    td->set_time(hbb_common::get_time());
    td->set_from_client(true);
    td->set_last_delay(quality_stats().last_rtt_ms);
    return impl_->send(msg);
}

bool RustDeskClient::request_screenshot(int32_t display_idx, const std::string& sid) {
    hbb::Message msg;
    auto* sr = msg.mutable_screenshot_request();
    sr->set_display(display_idx);
    sr->set_sid(sid);
    return impl_->send(msg);
}

bool RustDeskClient::start_recording(const std::filesystem::path& filepath) {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    impl_->pending_record_path = filepath;
    impl_->recording_requested = true;
    impl_->recorder.reset();
    return true;
}

void RustDeskClient::stop_recording() {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    impl_->recording_requested = false;
    if (impl_->recorder) {
        impl_->recorder->finalize();
        impl_->recorder.reset();
    }
}

bool RustDeskClient::is_recording() const {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    return impl_->recording_requested;
}

std::optional<hbb::FileDirectory> RustDeskClient::read_remote_dir(const std::string& path,
                                                                  bool include_hidden,
                                                                  uint64_t timeout_ms) {
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        impl_->pending_dir.reset();
        impl_->waiting_dir = true;
    }
    hbb::Message msg;
    auto* rd = msg.mutable_file_action()->mutable_read_dir();
    rd->set_path(path);
    rd->set_include_hidden(include_hidden);
    if (!impl_->send(msg)) return std::nullopt;

    std::unique_lock<std::mutex> lk(impl_->state_mu);
    impl_->sync_cv.wait_for(lk, std::chrono::milliseconds(timeout_ms),
                            [this]() { return !impl_->waiting_dir; });
    impl_->waiting_dir = false;
    return impl_->pending_dir;
}

bool RustDeskClient::create_remote_dir(int32_t job_id, const std::string& path) {
    hbb::Message msg;
    auto* c = msg.mutable_file_action()->mutable_create();
    c->set_id(job_id);
    c->set_path(path);
    return impl_->send(msg);
}

bool RustDeskClient::remove_remote_file(int32_t job_id, const std::string& path) {
    hbb::Message msg;
    auto* r = msg.mutable_file_action()->mutable_remove_file();
    r->set_id(job_id);
    r->set_path(path);
    return impl_->send(msg);
}

bool RustDeskClient::rename_remote_file(int32_t job_id, const std::string& path,
                                        const std::string& new_name) {
    hbb::Message msg;
    auto* r = msg.mutable_file_action()->mutable_rename();
    r->set_id(job_id);
    r->set_path(path);
    r->set_new_name(new_name);
    return impl_->send(msg);
}

bool RustDeskClient::download_remote_file(int32_t job_id, const std::string& remote_path,
                                          const std::filesystem::path& local_dest_file,
                                          uint64_t timeout_ms) {
    auto dw = std::make_shared<Impl::DownloadWait>();
    dw->job_id = job_id;
    dw->ofs.open(local_dest_file, std::ios::binary | std::ios::trunc);
    if (!dw->ofs) return false;
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        impl_->downloads[job_id] = dw;
    }

    hbb::Message msg;
    auto* sr = msg.mutable_file_action()->mutable_send();
    sr->set_id(job_id);
    sr->set_path(remote_path);
    sr->set_include_hidden(true);
    sr->set_file_num(0);
    if (!impl_->send(msg)) {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        impl_->downloads.erase(job_id);
        return false;
    }

    std::unique_lock<std::mutex> lk(impl_->state_mu);
    const bool finished = impl_->sync_cv.wait_for(
        lk, std::chrono::milliseconds(timeout_ms), [&]() { return dw->done; });
    impl_->downloads.erase(job_id);
    return finished && dw->error.empty();
}

bool RustDeskClient::upload_local_file(int32_t job_id, const std::filesystem::path& local_file,
                                       const std::string& remote_dest_dir, uint64_t timeout_ms) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(local_file, ec)) return false;
    const uint64_t fsize = std::filesystem::file_size(local_file, ec);

    hbb::FileEntry fe;
    fe.set_entry_type(hbb::FileType::File);
    fe.set_name(local_file.filename().string());
    fe.set_size(fsize);

    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        impl_->upload_done.erase(job_id);
    }

    hbb::Message req;
    auto* r = req.mutable_file_action()->mutable_receive();
    r->set_id(job_id);
    r->set_path(remote_dest_dir);
    *r->add_files() = fe;
    r->set_file_num(0);
    r->set_total_size(fsize);
    if (!impl_->send(req)) return false;

    std::ifstream ifs(local_file, std::ios::binary);
    if (!ifs) return false;
    std::vector<uint8_t> buf(64 * 1024);
    uint32_t blk_id = 0;
    while (ifs) {
        ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = ifs.gcount();
        if (got <= 0) break;
        hbb::Message bm;
        auto* b = bm.mutable_file_response()->mutable_block();
        b->set_id(job_id);
        b->set_file_num(0);
        b->set_blk_id(blk_id++);
        b->set_compressed(false);
        b->set_data(buf.data(), static_cast<size_t>(got));
        if (!impl_->send(bm)) return false;
    }

    hbb::Message dn;
    dn.mutable_file_response()->mutable_done()->set_id(job_id);
    dn.mutable_file_response()->mutable_done()->set_file_num(0);
    if (!impl_->send(dn)) return false;

    std::unique_lock<std::mutex> lk(impl_->state_mu);
    return impl_->sync_cv.wait_for(lk, std::chrono::milliseconds(timeout_ms),
                                   [&]() { return impl_->upload_done.count(job_id) > 0; });
}

bool RustDeskClient::open_terminal(int32_t terminal_id, uint32_t rows, uint32_t cols) {
    hbb::Message msg;
    auto* o = msg.mutable_terminal_action()->mutable_open();
    o->set_terminal_id(terminal_id);
    o->set_rows(rows);
    o->set_cols(cols);
    return impl_->send(msg);
}

bool RustDeskClient::send_terminal_input(int32_t terminal_id, const std::string& input) {
    hbb::Message msg;
    auto* d = msg.mutable_terminal_action()->mutable_data();
    d->set_terminal_id(terminal_id);
    d->set_data(input);
    d->set_compressed(false);
    return impl_->send(msg);
}

bool RustDeskClient::resize_terminal(int32_t terminal_id, uint32_t rows, uint32_t cols) {
    hbb::Message msg;
    auto* r = msg.mutable_terminal_action()->mutable_resize();
    r->set_terminal_id(terminal_id);
    r->set_rows(rows);
    r->set_cols(cols);
    return impl_->send(msg);
}

bool RustDeskClient::close_terminal(int32_t terminal_id) {
    hbb::Message msg;
    msg.mutable_terminal_action()->mutable_close()->set_terminal_id(terminal_id);
    return impl_->send(msg);
}

bool RustDeskClient::open_port_forward(int32_t channel_id, const std::string& host, int32_t port,
                                       uint32_t window) {
    hbb::Message msg;
    auto* o = msg.mutable_port_forward_channel()->mutable_open();
    o->set_channel_id(channel_id);
    o->set_host(host);
    o->set_port(port);
    o->set_window(window);
    return impl_->send(msg);
}

bool RustDeskClient::send_port_forward_data(int32_t channel_id, const std::vector<uint8_t>& data) {
    hbb::Message msg;
    auto* d = msg.mutable_port_forward_channel()->mutable_data();
    d->set_channel_id(channel_id);
    d->set_data(data.data(), data.size());
    return impl_->send(msg);
}

bool RustDeskClient::close_port_forward(int32_t channel_id) {
    hbb::Message msg;
    msg.mutable_port_forward_channel()->mutable_close()->set_channel_id(channel_id);
    return impl_->send(msg);
}

bool RustDeskClient::send_voice_call_request(bool connect) {
    hbb::Message msg;
    auto* v = msg.mutable_voice_call_request();
    v->set_req_timestamp(hbb_common::get_time());
    v->set_is_connect(connect);
    return impl_->send(msg);
}

bool RustDeskClient::send_cliprdr(const hbb::Cliprdr& cr) {
    hbb::Message msg;
    *msg.mutable_cliprdr() = cr;
    return impl_->send(msg);
}

bool RustDeskClient::send_elevation_request(bool direct, const std::string& username,
                                            const std::string& password) {
    hbb::Message msg;
    auto* er = msg.mutable_misc()->mutable_elevation_request();
    if (direct) {
        er->set_direct(true);
    } else {
        er->mutable_logon()->set_username(username);
        er->mutable_logon()->set_password(password);
    }
    return impl_->send(msg);
}

bool RustDeskClient::send_plugin_request(const std::string& plugin_id,
                                         const std::vector<uint8_t>& content) {
    hbb::Message msg;
    auto* pr = msg.mutable_misc()->mutable_plugin_request();
    pr->set_id(plugin_id);
    pr->set_content(content.data(), content.size());
    return impl_->send(msg);
}

hbb::PeerInfo RustDeskClient::peer_info() const {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    return impl_->peer_info;
}

std::optional<DecodedFrame> RustDeskClient::latest_frame() const {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    return impl_->latest_frame;
}

std::optional<hbb::CursorData> RustDeskClient::current_cursor() const {
    return impl_->cursor_store.current_cursor();
}

size_t RustDeskClient::cursor_cache_size() const { return impl_->cursor_store.size(); }
uint64_t RustDeskClient::cursor_cache_hits() const { return impl_->cursor_store.hits(); }
uint64_t RustDeskClient::cursor_cache_misses() const { return impl_->cursor_store.misses(); }

QualityStats RustDeskClient::quality_stats() const {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    return impl_->stats;
}

std::vector<uint8_t> RustDeskClient::issued_trusted_device_token() const {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    return impl_->issued_td_token;
}

uint32_t RustDeskClient::negotiated_kx_version() const { return impl_->negotiated_kx; }

}  // namespace rustdesk::client
