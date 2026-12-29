// SPDX-License-Identifier: AGPL-3.0-only
// permanent_password.cpp — translation of modern libs/hbb_common/src/config/permanent_password.rs
// (rustdesk@8cf2266, v1.5.5).
#include <hbb_common/permanent_password.hpp>

#include <hbb_common/password_security.hpp>

#include <openssl/evp.h>
#include <sodium.h>

#include <cstring>
#include <vector>

namespace hbb_common {

namespace {

constexpr size_t kVersionLen = 2;

void ensure_sodium() {
    static const bool ok = []() { return sodium_init() >= 0; }();
    (void)ok;
}

std::string b64_encode_std(const uint8_t* data, size_t len) {
    ensure_sodium();
    const size_t maxlen = sodium_base64_encoded_len(len, sodium_base64_VARIANT_ORIGINAL);
    std::string out(maxlen, '\0');
    sodium_bin2base64(out.data(), maxlen, data, len, sodium_base64_VARIANT_ORIGINAL);
    // sodium_bin2base64 writes a NUL terminator.
    const size_t actual = std::strlen(out.c_str());
    out.resize(actual);
    return out;
}

std::optional<std::vector<uint8_t>> b64_decode_std(const char* data, size_t len) {
    ensure_sodium();
    if (len == 0) return std::vector<uint8_t>{};
    std::vector<uint8_t> out(len);
    size_t bin_len = 0;
    const char* end = nullptr;
    if (sodium_base642bin(out.data(), out.size(), data, len, nullptr, &bin_len, &end,
                          sodium_base64_VARIANT_ORIGINAL) != 0) {
        return std::nullopt;
    }
    if (end != data + len) {
        return std::nullopt;
    }
    out.resize(bin_len);
    return out;
}

size_t utf8_char_count(const std::string& s) {
    size_t count = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0) != 0x80) ++count;
    }
    return count;
}

std::optional<PermanentPasswordH1> decode_password_h1_after_prefix(const std::string& storage,
                                                                   const char* prefix) {
    const size_t plen = std::strlen(prefix);
    if (storage.size() < plen || storage.compare(0, plen, prefix) != 0) {
        return std::nullopt;
    }
    const auto decoded = b64_decode_std(storage.data() + plen, storage.size() - plen);
    if (!decoded.has_value() || decoded->size() != kPermanentPasswordH1Len) {
        return std::nullopt;
    }
    PermanentPasswordH1 h1{};
    std::memcpy(h1.data(), decoded->data(), kPermanentPasswordH1Len);
    return h1;
}

std::optional<std::string> encrypt_permanent_password_storage(const std::string& storage) {
    if (utf8_char_count(storage) > kEncryptMaxLen) {
        return std::nullopt;
    }
    const std::vector<uint8_t> plain(storage.begin(), storage.end());
    const auto encrypted = symmetric_crypt(plain, true);
    if (!encrypted.has_value()) {
        return std::nullopt;
    }
    return std::string(kPermanentPasswordEncVersion) +
           b64_encode_std(encrypted->data(), encrypted->size());
}

}  // namespace

PermanentPasswordH1 compute_permanent_password_h1(const std::string& password,
                                                  const std::string& salt) {
    PermanentPasswordH1 out{};
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) return out;
    unsigned int out_len = 0;
    EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);
    if (!password.empty()) EVP_DigestUpdate(ctx, password.data(), password.size());
    if (!salt.empty()) EVP_DigestUpdate(ctx, salt.data(), salt.size());
    EVP_DigestFinal_ex(ctx, out.data(), &out_len);
    EVP_MD_CTX_free(ctx);
    return out;
}

bool constant_time_eq_32(const PermanentPasswordH1& a, const PermanentPasswordH1& b) {
    ensure_sodium();
    return sodium_memcmp(a.data(), b.data(), kPermanentPasswordH1Len) == 0;
}

std::string encode_permanent_password_storage_from_h1(const PermanentPasswordH1& h1) {
    return std::string(kPermanentPasswordHashPrefix) + b64_encode_std(h1.data(), h1.size());
}

std::optional<std::string> encode_permanent_password_encrypted_storage_from_h1(
    const PermanentPasswordH1& h1) {
    const std::string hashed_storage = encode_permanent_password_storage_from_h1(h1);
    return encrypt_permanent_password_storage(hashed_storage);
}

std::optional<PermanentPasswordH1> decode_permanent_password_h1_from_hashed_storage(
    const std::string& storage) {
    return decode_password_h1_after_prefix(storage, kPermanentPasswordHashPrefix);
}

bool is_permanent_password_hashed_storage(const std::string& v) {
    return decode_permanent_password_h1_from_hashed_storage(v).has_value();
}

std::tuple<std::string, bool, bool> decrypt_permanent_password_str_or_original(
    const std::string& storage) {
    if (storage.size() > kVersionLen &&
        storage.compare(0, kVersionLen, kPermanentPasswordEncVersion) == 0) {
        const auto decoded =
            b64_decode_std(storage.data() + kVersionLen, storage.size() - kVersionLen);
        if (decoded.has_value()) {
            const auto plain = symmetric_crypt(*decoded, false);
            if (plain.has_value()) {
                return {std::string(plain->begin(), plain->end()), true, false};
            }
        }
    }
    return {storage, false, !storage.empty()};
}

std::optional<PermanentPasswordH1> decode_permanent_password_h1_from_storage(
    const std::string& storage) {
    if (storage.size() >= kVersionLen &&
        storage.compare(0, kVersionLen, kPermanentPasswordEncVersion) == 0) {
        const auto [hashed_storage, decrypted, unused_store] =
            decrypt_permanent_password_str_or_original(storage);
        (void)unused_store;
        if (!decrypted) {
            return std::nullopt;
        }
        return decode_permanent_password_h1_from_hashed_storage(hashed_storage);
    }
    return std::nullopt;
}

std::optional<PermanentPasswordH1> decode_preset_password_h1_from_storage(
    const std::string& storage) {
    return decode_password_h1_after_prefix(storage, kHbbsPresetPasswordHashPrefix);
}

bool local_permanent_password_storage_is_usable_for_auth(const std::string& storage,
                                                         const std::string& salt) {
    if (storage.empty()) {
        return false;
    }

    if (decode_permanent_password_h1_from_storage(storage).has_value()) {
        return !salt.empty();
    }
    if (storage.size() >= kVersionLen &&
        storage.compare(0, kVersionLen, kPermanentPasswordEncVersion) == 0) {
        const auto [unused_inner, decrypted, unused_store] =
            decrypt_permanent_password_str_or_original(storage);
        (void)unused_inner;
        (void)unused_store;
        if (decrypted) {
            return false;
        }
    }

    const auto [unused_plain, decrypted, looks_like_plaintext] =
        decrypt_str_or_original(storage, kPasswordEncVersion);
    (void)unused_plain;
    if (storage.size() >= kVersionLen &&
        storage.compare(0, kVersionLen, kPasswordEncVersion) == 0 && !decrypted &&
        !looks_like_plaintext) {
        return false;
    }
    return true;
}

bool preset_permanent_password_storage_is_usable_for_auth(const std::string& storage,
                                                          const std::string& salt) {
    if (storage.empty()) {
        return false;
    }
    if (salt.empty()) {
        return true;
    }
    return decode_preset_password_h1_from_storage(storage).has_value();
}

bool local_permanent_password_storage_matches_plain(const std::string& storage,
                                                    const std::string& salt,
                                                    const std::string& input) {
    if (storage.empty() || input.empty()) {
        return false;
    }
    if (!local_permanent_password_storage_is_usable_for_auth(storage, salt)) {
        return false;
    }
    const auto stored_h1 = decode_permanent_password_h1_from_storage(storage);
    if (stored_h1.has_value()) {
        if (salt.empty()) {
            return false;
        }
        const auto h1 = compute_permanent_password_h1(input, salt);
        return constant_time_eq_32(h1, *stored_h1);
    }
    return storage == input;
}

bool preset_permanent_password_storage_matches_plain(const std::string& storage,
                                                     const std::string& salt,
                                                     const std::string& input) {
    if (storage.empty() || input.empty()) {
        return false;
    }
    if (salt.empty()) {
        return storage == input;
    }
    const auto stored_h1 = decode_preset_password_h1_from_storage(storage);
    if (!stored_h1.has_value()) {
        return false;
    }
    const auto h1 = compute_permanent_password_h1(input, salt);
    return constant_time_eq_32(h1, *stored_h1);
}

bool password_is_empty_or_not_hashed(const std::string& permanent_password_storage) {
    if (permanent_password_storage.empty()) {
        return true;
    }
    if (decode_permanent_password_h1_from_storage(permanent_password_storage).has_value()) {
        return false;
    }
    if (permanent_password_storage.size() >= kVersionLen &&
        permanent_password_storage.compare(0, kVersionLen, kPermanentPasswordEncVersion) == 0) {
        return false;
    }
    const auto [unused_plain, decrypted, looks_like_plaintext] =
        decrypt_str_or_original(permanent_password_storage, kPasswordEncVersion);
    (void)unused_plain;
    return decrypted || looks_like_plaintext;
}

}  // namespace hbb_common
