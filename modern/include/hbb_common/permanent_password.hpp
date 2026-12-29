// SPDX-License-Identifier: AGPL-3.0-only
// permanent_password.hpp — translation of modern libs/hbb_common/src/config/permanent_password.rs
// (rustdesk@8cf2266, v1.5.5).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>

namespace hbb_common {

inline constexpr char kPasswordEncVersion[] = "00";
inline constexpr char kPermanentPasswordEncVersion[] = "01";
inline constexpr char kPermanentPasswordHashPrefix[] = "00";
inline constexpr char kHbbsPresetPasswordHashPrefix[] = "00";
inline constexpr size_t kPermanentPasswordH1Len = 32;
inline constexpr size_t kDefaultSaltLen = 32;
inline constexpr size_t kEncryptMaxLen = 128;

using PermanentPasswordH1 = std::array<uint8_t, kPermanentPasswordH1Len>;

// SHA-256(password || salt).
PermanentPasswordH1 compute_permanent_password_h1(const std::string& password,
                                                  const std::string& salt);

// Constant-time comparison of two 32-byte digests via sodium_memcmp.
bool constant_time_eq_32(const PermanentPasswordH1& a, const PermanentPasswordH1& b);

// Encodes "00" + base64(h1).
std::string encode_permanent_password_storage_from_h1(const PermanentPasswordH1& h1);

// Encodes "01" + base64(symmetric_crypt("00" + base64(h1))).
std::optional<std::string> encode_permanent_password_encrypted_storage_from_h1(
    const PermanentPasswordH1& h1);

// Decodes "00" + base64(32-byte h1).
std::optional<PermanentPasswordH1> decode_permanent_password_h1_from_hashed_storage(
    const std::string& storage);

bool is_permanent_password_hashed_storage(const std::string& v);

// Decrypts "01"-prefixed permanent password storage via machine symmetric_crypt.
// Returns (plaintext_or_original, decrypted, should_store).
std::tuple<std::string, bool, bool> decrypt_permanent_password_str_or_original(
    const std::string& storage);

// Decrypts "01"-prefixed storage and decodes the inner "00"-prefixed H1 hash.
std::optional<PermanentPasswordH1> decode_permanent_password_h1_from_storage(
    const std::string& storage);

// Decodes "00" + base64(32-byte h1) for HBBS preset permanent password storage.
std::optional<PermanentPasswordH1> decode_preset_password_h1_from_storage(
    const std::string& storage);

bool local_permanent_password_storage_is_usable_for_auth(const std::string& storage,
                                                         const std::string& salt);

bool preset_permanent_password_storage_is_usable_for_auth(const std::string& storage,
                                                          const std::string& salt);

bool local_permanent_password_storage_matches_plain(const std::string& storage,
                                                    const std::string& salt,
                                                    const std::string& input);

bool preset_permanent_password_storage_matches_plain(const std::string& storage,
                                                     const std::string& salt,
                                                     const std::string& input);

// Salt can be updated only when the password is empty, plaintext, or decryptable
// legacy storage. Current-prefixed ("01") storage is treated as salt-bound.
bool password_is_empty_or_not_hashed(const std::string& permanent_password_storage);

}  // namespace hbb_common
