// SPDX-License-Identifier: AGPL-3.0-only
// opus.cpp — implementation of libs/magnum-opus on top of system libopus.
#include <magnum_opus/opus.hpp>

#include <opus/opus.h>

#include <limits>
#include <string>

namespace magnum_opus {
namespace {

ErrorCode error_code_from_int(int value) {
    switch (value) {
        case OPUS_BAD_ARG: return ErrorCode::BadArg;
        case OPUS_BUFFER_TOO_SMALL: return ErrorCode::BufferTooSmall;
        case OPUS_INTERNAL_ERROR: return ErrorCode::InternalError;
        case OPUS_INVALID_PACKET: return ErrorCode::InvalidPacket;
        case OPUS_UNIMPLEMENTED: return ErrorCode::Unimplemented;
        case OPUS_INVALID_STATE: return ErrorCode::InvalidState;
        case OPUS_ALLOC_FAIL: return ErrorCode::AllocFail;
        default: return ErrorCode::Unknown;
    }
}

Bandwidth decode_bandwidth(int value, const char* what) {
    switch (value) {
        case OPUS_AUTO: return Bandwidth::Auto;
        case OPUS_BANDWIDTH_NARROWBAND: return Bandwidth::Narrowband;
        case OPUS_BANDWIDTH_MEDIUMBAND: return Bandwidth::Mediumband;
        case OPUS_BANDWIDTH_WIDEBAND: return Bandwidth::Wideband;
        case OPUS_BANDWIDTH_SUPERWIDEBAND: return Bandwidth::Superwideband;
        case OPUS_BANDWIDTH_FULLBAND: return Bandwidth::Fullband;
        default: throw Error(what, ErrorCode::BadArg);
    }
}

int check_len(size_t val) {
    if (val > static_cast<size_t>(std::numeric_limits<int>::max())) {
        throw std::overflow_error("opus length out of range");
    }
    return static_cast<int>(val);
}

int check_ret(int code, const char* what) {
    if (code < 0) {
        throw Error(what, error_code_from_int(code));
    }
    return code;
}

}  // namespace

const char* error_description(ErrorCode code) {
    return ::opus_strerror(static_cast<int>(code));
}

Error::Error(const char* function, ErrorCode code)
    : std::runtime_error(std::string(function) + ": " + error_description(code)),
      function_(function),
      code_(code) {}

const char* version() {
    return ::opus_get_version_string();
}

// --- Encoder ------------------------------------------------------------------

Encoder Encoder::create(uint32_t sample_rate, Channels channels, Application mode) {
    int err = OPUS_OK;
    OpusEncoder* ptr = ::opus_encoder_create(
        static_cast<opus_int32>(sample_rate),
        static_cast<int>(channels),
        static_cast<int>(mode),
        &err);
    if (err != OPUS_OK || !ptr) {
        throw Error("opus_encoder_create", error_code_from_int(err));
    }
    return Encoder(ptr, channels);
}

Encoder::~Encoder() {
    if (ptr_) {
        ::opus_encoder_destroy(ptr_);
        ptr_ = nullptr;
    }
}

Encoder::Encoder(Encoder&& other) noexcept : ptr_(other.ptr_), channels_(other.channels_) {
    other.ptr_ = nullptr;
}

Encoder& Encoder::operator=(Encoder&& other) noexcept {
    if (this != &other) {
        if (ptr_) ::opus_encoder_destroy(ptr_);
        ptr_ = other.ptr_;
        channels_ = other.channels_;
        other.ptr_ = nullptr;
    }
    return *this;
}

size_t Encoder::encode(const int16_t* input, size_t input_len, uint8_t* output, size_t output_len) {
    const int n = check_ret(
        ::opus_encode(ptr_, input, check_len(input_len) / static_cast<int>(channels_),
                      output, check_len(output_len)),
        "opus_encode");
    return static_cast<size_t>(n);
}

size_t Encoder::encode_float(const float* input, size_t input_len, uint8_t* output,
                             size_t output_len) {
    const int n = check_ret(
        ::opus_encode_float(ptr_, input, check_len(input_len) / static_cast<int>(channels_),
                            output, check_len(output_len)),
        "opus_encode_float");
    return static_cast<size_t>(n);
}

std::vector<uint8_t> Encoder::encode_vec(const int16_t* input, size_t input_len, size_t max_size) {
    std::vector<uint8_t> out(max_size, 0);
    const size_t n = encode(input, input_len, out.data(), out.size());
    out.resize(n);
    return out;
}

std::vector<uint8_t> Encoder::encode_vec_float(const float* input, size_t input_len,
                                               size_t max_size) {
    std::vector<uint8_t> out(max_size, 0);
    const size_t n = encode_float(input, input_len, out.data(), out.size());
    out.resize(n);
    return out;
}

void Encoder::reset_state() {
    check_ret(::opus_encoder_ctl(ptr_, OPUS_RESET_STATE), "opus_encoder_ctl(OPUS_RESET_STATE)");
}

uint32_t Encoder::get_final_range() {
    opus_uint32 value = 0;
    check_ret(::opus_encoder_ctl(ptr_, OPUS_GET_FINAL_RANGE(&value)),
              "opus_encoder_ctl(OPUS_GET_FINAL_RANGE)");
    return static_cast<uint32_t>(value);
}

Bandwidth Encoder::get_bandwidth() {
    opus_int32 value = 0;
    check_ret(::opus_encoder_ctl(ptr_, OPUS_GET_BANDWIDTH(&value)),
              "opus_encoder_ctl(OPUS_GET_BANDWIDTH)");
    return decode_bandwidth(value, "opus_encoder_ctl(OPUS_GET_BANDWIDTH)");
}

uint32_t Encoder::get_sample_rate() {
    opus_int32 value = 0;
    check_ret(::opus_encoder_ctl(ptr_, OPUS_GET_SAMPLE_RATE(&value)),
              "opus_encoder_ctl(OPUS_GET_SAMPLE_RATE)");
    return static_cast<uint32_t>(value);
}

void Encoder::set_bitrate(Bitrate value) {
    opus_int32 v = OPUS_AUTO;
    if (value.kind == Bitrate::Kind::Max) {
        v = OPUS_BITRATE_MAX;
    } else if (value.kind == Bitrate::Kind::Bits) {
        v = static_cast<opus_int32>(value.bits);
    }
    check_ret(::opus_encoder_ctl(ptr_, OPUS_SET_BITRATE(v)),
              "opus_encoder_ctl(OPUS_SET_BITRATE)");
}

Bitrate Encoder::get_bitrate() {
    opus_int32 value = 0;
    check_ret(::opus_encoder_ctl(ptr_, OPUS_GET_BITRATE(&value)),
              "opus_encoder_ctl(OPUS_GET_BITRATE)");
    if (value == OPUS_AUTO) return Bitrate::make_auto();
    if (value == OPUS_BITRATE_MAX) return Bitrate::make_max();
    return Bitrate::make_bits(static_cast<int32_t>(value));
}

void Encoder::set_vbr(bool vbr) {
    check_ret(::opus_encoder_ctl(ptr_, OPUS_SET_VBR(vbr ? 1 : 0)),
              "opus_encoder_ctl(OPUS_SET_VBR)");
}

bool Encoder::get_vbr() {
    opus_int32 value = 0;
    check_ret(::opus_encoder_ctl(ptr_, OPUS_GET_VBR(&value)), "opus_encoder_ctl(OPUS_GET_VBR)");
    return value != 0;
}

void Encoder::set_vbr_constraint(bool vbr) {
    check_ret(::opus_encoder_ctl(ptr_, OPUS_SET_VBR_CONSTRAINT(vbr ? 1 : 0)),
              "opus_encoder_ctl(OPUS_SET_VBR_CONSTRAINT)");
}

bool Encoder::get_vbr_constraint() {
    opus_int32 value = 0;
    check_ret(::opus_encoder_ctl(ptr_, OPUS_GET_VBR_CONSTRAINT(&value)),
              "opus_encoder_ctl(OPUS_GET_VBR_CONSTRAINT)");
    return value != 0;
}

void Encoder::set_inband_fec(bool value) {
    check_ret(::opus_encoder_ctl(ptr_, OPUS_SET_INBAND_FEC(value ? 1 : 0)),
              "opus_encoder_ctl(OPUS_SET_INBAND_FEC)");
}

bool Encoder::get_inband_fec() {
    opus_int32 value = 0;
    check_ret(::opus_encoder_ctl(ptr_, OPUS_GET_INBAND_FEC(&value)),
              "opus_encoder_ctl(OPUS_GET_INBAND_FEC)");
    return value != 0;
}

void Encoder::set_packet_loss_perc(int32_t value) {
    check_ret(::opus_encoder_ctl(ptr_, OPUS_SET_PACKET_LOSS_PERC(static_cast<opus_int32>(value))),
              "opus_encoder_ctl(OPUS_SET_PACKET_LOSS_PERC)");
}

int32_t Encoder::get_packet_loss_perc() {
    opus_int32 value = 0;
    check_ret(::opus_encoder_ctl(ptr_, OPUS_GET_PACKET_LOSS_PERC(&value)),
              "opus_encoder_ctl(OPUS_GET_PACKET_LOSS_PERC)");
    return static_cast<int32_t>(value);
}

int32_t Encoder::get_lookahead() {
    opus_int32 value = 0;
    check_ret(::opus_encoder_ctl(ptr_, OPUS_GET_LOOKAHEAD(&value)),
              "opus_encoder_ctl(OPUS_GET_LOOKAHEAD)");
    return static_cast<int32_t>(value);
}

// --- Decoder ------------------------------------------------------------------

Decoder Decoder::create(uint32_t sample_rate, Channels channels) {
    int err = OPUS_OK;
    OpusDecoder* ptr = ::opus_decoder_create(
        static_cast<opus_int32>(sample_rate),
        static_cast<int>(channels),
        &err);
    if (err != OPUS_OK || !ptr) {
        throw Error("opus_decoder_create", error_code_from_int(err));
    }
    return Decoder(ptr, channels);
}

Decoder::~Decoder() {
    if (ptr_) {
        ::opus_decoder_destroy(ptr_);
        ptr_ = nullptr;
    }
}

Decoder::Decoder(Decoder&& other) noexcept : ptr_(other.ptr_), channels_(other.channels_) {
    other.ptr_ = nullptr;
}

Decoder& Decoder::operator=(Decoder&& other) noexcept {
    if (this != &other) {
        if (ptr_) ::opus_decoder_destroy(ptr_);
        ptr_ = other.ptr_;
        channels_ = other.channels_;
        other.ptr_ = nullptr;
    }
    return *this;
}

size_t Decoder::decode(const uint8_t* input, size_t input_len, int16_t* output, size_t output_len,
                       bool fec) {
    const unsigned char* ptr = (input_len == 0) ? nullptr : input;
    const int n = check_ret(
        ::opus_decode(ptr_, ptr, check_len(input_len), output,
                      check_len(output_len) / static_cast<int>(channels_), fec ? 1 : 0),
        "opus_decode");
    return static_cast<size_t>(n);
}

size_t Decoder::decode_float(const uint8_t* input, size_t input_len, float* output,
                             size_t output_len, bool fec) {
    const unsigned char* ptr = (input_len == 0) ? nullptr : input;
    const int n = check_ret(
        ::opus_decode_float(ptr_, ptr, check_len(input_len), output,
                            check_len(output_len) / static_cast<int>(channels_), fec ? 1 : 0),
        "opus_decode_float");
    return static_cast<size_t>(n);
}

size_t Decoder::get_nb_samples(const uint8_t* packet, size_t packet_len) const {
    const int n = check_ret(
        ::opus_decoder_get_nb_samples(ptr_, packet, check_len(packet_len)),
        "opus_decoder_get_nb_samples");
    return static_cast<size_t>(n);
}

void Decoder::reset_state() {
    check_ret(::opus_decoder_ctl(ptr_, OPUS_RESET_STATE), "opus_decoder_ctl(OPUS_RESET_STATE)");
}

uint32_t Decoder::get_final_range() {
    opus_uint32 value = 0;
    check_ret(::opus_decoder_ctl(ptr_, OPUS_GET_FINAL_RANGE(&value)),
              "opus_decoder_ctl(OPUS_GET_FINAL_RANGE)");
    return static_cast<uint32_t>(value);
}

Bandwidth Decoder::get_bandwidth() {
    opus_int32 value = 0;
    check_ret(::opus_decoder_ctl(ptr_, OPUS_GET_BANDWIDTH(&value)),
              "opus_decoder_ctl(OPUS_GET_BANDWIDTH)");
    return decode_bandwidth(value, "opus_decoder_ctl(OPUS_GET_BANDWIDTH)");
}

uint32_t Decoder::get_sample_rate() {
    opus_int32 value = 0;
    check_ret(::opus_decoder_ctl(ptr_, OPUS_GET_SAMPLE_RATE(&value)),
              "opus_decoder_ctl(OPUS_GET_SAMPLE_RATE)");
    return static_cast<uint32_t>(value);
}

void Decoder::set_gain(int32_t gain) {
    check_ret(::opus_decoder_ctl(ptr_, OPUS_SET_GAIN(static_cast<opus_int32>(gain))),
              "opus_decoder_ctl(OPUS_SET_GAIN)");
}

int32_t Decoder::get_gain() {
    opus_int32 value = 0;
    check_ret(::opus_decoder_ctl(ptr_, OPUS_GET_GAIN(&value)), "opus_decoder_ctl(OPUS_GET_GAIN)");
    return static_cast<int32_t>(value);
}

uint32_t Decoder::get_last_packet_duration() {
    opus_int32 value = 0;
    check_ret(::opus_decoder_ctl(ptr_, OPUS_GET_LAST_PACKET_DURATION(&value)),
              "opus_decoder_ctl(OPUS_GET_LAST_PACKET_DURATION)");
    return static_cast<uint32_t>(value);
}

int32_t Decoder::get_pitch() {
    opus_int32 value = 0;
    check_ret(::opus_decoder_ctl(ptr_, OPUS_GET_PITCH(&value)), "opus_decoder_ctl(OPUS_GET_PITCH)");
    return static_cast<int32_t>(value);
}

// --- packet -------------------------------------------------------------------

namespace packet {

Bandwidth get_bandwidth(const uint8_t* data, size_t len) {
    if (!data || len < 1) {
        throw Error("opus_packet_get_bandwidth", ErrorCode::BadArg);
    }
    const int bw = check_ret(::opus_packet_get_bandwidth(data), "opus_packet_get_bandwidth");
    return decode_bandwidth(bw, "opus_packet_get_bandwidth");
}

Channels get_nb_channels(const uint8_t* data, size_t len) {
    if (!data || len < 1) {
        throw Error("opus_packet_get_nb_channels", ErrorCode::BadArg);
    }
    const int ch = check_ret(::opus_packet_get_nb_channels(data), "opus_packet_get_nb_channels");
    if (ch == 1) return Channels::Mono;
    if (ch == 2) return Channels::Stereo;
    throw Error("opus_packet_get_nb_channels", ErrorCode::BadArg);
}

size_t get_nb_frames(const uint8_t* data, size_t len) {
    const int n = check_ret(::opus_packet_get_nb_frames(data, check_len(len)),
                            "opus_packet_get_nb_frames");
    return static_cast<size_t>(n);
}

size_t get_nb_samples(const uint8_t* data, size_t len, uint32_t sample_rate) {
    const int n = check_ret(
        ::opus_packet_get_nb_samples(data, check_len(len), static_cast<opus_int32>(sample_rate)),
        "opus_packet_get_nb_samples");
    return static_cast<size_t>(n);
}

size_t get_samples_per_frame(const uint8_t* data, size_t len, uint32_t sample_rate) {
    if (!data || len < 1) {
        throw Error("opus_packet_get_samples_per_frame", ErrorCode::BadArg);
    }
    const int n = check_ret(
        ::opus_packet_get_samples_per_frame(data, static_cast<opus_int32>(sample_rate)),
        "opus_packet_get_samples_per_frame");
    return static_cast<size_t>(n);
}

Packet parse(const uint8_t* data, size_t len) {
    unsigned char toc = 0;
    const unsigned char* frames[48] = {};
    opus_int16 sizes[48] = {};
    int payload_offset = 0;
    const int num_frames = check_ret(
        ::opus_packet_parse(data, check_len(len), &toc, frames, sizes, &payload_offset),
        "opus_packet_parse");
    Packet out;
    out.toc = static_cast<uint8_t>(toc);
    out.payload_offset = static_cast<size_t>(payload_offset);
    out.frames.reserve(static_cast<size_t>(num_frames));
    for (int i = 0; i < num_frames; ++i) {
        out.frames.emplace_back(frames[i], static_cast<size_t>(sizes[i]));
    }
    return out;
}

size_t pad(uint8_t* data, size_t buf_len, size_t prev_len) {
    const int r = check_ret(::opus_packet_pad(data, check_len(prev_len), check_len(buf_len)),
                            "opus_packet_pad");
    return static_cast<size_t>(r);
}

size_t unpad(uint8_t* data, size_t len) {
    const int r = check_ret(::opus_packet_unpad(data, check_len(len)), "opus_packet_unpad");
    return static_cast<size_t>(r);
}

}  // namespace packet

// --- SoftClip -----------------------------------------------------------------

void SoftClip::apply(float* signal, size_t len) {
    ::opus_pcm_soft_clip(signal, check_len(len) / static_cast<int>(channels_),
                         static_cast<int>(channels_), memory_.data());
}

// --- Repacketizer -------------------------------------------------------------

RepacketizerState::RepacketizerState(Repacketizer& rp) : ptr_(rp.ptr_) {
    ::opus_repacketizer_init(ptr_);
}

RepacketizerState& RepacketizerState::cat(const uint8_t* packet, size_t len) {
    check_ret(::opus_repacketizer_cat(ptr_, packet, check_len(len)), "opus_repacketizer_cat");
    return *this;
}

size_t RepacketizerState::get_nb_frames() const {
    return static_cast<size_t>(::opus_repacketizer_get_nb_frames(ptr_));
}

size_t RepacketizerState::out(uint8_t* buffer, size_t len) {
    const int r = check_ret(::opus_repacketizer_out(ptr_, buffer, check_len(len)),
                            "opus_repacketizer_out");
    return static_cast<size_t>(r);
}

size_t RepacketizerState::out_range(size_t begin, size_t end, uint8_t* buffer, size_t len) {
    const int r = check_ret(
        ::opus_repacketizer_out_range(ptr_, check_len(begin), check_len(end), buffer,
                                      check_len(len)),
        "opus_repacketizer_out_range");
    return static_cast<size_t>(r);
}

Repacketizer Repacketizer::create() {
    OpusRepacketizer* ptr = ::opus_repacketizer_create();
    if (!ptr) {
        throw Error("opus_repacketizer_create", ErrorCode::AllocFail);
    }
    return Repacketizer(ptr);
}

Repacketizer::~Repacketizer() {
    if (ptr_) {
        ::opus_repacketizer_destroy(ptr_);
        ptr_ = nullptr;
    }
}

Repacketizer::Repacketizer(Repacketizer&& other) noexcept : ptr_(other.ptr_) {
    other.ptr_ = nullptr;
}

Repacketizer& Repacketizer::operator=(Repacketizer&& other) noexcept {
    if (this != &other) {
        if (ptr_) ::opus_repacketizer_destroy(ptr_);
        ptr_ = other.ptr_;
        other.ptr_ = nullptr;
    }
    return *this;
}

RepacketizerState Repacketizer::begin() {
    return RepacketizerState(*this);
}

size_t Repacketizer::combine(const std::vector<std::pair<const uint8_t*, size_t>>& inputs,
                             uint8_t* output, size_t output_len) {
    RepacketizerState st = begin();
    for (const auto& [ptr, len] : inputs) {
        st.cat(ptr, len);
    }
    return st.out(output, output_len);
}

}  // namespace magnum_opus
