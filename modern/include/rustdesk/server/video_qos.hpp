// SPDX-License-Identifier: AGPL-3.0-only
// video_qos.hpp — C++20 translation of modern src/server/video_qos.rs
// (rustdesk@8cf2266, v1.5.5): adaptive bitrate, dynamic FPS, multi-user
// quality arbitration, delay tracking, and idle backoff controller.
#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk::server {

inline constexpr uint32_t kDefaultFps = 30;
inline constexpr uint32_t kMinFps = 1;
inline constexpr uint32_t kMaxFps = 120;
inline constexpr float kMinQualityRatio = 0.25f;
inline constexpr float kMaxQualityRatio = 2.0f;

enum class ImageQualityPreset {
    Best,
    Balanced,
    Low,
    Custom,
};

struct UserVideoState {
    int32_t conn_id = 0;
    uint32_t custom_fps = kDefaultFps;
    uint32_t dynamic_fps = kDefaultFps;
    uint32_t last_delay_ms = 0;
    double ema_delay_ms = 0.0;
    float target_ratio = 1.0f;  // 1.0 = balanced, 1.5 = best, 0.5 = low
    float dynamic_ratio = 1.0f;
    uint32_t bitrate_kbps = 2000;
    bool paused = false;
    bool record = false;
    uint64_t frames_sent = 0;
    uint64_t bytes_sent = 0;
    std::chrono::steady_clock::time_point last_response{};
    std::chrono::steady_clock::time_point last_adjust{};
};

struct QosSnapshot {
    uint32_t effective_fps = kDefaultFps;
    uint32_t effective_bitrate_kbps = 2000;
    float effective_ratio = 1.0f;
    uint32_t max_delay_ms = 0;
    bool any_active = false;
    bool in_idle = false;
    size_t subscriber_count = 0;
};

// Multi-subscriber adaptive video QoS controller (src/server/video_qos.rs).
class VideoQoS {
public:
    VideoQoS();

    void set_resolution(uint32_t width, uint32_t height);
    void set_base_bitrate_kbps(uint32_t kbps);

    // Subscriber lifecycle
    void add_user(int32_t conn_id, ImageQualityPreset preset = ImageQualityPreset::Balanced,
                  uint32_t custom_fps = kDefaultFps, float custom_ratio = 1.0f);
    void remove_user(int32_t conn_id);
    void set_user_quality(int32_t conn_id, ImageQualityPreset preset, float custom_ratio = 1.0f);
    void set_user_fps(int32_t conn_id, uint32_t fps);
    void set_user_paused(int32_t conn_id, bool paused);

    // Telemetry updates (called from video service send/ack loop)
    void on_frame_encoded(size_t frame_bytes, bool keyframe);
    void on_user_delay_sample(int32_t conn_id, uint32_t rtt_delay_ms);
    void on_user_input_activity();

    // Periodic adaptation step (call ~1x/sec or per batch of frames).
    // Scales bitrate and FPS down under high RTT/congestion and smoothly recovers
    // when RTT drops below thresholds.
    void update_adaptation(std::chrono::steady_clock::time_point now =
                               std::chrono::steady_clock::now());

    // Returns current frame interval (ms) based on effective FPS & idle backoff.
    uint32_t frame_interval_ms() const;

    QosSnapshot snapshot() const;
    std::optional<UserVideoState> user_state(int32_t conn_id) const;

    static uint32_t bitrate_for_resolution(uint32_t width, uint32_t height, float ratio);
    static float ratio_for_preset(ImageQualityPreset preset, float custom_ratio = 1.0f);

private:
    mutable std::mutex mu_;
    uint32_t width_ = 1920;
    uint32_t height_ = 1080;
    uint32_t base_bitrate_kbps_ = 2500;
    uint64_t total_frames_encoded_ = 0;
    uint64_t total_bytes_encoded_ = 0;
    std::chrono::steady_clock::time_point last_activity_;
    std::unordered_map<int32_t, UserVideoState> users_;
};

}  // namespace rustdesk::server
