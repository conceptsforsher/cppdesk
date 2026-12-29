// SPDX-License-Identifier: AGPL-3.0-only
// password_security.hpp — translation of modern libs/hbb_common/src/password_security.rs.
//
// Temporary/permanent password policy, approve mode and the "00"-prefixed
// secretbox envelope used by Config/PeerConfig storage.
//
// Mapping: `Result<_, ()>` -> std::optional; `(a, b, c)` tuples stay tuples.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace hbb_common {

enum class ApproveMode { Both, Password, Click };

void update_temporary_password();
std::string temporary_password();
size_t temporary_password_length();

bool temporary_enabled();
bool permanent_enabled();
bool has_valid_password();

ApproveMode approve_mode();
bool hide_cm();

// "00" + base64(secretbox envelope); returns the input unchanged when it is
// already encrypted or the version is not "00".
std::string encrypt_str_or_original(const std::string& s, const std::string& version,
                                    size_t max_len);
// (value, decryption_succeeded, should_store_re_encrypted)
std::tuple<std::string, bool, bool> decrypt_str_or_original(const std::string& s,
                                                            const std::string& current_version);
std::vector<uint8_t> encrypt_vec_or_original(const std::vector<uint8_t>& v,
                                             const std::string& version, size_t max_len);
std::tuple<std::vector<uint8_t>, bool, bool> decrypt_vec_or_original(
    const std::vector<uint8_t>& v, const std::string& current_version);

// secretbox with a machine-derived 32-byte key; FORMAT_V1 payload layout.
std::optional<std::vector<uint8_t>> symmetric_crypt(const std::vector<uint8_t>& data,
                                                    bool encrypt);

// Exposed for tests.
bool is_encrypted(const std::vector<uint8_t>& v);

}  // namespace hbb_common
