// SPDX-License-Identifier: AGPL-3.0-only
// auth_2fa.hpp — translation of modern src/auth_2fa.rs (commit 8cf2266).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::auth_2fa {

inline constexpr const char* kIssuer = "RustDesk";
inline constexpr const char* kTagLogin = "Connection";

// RFC 6238 SHA-1 TOTP implementation (parity with totp-rs).
class Totp {
public:
    Totp(std::vector<uint8_t> secret,
         size_t digits = 6,
         uint64_t skew = 1,
         uint64_t step = 30,
         std::string issuer = "RustDesk Connection",
         std::string account_name = {});

    std::string generate_at(uint64_t unix_seconds) const;
    std::string generate_current() const;
    bool check_at(const std::string& token, uint64_t unix_seconds) const;
    bool check_current(const std::string& token) const;
    std::string get_url() const;
    std::string secret_base32() const;

    const std::vector<uint8_t>& secret() const { return secret_; }
    size_t digits() const { return digits_; }
    uint64_t step() const { return step_; }
    const std::string& issuer() const { return issuer_; }
    const std::string& account_name() const { return account_name_; }

private:
    std::vector<uint8_t> secret_;
    size_t digits_ = 6;
    uint64_t skew_ = 1;
    uint64_t step_ = 30;
    std::string issuer_;
    std::string account_name_;
};

struct TOTPInfo {
    std::string name;
    std::vector<uint8_t> secret;
    size_t digits = 6;
    int64_t created_at = 0;

    Totp new_totp() const;
    static TOTPInfo gen_totp_info(const std::string& name, size_t digits = 6);
    std::string into_string() const;
    static Totp from_str(const std::string& data);
};

// Generates a new 6-digit TOTP secret for the given ID, caches it as pending,
// and returns its `otpauth://totp/...` provisioning URI.
std::string generate2fa(const std::string& account_id = {});

// Verifies `code` against the pending TOTP secret; on success stores the
// encrypted TOTPInfo into Config2 option "2fa" and returns true.
bool verify2fa(const std::string& code);

// Loads the configured TOTP verifier from `raw` (or Config2 option "2fa").
std::optional<Totp> get_2fa(const std::optional<std::string>& raw = std::nullopt);

struct TelegramBot {
    std::string token_str;
    std::vector<uint8_t> token;
    std::string chat_id;

    // Debug string that redacts both `token_str` and `token` (upstream parity).
    std::string debug_string() const;
    std::string into_string() const;
    void save() const;
    static std::optional<TelegramBot> get();
};

// Sends a strict-TLS HTTPS POST (never accepts invalid certificates; never leaks URL/token).
std::string post_telegram(const std::string& url, const std::string& body);
void send_2fa_code_to_telegram(const std::string& text, const TelegramBot& bot);
std::optional<std::string> get_chatid_telegram(const std::string& bot_token);

// Base32 RFC 4648 helpers (no padding, uppercase).
std::string base32_encode(const std::vector<uint8_t>& bytes);
std::vector<uint8_t> base32_decode(const std::string& text);

}  // namespace rustdesk::auth_2fa
