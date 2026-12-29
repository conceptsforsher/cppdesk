// SPDX-License-Identifier: AGPL-3.0-only
// static_refresh.cpp — C++20 implementation of modern
// src/server/video_service/static_refresh.rs (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/server/static_refresh.hpp>

#include <algorithm>
#include <tuple>

namespace rustdesk::server {

HardwareBackend classify_hardware_backend(const std::string& encoder_name) {
    if (encoder_name == "h264_nvenc" || encoder_name == "hevc_nvenc") {
        return HardwareBackend::Nvenc;
    }
    if (encoder_name == "h264_qsv" || encoder_name == "hevc_qsv") {
        return HardwareBackend::Qsv;
    }
    if (encoder_name == "h264_amf" || encoder_name == "hevc_amf") {
        return HardwareBackend::Amf;
    }
    if (encoder_name == "h264_vaapi" || encoder_name == "hevc_vaapi") {
        return HardwareBackend::Vaapi;
    }
    if (encoder_name == "h264_videotoolbox" || encoder_name == "hevc_videotoolbox") {
        return HardwareBackend::VideoToolbox;
    }
    if (encoder_name == "h264_mediacodec" || encoder_name == "hevc_mediacodec") {
        return HardwareBackend::MediaCodec;
    }
    return HardwareBackend::Other;
}

size_t max_repeat_frames(scrap::CodecFormat codec, float quality, HardwareBackend backend) {
    size_t low = 0;
    size_t low_to_balanced = 0;
    size_t balanced_to_best = 0;
    size_t best = 0;

    switch (codec) {
        case scrap::CodecFormat::VP8:
            std::tie(low, low_to_balanced, balanced_to_best, best) = std::make_tuple(20, 20, 20, 30);
            break;
        case scrap::CodecFormat::VP9:
            std::tie(low, low_to_balanced, balanced_to_best, best) = std::make_tuple(40, 20, 20, 20);
            break;
        case scrap::CodecFormat::H264:
            switch (backend) {
                case HardwareBackend::Nvenc:
                    std::tie(low, low_to_balanced, balanced_to_best, best) = std::make_tuple(80, 50, 60, 30);
                    break;
                case HardwareBackend::Qsv:
                    std::tie(low, low_to_balanced, balanced_to_best, best) = std::make_tuple(80, 70, 130, 110);
                    break;
                case HardwareBackend::Amf:
                    std::tie(low, low_to_balanced, balanced_to_best, best) = std::make_tuple(150, 150, 170, 110);
                    break;
                case HardwareBackend::Vaapi:
                    std::tie(low, low_to_balanced, balanced_to_best, best) = std::make_tuple(150, 100, 90, 60);
                    break;
                case HardwareBackend::MediaCodec:
                    std::tie(low, low_to_balanced, balanced_to_best, best) = std::make_tuple(50, 20, 20, 10);
                    break;
                default:
                    std::tie(low, low_to_balanced, balanced_to_best, best) = std::make_tuple(90, 60, 60, 30);
                    break;
            }
            break;
        case scrap::CodecFormat::H265:
            switch (backend) {
                case HardwareBackend::Nvenc:
                    std::tie(low, low_to_balanced, balanced_to_best, best) = std::make_tuple(160, 90, 60, 30);
                    break;
                case HardwareBackend::Qsv:
                    std::tie(low, low_to_balanced, balanced_to_best, best) = std::make_tuple(150, 30, 30, 30);
                    break;
                case HardwareBackend::Amf:
                    std::tie(low, low_to_balanced, balanced_to_best, best) = std::make_tuple(200, 200, 200, 120);
                    break;
                case HardwareBackend::VideoToolbox:
                    std::tie(low, low_to_balanced, balanced_to_best, best) = std::make_tuple(90, 90, 50, 90);
                    break;
                case HardwareBackend::MediaCodec:
                    std::tie(low, low_to_balanced, balanced_to_best, best) = std::make_tuple(90, 20, 20, 20);
                    break;
                default:
                    std::tie(low, low_to_balanced, balanced_to_best, best) = std::make_tuple(90, 60, 60, 30);
                    break;
            }
            break;
        case scrap::CodecFormat::AV1:
        default:
            return 0;
    }

    if (quality >= kBrBest) return best;
    if (quality >= kBrBalanced) return balanced_to_best;
    if (quality >= kBrSpeed) return low_to_balanced;
    return low;
}

StaticRefreshController::StaticRefreshController(StaticRefreshSource source,
                                                 scrap::CodecFormat codec,
                                                 HardwareBackend backend)
    : source_(source),
      codec_(codec),
      backend_(backend),
      last_encode_(std::chrono::steady_clock::now()) {}

void StaticRefreshController::on_new_frame() {
    repeat_output_counter_ = 0;
    repeat_output_limit_ = 0;
    repeat_no_outputs_ = 0;
    source_ready_ = false;
}

void StaticRefreshController::on_frame_encoded(bool sent_to_any_subscriber, bool vpx_no_output,
                                               std::chrono::steady_clock::time_point now) {
    last_encode_ = now;
    const bool is_vpx =
        (codec_ == scrap::CodecFormat::VP8 || codec_ == scrap::CodecFormat::VP9);
    if (sent_to_any_subscriber || (is_vpx && vpx_no_output)) {
        source_ready_ = true;
        repeat_failures_ = 0;
    }
}

StaticRefreshDecision StaticRefreshController::evaluate(
    std::chrono::milliseconds frame_interval, float quality,
    std::chrono::steady_clock::time_point now) {
    StaticRefreshDecision out;
    const auto min_spf = std::chrono::milliseconds(1000 / kMaxRepeatFps);
    const auto spf = std::max(frame_interval, min_spf);
    repeat_output_limit_ = std::max(repeat_output_limit_, max_repeat_frames(codec_, quality, backend_));
    out.repeat_index = repeat_output_counter_;
    out.repeat_limit = repeat_output_limit_;

    const bool is_vpx =
        (codec_ == scrap::CodecFormat::VP8 || codec_ == scrap::CodecFormat::VP9);
    if (source_ != StaticRefreshSource::Monitor || codec_ == scrap::CodecFormat::AV1 ||
        !source_ready_ ||
        (repeat_failures_ >= kMaxRepeatFailures && !is_vpx) ||
        repeat_no_outputs_ >= kMaxRepeatNoOutputs ||
        repeat_output_counter_ >= repeat_output_limit_) {
        return out;
    }

    const auto elapsed =
        (now > last_encode_)
            ? std::chrono::duration_cast<std::chrono::milliseconds>(now - last_encode_)
            : std::chrono::milliseconds(0);
    const auto initial = std::chrono::milliseconds(kInitialRepeatIntervalMs);
    const auto required_interval =
        (is_vpx || (repeat_output_counter_ == 0 && repeat_no_outputs_ == 0))
            ? std::max(initial, spf)
            : spf;
    if (elapsed < required_interval) return out;

    out.should_encode = true;
    return out;
}

void StaticRefreshController::record_repeat_output(std::chrono::steady_clock::time_point now) {
    last_encode_ = now;
    ++repeat_output_counter_;
    repeat_failures_ = 0;
}

void StaticRefreshController::record_repeat_no_output(bool is_error,
                                                      std::chrono::steady_clock::time_point now) {
    last_encode_ = now;
    ++repeat_no_outputs_;
    if (is_error) ++repeat_failures_;
}

void StaticRefreshController::reset() {
    repeat_output_counter_ = 0;
    repeat_output_limit_ = 0;
    repeat_no_outputs_ = 0;
    repeat_failures_ = 0;
    source_ready_ = false;
}

}  // namespace rustdesk::server
