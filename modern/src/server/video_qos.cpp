// SPDX-License-Identifier: AGPL-3.0-only
// video_qos.cpp — C++20 implementation of modern src/server/video_qos.rs
// (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/server/video_qos.hpp>

#include <algorithm>
#include <cmath>

namespace rustdesk::server {

VideoQoS::VideoQoS() : last_activity_(std::chrono::steady_clock::now()) {}

uint32_t VideoQoS::bitrate_for_resolution(uint32_t width, uint32_t height, float ratio) {
    const double pixels = static_cast<double>(std::max(1u, width)) *
                          static_cast<double>(std::max(1u, height));
    const double ref_pixels = 1920.0 * 1080.0;
    const double scale = std::sqrt(pixels / ref_pixels);
    const double base_kbps = 2500.0 * std::clamp(scale, 0.25, 4.0);
    const double clamped_ratio = std::clamp(static_cast<double>(ratio), 0.2, 2.5);
    return static_cast<uint32_t>(std::clamp(base_kbps * clamped_ratio, 150.0, 25000.0));
}

float VideoQoS::ratio_for_preset(ImageQualityPreset preset, float custom_ratio) {
    switch (preset) {
        case ImageQualityPreset::Best: return 1.5f;
        case ImageQualityPreset::Balanced: return 1.0f;
        case ImageQualityPreset::Low: return 0.5f;
        case ImageQualityPreset::Custom:
            return std::clamp(custom_ratio, kMinQualityRatio, kMaxQualityRatio);
    }
    return 1.0f;
}

void VideoQoS::set_resolution(uint32_t width, uint32_t height) {
    std::lock_guard<std::mutex> lk(mu_);
    width_ = std::max(16u, width);
    height_ = std::max(16u, height);
    base_bitrate_kbps_ = bitrate_for_resolution(width_, height_, 1.0f);
    for (auto& [id, u] : users_) {
        u.bitrate_kbps = bitrate_for_resolution(width_, height_, u.dynamic_ratio);
    }
}

void VideoQoS::set_base_bitrate_kbps(uint32_t kbps) {
    std::lock_guard<std::mutex> lk(mu_);
    base_bitrate_kbps_ = std::clamp(kbps, 150u, 25000u);
}

void VideoQoS::add_user(int32_t conn_id, ImageQualityPreset preset, uint32_t custom_fps,
                        float custom_ratio) {
    std::lock_guard<std::mutex> lk(mu_);
    const auto now = std::chrono::steady_clock::now();
    UserVideoState st;
    st.conn_id = conn_id;
    st.custom_fps = std::clamp(custom_fps, kMinFps, kMaxFps);
    st.dynamic_fps = st.custom_fps;
    st.target_ratio = ratio_for_preset(preset, custom_ratio);
    st.dynamic_ratio = st.target_ratio;
    st.bitrate_kbps = bitrate_for_resolution(width_, height_, st.dynamic_ratio);
    st.last_response = now;
    st.last_adjust = now;
    users_[conn_id] = st;
    last_activity_ = now;
}

void VideoQoS::remove_user(int32_t conn_id) {
    std::lock_guard<std::mutex> lk(mu_);
    users_.erase(conn_id);
}

void VideoQoS::set_user_quality(int32_t conn_id, ImageQualityPreset preset, float custom_ratio) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = users_.find(conn_id);
    if (it == users_.end()) return;
    it->second.target_ratio = ratio_for_preset(preset, custom_ratio);
    it->second.dynamic_ratio = std::min(it->second.dynamic_ratio, it->second.target_ratio);
    it->second.bitrate_kbps = bitrate_for_resolution(width_, height_, it->second.dynamic_ratio);
}

void VideoQoS::set_user_fps(int32_t conn_id, uint32_t fps) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = users_.find(conn_id);
    if (it == users_.end()) return;
    it->second.custom_fps = std::clamp(fps, kMinFps, kMaxFps);
    it->second.dynamic_fps = std::min(it->second.dynamic_fps, it->second.custom_fps);
}

void VideoQoS::set_user_paused(int32_t conn_id, bool paused) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = users_.find(conn_id);
    if (it == users_.end()) return;
    it->second.paused = paused;
}

void VideoQoS::on_frame_encoded(size_t frame_bytes, bool /*keyframe*/) {
    std::lock_guard<std::mutex> lk(mu_);
    ++total_frames_encoded_;
    total_bytes_encoded_ += frame_bytes;
    for (auto& [id, u] : users_) {
        if (!u.paused) {
            ++u.frames_sent;
            u.bytes_sent += frame_bytes;
        }
    }
}

void VideoQoS::on_user_delay_sample(int32_t conn_id, uint32_t rtt_delay_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = users_.find(conn_id);
    if (it == users_.end()) return;
    auto& u = it->second;
    u.last_delay_ms = rtt_delay_ms;
    if (u.ema_delay_ms <= 0.0) {
        u.ema_delay_ms = static_cast<double>(rtt_delay_ms);
    } else {
        u.ema_delay_ms = 0.7 * u.ema_delay_ms + 0.3 * static_cast<double>(rtt_delay_ms);
    }
    u.last_response = std::chrono::steady_clock::now();
}

void VideoQoS::on_user_input_activity() {
    std::lock_guard<std::mutex> lk(mu_);
    last_activity_ = std::chrono::steady_clock::now();
}

void VideoQoS::update_adaptation(std::chrono::steady_clock::time_point now) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& [id, u] : users_) {
        if (u.paused) continue;
        // Congestion backoff when EMA delay exceeds 150ms / 300ms; gradual recovery below 80ms.
        if (u.ema_delay_ms >= 300.0) {
            u.dynamic_ratio = std::max(kMinQualityRatio, u.dynamic_ratio * 0.75f);
            u.dynamic_fps = std::max<uint32_t>(5u, (u.dynamic_fps * 3u) / 4u);
        } else if (u.ema_delay_ms >= 150.0) {
            u.dynamic_ratio = std::max(kMinQualityRatio, u.dynamic_ratio * 0.90f);
            u.dynamic_fps = std::max<uint32_t>(10u, (u.dynamic_fps * 9u) / 10u);
        } else if (u.ema_delay_ms <= 80.0) {
            u.dynamic_ratio = std::min(u.target_ratio, u.dynamic_ratio * 1.10f + 0.02f);
            u.dynamic_fps = std::min(u.custom_fps, u.dynamic_fps + 3u);
        }
        u.bitrate_kbps = bitrate_for_resolution(width_, height_, u.dynamic_ratio);
        u.last_adjust = now;
    }
}

QosSnapshot VideoQoS::snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    QosSnapshot snap;
    snap.subscriber_count = users_.size();
    const auto idle_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - last_activity_)
                             .count();
    snap.in_idle = (idle_ms >= 5000);

    bool first = true;
    uint32_t max_fps = kMinFps;
    float min_ratio = kMaxQualityRatio;
    uint32_t max_delay = 0;

    for (const auto& [id, u] : users_) {
        if (u.paused) continue;
        snap.any_active = true;
        if (first) {
            max_fps = u.dynamic_fps;
            min_ratio = u.dynamic_ratio;
            max_delay = u.last_delay_ms;
            first = false;
        } else {
            // Multiple subscribers: satisfy fastest active FPS while bounding ratio to slowest link.
            max_fps = std::max(max_fps, u.dynamic_fps);
            min_ratio = std::min(min_ratio, u.dynamic_ratio);
            max_delay = std::max(max_delay, u.last_delay_ms);
        }
    }

    if (!snap.any_active) {
        snap.effective_fps = kMinFps;
        snap.effective_ratio = 1.0f;
        snap.effective_bitrate_kbps = base_bitrate_kbps_;
        return snap;
    }

    snap.effective_fps = snap.in_idle ? std::min<uint32_t>(max_fps, 5u) : max_fps;
    snap.effective_ratio = min_ratio;
    snap.effective_bitrate_kbps = bitrate_for_resolution(width_, height_, min_ratio);
    snap.max_delay_ms = max_delay;
    return snap;
}

uint32_t VideoQoS::frame_interval_ms() const {
    const auto s = snapshot();
    const uint32_t fps = std::clamp(s.effective_fps, kMinFps, kMaxFps);
    return std::max<uint32_t>(1u, 1000u / fps);
}

std::optional<UserVideoState> VideoQoS::user_state(int32_t conn_id) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = users_.find(conn_id);
    if (it == users_.end()) return std::nullopt;
    return it->second;
}

}  // namespace rustdesk::server
