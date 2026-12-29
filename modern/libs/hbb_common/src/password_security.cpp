// SPDX-License-Identifier: AGPL-3.0-only
// password_security.cpp — see password_security.hpp.
#include <hbb_common/password_security.hpp>

#include <hbb_common/config.hpp>
#include <hbb_common/config_keys.hpp>
#include <hbb_common/lib.hpp>

#include <sodium.h>

#include <algorithm>
#include <mutex>

namespace hbb_common {
namespace {

constexpr size_t kVersionLen = 2;
constexpr uint8_t kFormatV1 = 1;

std::mutex g_temp_mu;
std::string& temp_password() {
    static std::string pw = [] {
        const size_t len = temporary_password_length();
        return Config2::get_bool_option(config::keys::OPTION_ALLOW_NUMERNIC_ONE_TIME_PASSWORD)
                   ? Config::get_auto_numeric_password(len)
                   : Config::get_auto_password(len);
    }();
    return pw;
}

enum class VerificationMethod {
    OnlyUseTemporaryPassword,
    OnlyUsePermanentPassword,
    UseBothPasswords,
};

VerificationMethod verification_method() {
    const auto method = Config2::get_option("verification-method");
    if (method == "use-temporary-password") return VerificationMethod::OnlyUseTemporaryPassword;
    if (method == "use-permanent-password") return VerificationMethod::OnlyUsePermanentPassword;
    return VerificationMethod::UseBothPasswords;
}

std::string base64_encode(const uint8_t* data, size_t len) {
    const size_t out_len = sodium_base64_encoded_len(len, sodium_base64_VARIANT_ORIGINAL);
    std::string out(out_len, '\0');
    sodium_bin2base64(out.data(), out.size(), data, len, sodium_base64_VARIANT_ORIGINAL);
    while (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
}

std::optional<std::vector<uint8_t>> base64_decode(const std::string& s) {
    std::vector<uint8_t> out(s.size());
    size_t out_len = 0;
    if (sodium_base642bin(out.data(), out.size(), s.c_str(), s.size(), nullptr, &out_len, nullptr,
                          sodium_base64_VARIANT_ORIGINAL) != 0) {
        return std::nullopt;
    }
    out.resize(out_len);
    return out;
}

std::vector<uint8_t> secret_key(const std::vector<uint8_t>& seed) {
    std::vector<uint8_t> key(seed);
    key.resize(crypto_secretbox_KEYBYTES, 0);
    return key;
}

std::optional<std::vector<uint8_t>> open_payload(const std::vector<uint8_t>& data,
                                                 const std::vector<uint8_t>& key) {
    if (!data.empty() && data[0] == kFormatV1 &&
        data.size() >= 1 + crypto_secretbox_NONCEBYTES + crypto_secretbox_MACBYTES) {
        std::vector<uint8_t> nonce(crypto_secretbox_NONCEBYTES);
        std::copy(data.begin() + 1, data.begin() + 1 + crypto_secretbox_NONCEBYTES,
                  nonce.begin());
        const size_t cipher_len = data.size() - 1 - crypto_secretbox_NONCEBYTES;
        std::vector<uint8_t> plain(cipher_len - crypto_secretbox_MACBYTES);
        if (crypto_secretbox_open_easy(plain.data(), data.data() + 1 + crypto_secretbox_NONCEBYTES,
                                       cipher_len, nonce.data(), key.data()) == 0) {
            return plain;
        }
    }
    // Legacy layout: zero nonce over the whole payload.
    if (data.size() >= crypto_secretbox_MACBYTES) {
        std::vector<uint8_t> nonce(crypto_secretbox_NONCEBYTES, 0);
        std::vector<uint8_t> plain(data.size() - crypto_secretbox_MACBYTES);
        if (crypto_secretbox_open_easy(plain.data(), data.data(), data.size(), nonce.data(),
                                       key.data()) == 0) {
            return plain;
        }
    }
    return std::nullopt;
}

std::optional<std::string> encrypt(const std::vector<uint8_t>& v) {
    if (v.empty()) return std::nullopt;
    const auto encrypted = symmetric_crypt(v, true);
    if (!encrypted) return std::nullopt;
    return base64_encode(encrypted->data(), encrypted->size());
}

std::optional<std::vector<uint8_t>> decrypt(const std::string& s) {
    if (s.empty()) return std::nullopt;
    const auto decoded = base64_decode(s);
    if (!decoded) return std::nullopt;
    return symmetric_crypt(*decoded, false);
}

}  // namespace

size_t temporary_password_length() {
    const auto length = Config2::get_option("temporary-password-length");
    if (length == "8") return 8;
    if (length == "10") return 10;
    return 6;
}

void update_temporary_password() {
    std::lock_guard<std::mutex> l(g_temp_mu);
    temp_password() =
        Config2::get_bool_option(config::keys::OPTION_ALLOW_NUMERNIC_ONE_TIME_PASSWORD)
            ? Config::get_auto_numeric_password(temporary_password_length())
            : Config::get_auto_password(temporary_password_length());
}

std::string temporary_password() {
    std::lock_guard<std::mutex> l(g_temp_mu);
    return temp_password();
}

bool temporary_enabled() {
    return verification_method() != VerificationMethod::OnlyUsePermanentPassword;
}

bool permanent_enabled() {
    return verification_method() != VerificationMethod::OnlyUseTemporaryPassword;
}

bool has_valid_password() {
    // Permanent-password storage is not ported yet; the plain Config password
    // is the equivalent signal until permanent_password.rs lands (MODERN.md).
    return (temporary_enabled() && !temporary_password().empty()) ||
           (permanent_enabled() && !Config::get_password().empty());
}

ApproveMode approve_mode() {
    const auto mode = Config2::get_option("approve-mode");
    if (mode == "password") return ApproveMode::Password;
    if (mode == "click") return ApproveMode::Click;
    return ApproveMode::Both;
}

bool hide_cm() {
    return approve_mode() == ApproveMode::Password &&
           verification_method() == VerificationMethod::OnlyUsePermanentPassword &&
           Config2::get_bool_option("allow-hide-cm");
}

bool is_encrypted(const std::vector<uint8_t>& v) {
    if (v.size() <= kVersionLen || v[0] != '0' || v[1] != '0') return false;
    const std::string payload(v.begin() + kVersionLen, v.end());
    const auto decoded = base64_decode(payload);
    return decoded && decoded->size() >= crypto_secretbox_MACBYTES;
}

std::string encrypt_str_or_original(const std::string& s, const std::string& version,
                                    size_t max_len) {
    const std::vector<uint8_t> bytes(s.begin(), s.end());
    if (is_encrypted(bytes)) return s;
    if (s.size() > max_len) return "";
    if (version == "00") {
        if (const auto enc = encrypt(bytes)) return version + *enc;
    }
    return s;
}

std::tuple<std::string, bool, bool> decrypt_str_or_original(const std::string& s,
                                                            const std::string& current_version) {
    if (s.size() > kVersionLen && s[0] == '0' && s[1] == '0') {
        if (const auto dec = decrypt(s.substr(kVersionLen))) {
            return {std::string(dec->begin(), dec->end()), true, current_version != "00"};
        }
    }
    const std::vector<uint8_t> bytes(s.begin(), s.end());
    return {s, false, !s.empty() && !is_encrypted(bytes)};
}

std::vector<uint8_t> encrypt_vec_or_original(const std::vector<uint8_t>& v,
                                             const std::string& version, size_t max_len) {
    if (is_encrypted(v)) return v;
    if (v.size() > max_len) return {};
    if (version == "00") {
        if (const auto enc = encrypt(v)) {
            std::vector<uint8_t> out{'0', '0'};
            out.insert(out.end(), enc->begin(), enc->end());
            return out;
        }
    }
    return v;
}

std::tuple<std::vector<uint8_t>, bool, bool> decrypt_vec_or_original(
    const std::vector<uint8_t>& v, const std::string& current_version) {
    if (v.size() > kVersionLen && v[0] == '0' && v[1] == '0') {
        const std::string payload(v.begin() + kVersionLen, v.end());
        if (const auto dec = decrypt(payload)) {
            return {*dec, true, current_version != "00"};
        }
    }
    return {v, false, !v.empty() && !is_encrypted(v)};
}

std::optional<std::vector<uint8_t>> symmetric_crypt(const std::vector<uint8_t>& data,
                                                    bool encrypt_mode) {
    if (sodium_init() < 0) return std::nullopt;
    std::vector<uint8_t> seed;
    const std::string uuid = get_uuid();
    seed.assign(uuid.begin(), uuid.end());
    if (seed.empty()) seed = Config::get_key_pair().second;
    const auto key = secret_key(seed);
    if (encrypt_mode) {
        std::vector<uint8_t> nonce(crypto_secretbox_NONCEBYTES);
        randombytes_buf(nonce.data(), nonce.size());
        std::vector<uint8_t> out(1 + nonce.size() + data.size() + crypto_secretbox_MACBYTES);
        out[0] = kFormatV1;
        std::copy(nonce.begin(), nonce.end(), out.begin() + 1);
        crypto_secretbox_easy(out.data() + 1 + nonce.size(), data.data(), data.size(),
                              nonce.data(), key.data());
        return out;
    }
    if (auto plain = open_payload(data, key)) return plain;
    // Fallback: payload may have used the public key after a machine-id failure.
    const auto kp = Config::get_existing_key_pair();
    if (!kp.second.empty() && kp.second != seed) {
        const auto pk = secret_key(kp.second);
        return open_payload(data, pk);
    }
    return std::nullopt;
}

}  // namespace hbb_common
