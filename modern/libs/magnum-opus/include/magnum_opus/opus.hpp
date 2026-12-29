// SPDX-License-Identifier: AGPL-3.0-only
// opus.hpp — C++20 port of libs/magnum-opus/src/lib.rs (high-level wrapper over libopus).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

struct OpusEncoder;
struct OpusDecoder;
struct OpusRepacketizer;

namespace magnum_opus {

// Supported encoding modes.
enum class Application : int {
    Voip = 2048,
    Audio = 2049,
    LowDelay = 2051,
};

// Channel count.
enum class Channels : int {
    Mono = 1,
    Stereo = 2,
};

// Signal bandwidth.
enum class Bandwidth : int {
    Auto = -1000,
    Narrowband = 1101,
    Mediumband = 1102,
    Wideband = 1103,
    Superwideband = 1104,
    Fullband = 1105,
};

// libopus error codes.
enum class ErrorCode : int {
    BadArg = -1,
    BufferTooSmall = -2,
    InternalError = -3,
    InvalidPacket = -4,
    Unimplemented = -5,
    InvalidState = -6,
    AllocFail = -7,
    Unknown = -8,
};

const char* error_description(ErrorCode code);

// Bitrate configuration.
struct Bitrate {
    enum class Kind { Bits, Max, Auto } kind = Kind::Auto;
    int32_t bits = 0;

    static constexpr Bitrate make_bits(int32_t b) { return Bitrate{Kind::Bits, b}; }
    static constexpr Bitrate make_max() { return Bitrate{Kind::Max, 0}; }
    static constexpr Bitrate make_auto() { return Bitrate{Kind::Auto, 0}; }

    bool operator==(const Bitrate& o) const {
        return kind == o.kind && (kind != Kind::Bits || bits == o.bits);
    }
    bool operator!=(const Bitrate& o) const { return !(*this == o); }
};

// Opus error carrying the function name and error code.
class Error : public std::runtime_error {
public:
    Error(const char* function, ErrorCode code);

    const char* function() const noexcept { return function_; }
    const char* description() const noexcept { return error_description(code_); }
    ErrorCode code() const noexcept { return code_; }

private:
    const char* function_;
    ErrorCode code_;
};

// System libopus library version.
const char* version();

// --- Opus Encoder (Encoder) ----------------------------------------------------

class Encoder {
public:
    static Encoder create(uint32_t sample_rate, Channels channels, Application mode);

    Encoder() = default;
    ~Encoder();

    Encoder(const Encoder&) = delete;
    Encoder& operator=(const Encoder&) = delete;
    Encoder(Encoder&& other) noexcept;
    Encoder& operator=(Encoder&& other) noexcept;

    size_t encode(const int16_t* input, size_t input_len, uint8_t* output, size_t output_len);
    size_t encode_float(const float* input, size_t input_len, uint8_t* output, size_t output_len);

    std::vector<uint8_t> encode_vec(const int16_t* input, size_t input_len, size_t max_size);
    std::vector<uint8_t> encode_vec_float(const float* input, size_t input_len, size_t max_size);

    void reset_state();
    uint32_t get_final_range();
    Bandwidth get_bandwidth();
    uint32_t get_sample_rate();

    void set_bitrate(Bitrate value);
    Bitrate get_bitrate();
    void set_vbr(bool vbr);
    bool get_vbr();
    void set_vbr_constraint(bool vbr);
    bool get_vbr_constraint();
    void set_inband_fec(bool value);
    bool get_inband_fec();
    void set_packet_loss_perc(int32_t value);
    int32_t get_packet_loss_perc();
    int32_t get_lookahead();

private:
    Encoder(OpusEncoder* ptr, Channels channels) : ptr_(ptr), channels_(channels) {}

    OpusEncoder* ptr_ = nullptr;
    Channels channels_ = Channels::Mono;
};

// --- Opus Decoder (Decoder) ----------------------------------------------------

class Decoder {
public:
    static Decoder create(uint32_t sample_rate, Channels channels);

    Decoder() = default;
    ~Decoder();

    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;
    Decoder(Decoder&& other) noexcept;
    Decoder& operator=(Decoder&& other) noexcept;

    size_t decode(const uint8_t* input, size_t input_len, int16_t* output, size_t output_len,
                  bool fec);
    size_t decode_float(const uint8_t* input, size_t input_len, float* output, size_t output_len,
                        bool fec);
    size_t get_nb_samples(const uint8_t* packet, size_t packet_len) const;

    void reset_state();
    uint32_t get_final_range();
    Bandwidth get_bandwidth();
    uint32_t get_sample_rate();

    void set_gain(int32_t gain);
    int32_t get_gain();
    uint32_t get_last_packet_duration();
    int32_t get_pitch();

private:
    Decoder(OpusDecoder* ptr, Channels channels) : ptr_(ptr), channels_(channels) {}

    OpusDecoder* ptr_ = nullptr;
    Channels channels_ = Channels::Mono;
};

// --- Raw packet analysis and padding (packet) ----------------------------------

namespace packet {

struct Packet {
    uint8_t toc = 0;
    std::vector<std::pair<const uint8_t*, size_t>> frames;
    size_t payload_offset = 0;
};

Bandwidth get_bandwidth(const uint8_t* data, size_t len);
Channels get_nb_channels(const uint8_t* data, size_t len);
size_t get_nb_frames(const uint8_t* data, size_t len);
size_t get_nb_samples(const uint8_t* data, size_t len, uint32_t sample_rate);
size_t get_samples_per_frame(const uint8_t* data, size_t len, uint32_t sample_rate);
Packet parse(const uint8_t* data, size_t len);
size_t pad(uint8_t* data, size_t buf_len, size_t prev_len);
size_t unpad(uint8_t* data, size_t len);

}  // namespace packet

// --- Soft amplitude limiting (SoftClip) ----------------------------------------

class SoftClip {
public:
    explicit SoftClip(Channels channels) : channels_(channels) {}
    void apply(float* signal, size_t len);

private:
    Channels channels_ = Channels::Mono;
    std::array<float, 2> memory_ = {0.0f, 0.0f};
};

// --- Packet repacketizer (Repacketizer) ----------------------------------------

class Repacketizer;

class RepacketizerState {
public:
    explicit RepacketizerState(Repacketizer& rp);

    RepacketizerState& cat(const uint8_t* packet, size_t len);
    size_t get_nb_frames() const;
    size_t out(uint8_t* buffer, size_t len);
    size_t out_range(size_t begin, size_t end, uint8_t* buffer, size_t len);

private:
    OpusRepacketizer* ptr_ = nullptr;
};

class Repacketizer {
public:
    static Repacketizer create();

    Repacketizer() = default;
    ~Repacketizer();

    Repacketizer(const Repacketizer&) = delete;
    Repacketizer& operator=(const Repacketizer&) = delete;
    Repacketizer(Repacketizer&& other) noexcept;
    Repacketizer& operator=(Repacketizer&& other) noexcept;

    RepacketizerState begin();
    size_t combine(const std::vector<std::pair<const uint8_t*, size_t>>& inputs, uint8_t* output,
                   size_t output_len);

private:
    friend class RepacketizerState;
    explicit Repacketizer(OpusRepacketizer* ptr) : ptr_(ptr) {}

    OpusRepacketizer* ptr_ = nullptr;
};

}  // namespace magnum_opus
