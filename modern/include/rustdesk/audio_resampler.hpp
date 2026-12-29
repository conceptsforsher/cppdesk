// SPDX-License-Identifier: AGPL-3.0-only
// audio_resampler.hpp — translation of modern src/audio_resampler.rs and sinc.rs (commit 8cf2266).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace rustdesk::audio {

inline constexpr size_t kInterpolationMarginFrames = 2;
inline constexpr size_t kPendingPacketCapacity = 2;

struct AudioResamplerConfig {
    uint32_t input_rate = 0;
    uint32_t output_rate = 0;
    uint16_t channels = 0;

    bool operator==(const AudioResamplerConfig&) const = default;
};

enum class AudioResamplerErrorKind {
    InvalidConfig,
    InvalidOutputFrameSize,
    IncompleteFrame,
    CapacityOverflow,
    Backend,
};

struct AudioResamplerError : std::runtime_error {
    AudioResamplerErrorKind kind;
    AudioResamplerError(AudioResamplerErrorKind k, std::string msg)
        : std::runtime_error(std::move(msg)), kind(k) {}
};

// Streaming linear resampler (exact arithmetic parity with StreamingLinearAudioResampler).
class AudioResampler {
public:
    explicit AudioResampler(AudioResamplerConfig config, bool use_sinc = false);

    std::vector<float> process(const float* input, size_t sample_count);
    std::vector<float> process(const std::vector<float>& input) {
        return process(input.data(), input.size());
    }

    // Appends resampled output into `output` without shrinking capacity.
    void process_into(const float* input, size_t sample_count, std::vector<float>& output);
    void process_into(const std::vector<float>& input, std::vector<float>& output) {
        process_into(input.data(), input.size(), output);
    }

    void reserve_input(size_t frames);
    const AudioResamplerConfig& config() const { return config_; }

private:
    size_t output_capacity(size_t input_samples) const;
    bool write_next_linear_frame(std::vector<float>& output) const;
    bool write_next_sinc_frame(std::vector<float>& output) const;
    void discard_consumed_frames();

    AudioResamplerConfig config_;
    size_t channels_ = 0;
    bool use_sinc_ = false;
    std::vector<float> buffered_samples_;
    uint64_t next_position_ = 0;
};

// Fixed-frame resampler emitting exact `output_frames * channels` packets (zero steady-state alloc).
class FixedFrameAudioResampler {
public:
    FixedFrameAudioResampler(AudioResamplerConfig config,
                             size_t output_frames,
                             bool use_sinc = false);

    void process_with(const float* input,
                      size_t sample_count,
                      const std::function<void(const float*, size_t)>& on_packet);
    void process_with(const std::vector<float>& input,
                      const std::function<void(const float*, size_t)>& on_packet) {
        process_with(input.data(), input.size(), on_packet);
    }

    std::vector<std::vector<float>> process(const std::vector<float>& input);

private:
    AudioResampler resampler_;
    size_t output_samples_ = 0;
    std::vector<float> pending_samples_;
};

// Channel conversion (mono <-> stereo / multi-channel) matching src/common.rs `audio_rechannel`.
std::vector<float> audio_rechannel(const std::vector<float>& input,
                                   uint32_t in_sample_rate,
                                   uint32_t out_sample_rate,
                                   uint16_t in_channels,
                                   uint16_t out_channels);

}  // namespace rustdesk::audio
