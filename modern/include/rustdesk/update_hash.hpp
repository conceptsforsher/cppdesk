// SPDX-License-Identifier: AGPL-3.0-only
// update_hash.hpp — translation of modern src/update_hash.rs (commit 8cf2266).
#pragma once

#include <istream>
#include <stdexcept>
#include <string>

namespace rustdesk::update_hash {

inline constexpr size_t kSha256HexLength = 64;
inline constexpr size_t kUpdateHashBufferSize = 8192;

enum class Sha256ErrorKind {
    InvalidExpected,
    Mismatch,
    Io,
};

struct Sha256VerificationError : std::runtime_error {
    Sha256ErrorKind kind;
    std::string expected_sha256;
    std::string actual_sha256;

    Sha256VerificationError(Sha256ErrorKind k,
                            std::string msg,
                            std::string expected = {},
                            std::string actual = {})
        : std::runtime_error(std::move(msg)),
          kind(k),
          expected_sha256(std::move(expected)),
          actual_sha256(std::move(actual)) {}
};

// Computes lowercase hex SHA-256 of the remaining bytes in `reader`.
std::string sha256_reader_hex(std::istream& reader);

// Verifies SHA-256 of `reader` from offset 0 against `expected_sha256`
// (trimmed & lowercased), always rewinding `reader` back to offset 0.
void verify_sha256_reader(std::istream& reader, const std::string& expected_sha256);

}  // namespace rustdesk::update_hash
