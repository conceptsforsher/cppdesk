// SPDX-License-Identifier: AGPL-3.0-only
// bytes_codec.hpp — translation of modern libs/hbb_common/src/bytes_codec.rs.
//
// Same length-delimited framing as the 2021 port, plus the modern hard limits:
// MAX_FRAME_LENGTH (0x3FFF_FFFF) and an explicit set_max_packet_length() check
// performed on the header before any payload is buffered. A vector-based
// decoder never preallocates from the header, so the upstream
// MAX_PREALLOCATED_PAYLOAD_LEN guard is satisfied by construction.
//
// Error mapping: InvalidData "Too big packet" -> std::length_error;
// InvalidInput "Overflow" -> std::overflow_error; Ok(None) -> nullopt.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace hbb_common {

// Largest payload representable by the four-byte RustDesk frame header.
inline constexpr size_t kMaxFrameLength = 0x3FFFFFFF;

class BytesCodec {
public:
    BytesCodec() = default;

    void set_raw() { raw_ = true; }
    void set_max_packet_length(size_t n) { max_packet_length_ = n; }

    // Consumes one frame from the front of `buf` when complete.
    std::optional<std::vector<uint8_t>> decode(std::vector<uint8_t>& buf);
    // Appends one encoded frame to `out`.
    void encode(const uint8_t* data, size_t len, std::vector<uint8_t>& out);
    void encode(const std::vector<uint8_t>& data, std::vector<uint8_t>& out) {
        encode(data.data(), data.size(), out);
    }

private:
    enum class State { Head, Data };

    std::optional<size_t> decode_head(std::vector<uint8_t>& buf);
    static std::optional<std::vector<uint8_t>> decode_data(size_t n,
                                                            std::vector<uint8_t>& buf);

    State state_ = State::Head;
    size_t pending_ = 0;  // valid only in State::Data
    bool raw_ = false;
    size_t max_packet_length_ = static_cast<size_t>(-1);
};

}  // namespace hbb_common
