// SPDX-License-Identifier: AGPL-3.0-only
// static_refresh.hpp — C++20 translation of modern
// src/server/video_service/static_refresh.rs (rustdesk@8cf2266, v1.5.5).
//
// Progressive static-screen quality refinement controller: when capture goes
// idle after a lossy/fast motion frame, feeds bounded repeat frames to the
// encoder without counting them as motion for adaptive bitrate QoS.
#pragma once

#include <scrap/modern_codecs.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

namespace rustdesk::server {

enum class HardwareBackend {
    Nvenc,
    Qsv,
    Amf,
    Vaapi,
    VideoToolbox,
    MediaCodec,
    Other,
};

enum class StaticRefreshSource {
    Monitor,
    Camera,
};

inline constexpr float kBrSpeed = 0.5f;
inline constexpr float kBrBalanced = 0.66f;
inline constexpr float kBrBest = 1.0f;

// Maps ffmpeg/hwcodec encoder name (e.g. "h264_nvenc", "hevc_qsv") to HardwareBackend.
HardwareBackend classify_hardware_backend(const std::string& encoder_name);

// Upstream measured repeat-frame budget by (codec, quality, hardware backend).
size_t max_repeat_frames(scrap::CodecFormat codec, float quality, HardwareBackend backend);

struct StaticRefreshDecision {
    bool should_encode = false;
    size_t repeat_index = 0;
    size_t repeat_limit = 0;
};

class StaticRefreshController {
public:
    static constexpr uint32_t kInitialRepeatIntervalMs = 100;
    static constexpr uint32_t kMaxRepeatFps = 30;
    static constexpr size_t kMaxRepeatFailures = 3;
    static constexpr size_t kMaxRepeatNoOutputs = 100;

    StaticRefreshController(StaticRefreshSource source, scrap::CodecFormat codec,
                            HardwareBackend backend = HardwareBackend::Other);

    // Resets repeat counters when a fresh changed frame arrives from capture.
    void on_new_frame();

    // Marks whether the fresh frame encoded cleanly (VP8/VP9 rate-control drops still allow repeats).
    void on_frame_encoded(bool sent_to_any_subscriber, bool vpx_no_output = false,
                          std::chrono::steady_clock::time_point now =
                              std::chrono::steady_clock::now());

    // Decides whether an idle tick should trigger a static refinement repeat encode.
    StaticRefreshDecision evaluate(std::chrono::milliseconds frame_interval, float quality,
                                   std::chrono::steady_clock::time_point now =
                                       std::chrono::steady_clock::now());

    // Records the outcome of a repeat encode attempt.
    void record_repeat_output(std::chrono::steady_clock::time_point now =
                                  std::chrono::steady_clock::now());
    void record_repeat_no_output(bool is_error,
                                 std::chrono::steady_clock::time_point now =
                                     std::chrono::steady_clock::now());

    void reset();

    size_t repeat_output_count() const { return repeat_output_counter_; }
    size_t repeat_output_limit() const { return repeat_output_limit_; }
    size_t repeat_no_outputs() const { return repeat_no_outputs_; }
    size_t repeat_failures() const { return repeat_failures_; }
    bool is_source_ready() const { return source_ready_; }

private:
    StaticRefreshSource source_ = StaticRefreshSource::Monitor;
    scrap::CodecFormat codec_ = scrap::CodecFormat::VP9;
    HardwareBackend backend_ = HardwareBackend::Other;
    std::chrono::steady_clock::time_point last_encode_{};
    size_t repeat_output_counter_ = 0;
    size_t repeat_output_limit_ = 0;
    size_t repeat_no_outputs_ = 0;
    size_t repeat_failures_ = 0;
    bool source_ready_ = false;
};

}  // namespace rustdesk::server
