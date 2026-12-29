// SPDX-License-Identifier: AGPL-3.0-only
// audio_resampler.cpp — translation of modern src/audio_resampler.rs and sinc.rs (commit 8cf2266).
#include <rustdesk/audio_resampler.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <sstream>

namespace rustdesk::audio {

namespace {

size_t checked_mul(size_t a, size_t b) {
    if (a != 0 && b > std::numeric_limits<size_t>::max() / a) {
        throw AudioResamplerError(AudioResamplerErrorKind::CapacityOverflow,
                                  "audio resampler output capacity overflow");
    }
    return a * b;
}

size_t checked_add(size_t a, size_t b) {
    if (a > std::numeric_limits<size_t>::max() - b) {
        throw AudioResamplerError(AudioResamplerErrorKind::CapacityOverflow,
                                  "audio resampler output capacity overflow");
    }
    return a + b;
}

size_t validate_config(AudioResamplerConfig config) {
    if (config.input_rate == 0 || config.output_rate == 0 || config.channels == 0) {
        std::ostringstream oss;
        oss << "invalid audio resampler configuration: input_rate=" << config.input_rate
            << ", output_rate=" << config.output_rate << ", channels=" << config.channels;
        throw AudioResamplerError(AudioResamplerErrorKind::InvalidConfig, oss.str());
    }
    return static_cast<size_t>(config.channels);
}

void validate_input(size_t samples, size_t channels) {
    if (samples % channels != 0) {
        std::ostringstream oss;
        oss << "audio resampler input length " << samples
            << " is not divisible by channel count " << channels;
        throw AudioResamplerError(AudioResamplerErrorKind::IncompleteFrame, oss.str());
    }
}

constexpr int kSincHalfTaps = 8;

double sinc_kernel(double x) {
    constexpr double kPi = 3.14159265358979323846;
    if (std::abs(x) < 1e-12) return 1.0;
    const double px = kPi * x;
    return std::sin(px) / px;
}

double blackman_window(double x, double half_width) {
    constexpr double kPi = 3.14159265358979323846;
    if (std::abs(x) >= half_width) return 0.0;
    const double u = (x + half_width) / (2.0 * half_width);
    return 0.42 - 0.5 * std::cos(2.0 * kPi * u) + 0.08 * std::cos(4.0 * kPi * u);
}

}  // namespace

AudioResampler::AudioResampler(AudioResamplerConfig config, bool use_sinc)
    : config_(config), channels_(validate_config(config)), use_sinc_(use_sinc) {}

void AudioResampler::reserve_input(size_t frames) {
    const size_t margin = use_sinc_ ? static_cast<size_t>(kSincHalfTaps * 2) : kInterpolationMarginFrames;
    const size_t capacity = checked_mul(checked_add(frames, margin), channels_);
    buffered_samples_.reserve(capacity);
}

size_t AudioResampler::output_capacity(size_t input_samples) const {
    const size_t input_frames = input_samples / channels_;
    const size_t scaled_frames =
        checked_mul(input_frames, static_cast<size_t>(config_.output_rate)) /
        static_cast<size_t>(config_.input_rate);
    return checked_mul(checked_add(scaled_frames, kInterpolationMarginFrames), channels_);
}

bool AudioResampler::write_next_linear_frame(std::vector<float>& output) const {
    const uint64_t output_rate = static_cast<uint64_t>(config_.output_rate);
    const size_t frame_count = buffered_samples_.size() / channels_;
    const size_t frame = static_cast<size_t>(next_position_ / output_rate);
    const uint64_t fraction = next_position_ % output_rate;
    if (frame >= frame_count || (fraction != 0 && frame + 1 >= frame_count)) {
        return false;
    }
    const float weight = static_cast<float>(fraction) / static_cast<float>(output_rate);
    const size_t next_frame = frame + (fraction != 0 ? 1u : 0u);
    for (size_t ch = 0; ch < channels_; ++ch) {
        const float current = buffered_samples_[frame * channels_ + ch];
        const float next = buffered_samples_[next_frame * channels_ + ch];
        output.push_back(current + (next - current) * weight);
    }
    return true;
}

bool AudioResampler::write_next_sinc_frame(std::vector<float>& output) const {
    const uint64_t output_rate = static_cast<uint64_t>(config_.output_rate);
    const size_t frame_count = buffered_samples_.size() / channels_;
    const size_t center = static_cast<size_t>(next_position_ / output_rate);
    const uint64_t fraction = next_position_ % output_rate;
    if (center + static_cast<size_t>(kSincHalfTaps) >= frame_count) {
        return false;
    }
    const double frac = static_cast<double>(fraction) / static_cast<double>(output_rate);
    const double cutoff = std::min(1.0, static_cast<double>(config_.output_rate) /
                                            static_cast<double>(config_.input_rate));
    const int lo = std::max(0, static_cast<int>(center) - kSincHalfTaps + 1);
    const int hi = std::min(static_cast<int>(frame_count) - 1, static_cast<int>(center) + kSincHalfTaps);
    double wsum = 0.0;
    double weights[kSincHalfTaps * 2 + 2];
    int count = 0;
    for (int idx = lo; idx <= hi; ++idx) {
        const double dist = (static_cast<double>(center) + frac) - static_cast<double>(idx);
        const double w = cutoff * sinc_kernel(dist * cutoff) * blackman_window(dist, kSincHalfTaps);
        weights[count++] = w;
        wsum += w;
    }
    const double inv = (std::abs(wsum) > 1e-12) ? (1.0 / wsum) : 1.0;
    for (size_t ch = 0; ch < channels_; ++ch) {
        double acc = 0.0;
        for (int i = 0; i < count; ++i) {
            acc += static_cast<double>(buffered_samples_[static_cast<size_t>(lo + i) * channels_ + ch]) *
                   weights[i];
        }
        output.push_back(static_cast<float>(acc * inv));
    }
    return true;
}

void AudioResampler::discard_consumed_frames() {
    const uint64_t output_rate = static_cast<uint64_t>(config_.output_rate);
    const size_t available_frames = buffered_samples_.size() / channels_;
    size_t consumed_frames = std::min(static_cast<size_t>(next_position_ / output_rate), available_frames);
    if (use_sinc_) {
        if (consumed_frames <= static_cast<size_t>(kSincHalfTaps)) return;
        consumed_frames -= static_cast<size_t>(kSincHalfTaps);
    }
    if (consumed_frames > 0) {
        buffered_samples_.erase(buffered_samples_.begin(),
                                buffered_samples_.begin() + static_cast<std::ptrdiff_t>(consumed_frames * channels_));
        next_position_ -= static_cast<uint64_t>(consumed_frames) * output_rate;
    }
}

void AudioResampler::process_into(const float* input, size_t sample_count, std::vector<float>& output) {
    validate_input(sample_count, channels_);
    const size_t cap = output_capacity(sample_count);
    if (output.capacity() - output.size() < cap) {
        output.reserve(checked_add(output.size(), cap));
    }
    buffered_samples_.insert(buffered_samples_.end(), input, input + sample_count);
    while (use_sinc_ ? write_next_sinc_frame(output) : write_next_linear_frame(output)) {
        next_position_ += static_cast<uint64_t>(config_.input_rate);
    }
    discard_consumed_frames();
}

std::vector<float> AudioResampler::process(const float* input, size_t sample_count) {
    std::vector<float> out;
    process_into(input, sample_count, out);
    return out;
}

FixedFrameAudioResampler::FixedFrameAudioResampler(AudioResamplerConfig config,
                                                   size_t output_frames,
                                                   bool use_sinc)
    : resampler_(config, use_sinc) {
    if (output_frames == 0) {
        throw AudioResamplerError(AudioResamplerErrorKind::InvalidOutputFrameSize,
                                  "invalid resampler output frame size: 0");
    }
    const size_t channels = static_cast<size_t>(config.channels);
    output_samples_ = checked_mul(output_frames, channels);
    const size_t num = checked_mul(output_frames, static_cast<size_t>(config.input_rate));
    const size_t denom = static_cast<size_t>(config.output_rate);
    const size_t input_frames = (num + denom - 1) / denom;
    const size_t cap = checked_add(checked_mul(output_samples_, kPendingPacketCapacity),
                                   checked_mul(channels, kInterpolationMarginFrames));
    resampler_.reserve_input(input_frames);
    pending_samples_.reserve(cap);
}

void FixedFrameAudioResampler::process_with(
    const float* input,
    size_t sample_count,
    const std::function<void(const float*, size_t)>& on_packet) {
    resampler_.process_into(input, sample_count, pending_samples_);
    const size_t complete_samples = (pending_samples_.size() / output_samples_) * output_samples_;
    for (size_t off = 0; off < complete_samples; off += output_samples_) {
        on_packet(pending_samples_.data() + off, output_samples_);
    }
    if (complete_samples > 0) {
        pending_samples_.erase(pending_samples_.begin(),
                               pending_samples_.begin() + static_cast<std::ptrdiff_t>(complete_samples));
    }
}

std::vector<std::vector<float>> FixedFrameAudioResampler::process(const std::vector<float>& input) {
    std::vector<std::vector<float>> packets;
    process_with(input, [&](const float* data, size_t len) {
        packets.emplace_back(data, data + len);
    });
    return packets;
}

std::vector<float> audio_rechannel(const std::vector<float>& input,
                                   uint32_t in_sample_rate,
                                   uint32_t out_sample_rate,
                                   uint16_t in_channels,
                                   uint16_t out_channels) {
    if (in_channels == 0 || out_channels == 0) return {};
    std::vector<float> ch_adjusted;
    if (in_channels == out_channels) {
        ch_adjusted = input;
    } else {
        const size_t frames = input.size() / in_channels;
        ch_adjusted.resize(frames * out_channels, 0.0f);
        for (size_t f = 0; f < frames; ++f) {
            if (in_channels == 1 && out_channels == 2) {
                const float s = input[f];
                ch_adjusted[f * 2] = s;
                ch_adjusted[f * 2 + 1] = s;
            } else if (in_channels == 2 && out_channels == 1) {
                ch_adjusted[f] = 0.5f * (input[f * 2] + input[f * 2 + 1]);
            } else {
                for (uint16_t c = 0; c < out_channels; ++c) {
                    ch_adjusted[f * out_channels + c] =
                        (c < in_channels) ? input[f * in_channels + c] : input[f * in_channels];
                }
            }
        }
    }
    if (in_sample_rate == out_sample_rate || in_sample_rate == 0 || out_sample_rate == 0) {
        return ch_adjusted;
    }
    AudioResampler resampler(AudioResamplerConfig{in_sample_rate, out_sample_rate, out_channels});
    return resampler.process(ch_adjusted);
}

}  // namespace rustdesk::audio
