// SPDX-License-Identifier: AGPL-3.0-only
// switch_sides_and_voice.hpp — C++20 translation of modern RustDesk v1.5.5
// Switch Sides reverse-control handoff (SwitchSidesRequest/Response/SwitchBack),
// Duplex Voice Call state machine (VoiceCallRequest/Response + Opus bridge),
// and Elevation / Portable Service tracking.
#pragma once

#include <magnum_opus/opus.hpp>
#include <message.pb.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk::server {

// --- Switch Sides Coordinator (SwitchSidesRequest / Response / SwitchBack) ---

struct SwitchSidesTicket {
    std::array<uint8_t, 16> uuid{};
    int32_t initiator_conn_id = 0;
    std::string remote_peer_id;
    std::chrono::steady_clock::time_point expires_at;
    bool consumed = false;
};

class SwitchSidesCoordinator {
public:
    SwitchSidesCoordinator() = default;

    // Issues a fresh 16-byte CSPRNG SwitchSidesRequest token valid for `ttl_secs`.
    hbb::SwitchSidesRequest create_request(int32_t conn_id, const std::string& remote_peer_id,
                                           uint32_t ttl_secs = 60);

    // Validates and consumes a SwitchSidesResponse UUID from the peer (single-use + non-expired).
    std::optional<SwitchSidesTicket> verify_and_consume(const hbb::SwitchSidesResponse& resp);

    // Removes expired or connection-owned tickets.
    void cancel_for_connection(int32_t conn_id);
    size_t active_ticket_count() const;

private:
    mutable std::mutex mu_;
    std::vector<SwitchSidesTicket> tickets_;
};

// --- Duplex Voice Call Manager (VoiceCallRequest / VoiceCallResponse) --------

enum class VoiceCallState {
    Idle,
    RingingIncoming,
    RingingOutgoing,
    Active,
};

struct VoiceCallInfo {
    int32_t conn_id = 0;
    VoiceCallState state = VoiceCallState::Idle;
    int64_t request_timestamp = 0;
    int64_t connected_at_ms = 0;
    bool muted = false;
    uint64_t frames_tx = 0;
    uint64_t frames_rx = 0;
};

class VoiceCallManager {
public:
    using AudioSendFn = std::function<bool(const hbb::AudioFrame&)>;
    using PcmReceiveFn = std::function<void(const std::vector<float>& pcm, uint32_t sr, uint32_t ch)>;

    explicit VoiceCallManager(uint32_t sample_rate = 48000, uint32_t channels = 1);
    ~VoiceCallManager();

    // Outgoing request builder.
    hbb::VoiceCallRequest start_outgoing_call(int32_t conn_id);
    hbb::VoiceCallRequest hangup(int32_t conn_id);

    // Incoming request handler (returns VoiceCallResponse based on `auto_accept`).
    hbb::VoiceCallResponse on_incoming_request(int32_t conn_id, const hbb::VoiceCallRequest& req,
                                               bool accept);
    bool on_incoming_response(int32_t conn_id, const hbb::VoiceCallResponse& resp);

    void set_muted(int32_t conn_id, bool muted);
    void set_audio_callbacks(AudioSendFn on_send, PcmReceiveFn on_rx_pcm);

    // Encodes local microphone PCM float frame (20ms) and sends via AudioSendFn if active & unmuted.
    bool push_mic_pcm(int32_t conn_id, const float* samples, size_t frames_per_channel);

    // Decodes incoming voice Opus packet and delivers PCM to PcmReceiveFn.
    std::vector<float> on_remote_audio_frame(int32_t conn_id, const hbb::AudioFrame& frame);

    VoiceCallInfo info(int32_t conn_id) const;
    void on_connection_closed(int32_t conn_id);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// --- Remote Elevation & Portable Service Coordinator -------------------------

struct ElevationResult {
    bool granted = false;
    bool portable_service_running = false;
    std::string message;
};

class ElevationManager {
public:
    using AdminAuthFn = std::function<bool(const std::string& user, const std::string& pass)>;

    explicit ElevationManager(AdminAuthFn custom_auth = nullptr);

    // Evaluates ElevationRequest (direct UAC/polkit or logon with OS PAM/admin credentials).
    ElevationResult handle_request(const hbb::ElevationRequest& req);

    bool is_elevated() const;
    void set_portable_service_running(bool running);
    bool is_portable_service_running() const;

private:
    AdminAuthFn custom_auth_;
    std::atomic<bool> portable_running_{false};
};

}  // namespace rustdesk::server
