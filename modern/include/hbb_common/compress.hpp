// SPDX-License-Identifier: AGPL-3.0-only
// compress.hpp — translation of modern libs/hbb_common/src/compress.rs.
//
// zstd block API (level 3 = config::COMPRESS_LEVEL). Modern upstream bounds
// decompression at 256 MiB; the limit is enforced by a streaming decoder so a
// hostile frame cannot force unbounded allocation.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace hbb_common {

inline constexpr size_t kMaxDecompressedSize = 256u * 1024u * 1024u;

std::vector<uint8_t> compress(const uint8_t* data, size_t len);
inline std::vector<uint8_t> compress(const std::vector<uint8_t>& data) {
    return compress(data.data(), data.size());
}

// Returns an empty vector on any error, exactly like upstream.
std::vector<uint8_t> decompress(const uint8_t* data, size_t len);
inline std::vector<uint8_t> decompress(const std::vector<uint8_t>& data) {
    return decompress(data.data(), data.size());
}

// Exposed for tests (upstream `decompress_with_limit` is private).
bool decompress_with_limit(const uint8_t* data, size_t len, size_t limit,
                           std::vector<uint8_t>& out);

}  // namespace hbb_common
