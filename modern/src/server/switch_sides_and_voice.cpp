// SPDX-License-Identifier: AGPL-3.0-only
// switch_sides_and_voice.cpp — C++20 implementation of Switch Sides reverse
// control handoff, Duplex Voice Call Opus audio manager, and Elevation manager.
#include <rustdesk/server/switch_sides_and_voice.hpp>

#include <hbb_common/lib.hpp>
#include <rustdesk/platform.hpp>

#include <sodium.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>

namespace rustdesk::server {

// --- SwitchSidesCoordinator --------------------------------------------------

hbb::SwitchSidesRequest SwitchSidesCoordinator::create_request(int32_t conn_id,
                                                               const std::string& remote_peer_id,
                                                               uint32_t ttl_secs) {
    (void)sodium_init();
    SwitchSidesTicket t;
    randombytes_buf(t.uuid.data(), t.uuid.size());
    t.initiator_conn_id = conn_id;
    t.remote_peer_id = remote_peer_id;
    t.expires_at = std::chrono::steady_clock::now() + std::chrono::seconds(ttl_secs);

    {
        std::lock_guard<std::mutex> lk(mu_);
        tickets_.push_back(t);
    }

    hbb::SwitchSidesRequest req;
    req.set_uuid(t.uuid.data(), t.uuid.size());
    return req;
}

std::optional<SwitchSidesTicket> SwitchSidesCoordinator::verify_and_consume(
    const hbb::SwitchSidesResponse& resp) {
    if (resp.uuid().size() != 16) return std::nullopt;
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& t : tickets_) {
        if (t.consumed || now > t.expires_at) continue;
        if (sodium_memcmp(t.uuid.data(), resp.uuid().data(), 16) == 0) {
            t.consumed = true;
            return t;
        }
    }
    return std::nullopt;
}

void SwitchSidesCoordinator::cancel_for_connection(int32_t conn_id) {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(mu_);
    tickets_.erase(
        std::remove_if(tickets_.begin(), tickets_.end(),
                       [&](const SwitchSidesTicket& t) {
                           return t.consumed || now > t.expires_at ||
                                  t.initiator_conn_id == conn_id;
                       }),
        tickets_.end());
}

size_t SwitchSidesCoordinator::active_ticket_count() const {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lk(mu_);
    size_t n = 0;
    for (const auto& t : tickets_) {
        if (!t.consumed && now <= t.expires_at) ++n;
    }
    return n;
}

// --- VoiceCallManager --------------------------------------------------------

struct VoiceCallManager::Impl {
    uint32_t sample_rate = 48000;
    uint32_t channels = 1;
    mutable std::mutex mu;
    std::unordered_map<int32_t, VoiceCallInfo> calls;
    std::unique_ptr<magnum_opus::Encoder> enc;
    std::unique_ptr<magnum_opus::Decoder> dec;
    AudioSendFn on_send;
    PcmReceiveFn on_rx_pcm;

    Impl(uint32_t sr, uint32_t ch) : sample_rate(sr), channels(ch == 2 ? 2u : 1u) {
        const auto mch = (channels == 1) ? magnum_opus::Channels::Mono : magnum_opus::Channels::Stereo;
        enc = std::make_unique<magnum_opus::Encoder>(
            magnum_opus::Encoder::create(sample_rate, mch, magnum_opus::Application::Voip));
        dec = std::make_unique<magnum_opus::Decoder>(
            magnum_opus::Decoder::create(sample_rate, mch));
    }
};

VoiceCallManager::VoiceCallManager(uint32_t sample_rate, uint32_t channels)
    : impl_(std::make_unique<Impl>(sample_rate, channels)) {}

VoiceCallManager::~VoiceCallManager() = default;

hbb::VoiceCallRequest VoiceCallManager::start_outgoing_call(int32_t conn_id) {
    const int64_t ts = hbb_common::get_time();
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        auto& ci = impl_->calls[conn_id];
        ci.conn_id = conn_id;
        ci.state = VoiceCallState::RingingOutgoing;
        ci.request_timestamp = ts;
    }
    hbb::VoiceCallRequest req;
    req.set_req_timestamp(ts);
    req.set_is_connect(true);
    return req;
}

hbb::VoiceCallRequest VoiceCallManager::hangup(int32_t conn_id) {
    const int64_t ts = hbb_common::get_time();
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        auto& ci = impl_->calls[conn_id];
        ci.conn_id = conn_id;
        ci.state = VoiceCallState::Idle;
    }
    hbb::VoiceCallRequest req;
    req.set_req_timestamp(ts);
    req.set_is_connect(false);
    return req;
}

hbb::VoiceCallResponse VoiceCallManager::on_incoming_request(int32_t conn_id,
                                                             const hbb::VoiceCallRequest& req,
                                                             bool accept) {
    const int64_t now = hbb_common::get_time();
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        auto& ci = impl_->calls[conn_id];
        ci.conn_id = conn_id;
        ci.request_timestamp = req.req_timestamp();
        if (!req.is_connect()) {
            ci.state = VoiceCallState::Idle;
        } else if (accept) {
            ci.state = VoiceCallState::Active;
            ci.connected_at_ms = now;
        } else {
            ci.state = VoiceCallState::Idle;
        }
    }
    hbb::VoiceCallResponse resp;
    resp.set_accepted(req.is_connect() && accept);
    resp.set_req_timestamp(req.req_timestamp());
    resp.set_ack_timestamp(now);
    return resp;
}

bool VoiceCallManager::on_incoming_response(int32_t conn_id, const hbb::VoiceCallResponse& resp) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto it = impl_->calls.find(conn_id);
    if (it == impl_->calls.end()) return false;
    if (resp.accepted()) {
        it->second.state = VoiceCallState::Active;
        it->second.connected_at_ms = resp.ack_timestamp();
        return true;
    }
    it->second.state = VoiceCallState::Idle;
    return false;
}

void VoiceCallManager::set_muted(int32_t conn_id, bool muted) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->calls[conn_id].muted = muted;
}

void VoiceCallManager::set_audio_callbacks(AudioSendFn on_send, PcmReceiveFn on_rx_pcm) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->on_send = std::move(on_send);
    impl_->on_rx_pcm = std::move(on_rx_pcm);
}

bool VoiceCallManager::push_mic_pcm(int32_t conn_id, const float* samples,
                                    size_t frames_per_channel) {
    if (!samples || frames_per_channel == 0) return false;
    hbb::AudioFrame frame;
    AudioSendFn send_cb;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        auto it = impl_->calls.find(conn_id);
        if (it == impl_->calls.end() || it->second.state != VoiceCallState::Active ||
            it->second.muted || !impl_->enc) {
            return false;
        }
        auto pkt = impl_->enc->encode_vec_float(samples, frames_per_channel * impl_->channels, 2000);
        if (pkt.empty()) return false;
        frame.set_data(pkt.data(), pkt.size());
        ++it->second.frames_tx;
        send_cb = impl_->on_send;
    }
    return send_cb ? send_cb(frame) : true;
}

std::vector<float> VoiceCallManager::on_remote_audio_frame(int32_t conn_id,
                                                           const hbb::AudioFrame& frame) {
    if (frame.data().empty()) return {};
    std::vector<float> pcm;
    PcmReceiveFn rx_cb;
    uint32_t sr = 48000;
    uint32_t ch = 1;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        auto it = impl_->calls.find(conn_id);
        if (it == impl_->calls.end() || it->second.state != VoiceCallState::Active || !impl_->dec) {
            return {};
        }
        sr = impl_->sample_rate;
        ch = impl_->channels;
        pcm.assign((sr * 120u / 1000u) * ch, 0.0f);
        try {
            const size_t n = impl_->dec->decode_float(
                reinterpret_cast<const uint8_t*>(frame.data().data()), frame.data().size(),
                pcm.data(), pcm.size(), false);
            pcm.resize(n * ch);
            ++it->second.frames_rx;
            rx_cb = impl_->on_rx_pcm;
        } catch (...) {
            return {};
        }
    }
    if (rx_cb && !pcm.empty()) rx_cb(pcm, sr, ch);
    return pcm;
}

VoiceCallInfo VoiceCallManager::info(int32_t conn_id) const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto it = impl_->calls.find(conn_id);
    if (it == impl_->calls.end()) return VoiceCallInfo{conn_id};
    return it->second;
}

void VoiceCallManager::on_connection_closed(int32_t conn_id) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->calls.erase(conn_id);
}

// --- ElevationManager --------------------------------------------------------

ElevationManager::ElevationManager(AdminAuthFn custom_auth)
    : custom_auth_(std::move(custom_auth)) {}

bool ElevationManager::is_elevated() const {
#ifdef __linux__
    return ::geteuid() == 0;
#else
    return false;
#endif
}

void ElevationManager::set_portable_service_running(bool running) {
    portable_running_.store(running, std::memory_order_release);
}

bool ElevationManager::is_portable_service_running() const {
    return portable_running_.load(std::memory_order_acquire);
}

ElevationResult ElevationManager::handle_request(const hbb::ElevationRequest& req) {
    ElevationResult res;
    res.portable_service_running = is_portable_service_running();
    if (is_elevated()) {
        res.granted = true;
        res.message = "Already running with elevated privileges";
        return res;
    }
    if (req.has_direct()) {
        res.granted = false;
        res.message = "Direct UAC/polkit elevation requires interactive desktop consent";
        return res;
    }
    if (req.has_logon()) {
        const auto& logon = req.logon();
        bool ok = false;
        if (custom_auth_) {
            ok = custom_auth_(logon.username(), logon.password());
        } else {
            ok = platform::verify_os_password(logon.username(), logon.password());
        }
        res.granted = ok;
        res.message = ok ? "Elevation credentials verified" : "Invalid elevation credentials";
        return res;
    }
    res.message = "Empty ElevationRequest";
    return res;
}

}  // namespace rustdesk::server
