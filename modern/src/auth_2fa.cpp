// SPDX-License-Identifier: AGPL-3.0-only
// auth_2fa.cpp — translation of modern src/auth_2fa.rs (commit 8cf2266).
#include <rustdesk/auth_2fa.hpp>

#include <hbb_common/config.hpp>
#include <hbb_common/json.hpp>
#include <hbb_common/lib.hpp>
#include <hbb_common/password_security.hpp>

#include <curl/curl.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <chrono>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <stdexcept>

namespace rustdesk::auth_2fa {

namespace {

std::mutex g_2fa_mu;
std::optional<std::pair<TOTPInfo, Totp>> g_current_2fa;

std::string url_encode(const std::string& s) {
    std::ostringstream oss;
    oss << std::hex << std::uppercase;
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            oss << static_cast<char>(c);
        } else {
            oss << '%' << std::setw(2) << std::setfill('0') << static_cast<int>(c);
        }
    }
    return oss.str();
}

std::string sanitize_error_without_url(const std::string& raw, const std::string& url) {
    // Strip the full URL and any bot token substring (`bot<token>`) from errors.
    std::string msg = raw;
    if (!url.empty()) {
        size_t pos = 0;
        while ((pos = msg.find(url, pos)) != std::string::npos) {
            msg.replace(pos, url.size(), "[redacted-url]");
            pos += 14;
        }
    }
    const size_t bot_pos = url.find("/bot");
    if (bot_pos != std::string::npos) {
        const size_t tok_start = bot_pos + 4;
        const size_t tok_end = url.find('/', tok_start);
        const std::string token =
            url.substr(tok_start, tok_end == std::string::npos ? std::string::npos : tok_end - tok_start);
        if (!token.empty()) {
            size_t pos = 0;
            while ((pos = msg.find(token, pos)) != std::string::npos) {
                msg.replace(pos, token.size(), "[redacted]");
                pos += 10;
            }
        }
    }
    return msg;
}

size_t curl_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

}  // namespace

std::string base32_encode(const std::vector<uint8_t>& bytes) {
    static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    std::string out;
    out.reserve((bytes.size() * 8 + 4) / 5);
    uint32_t buffer = 0;
    int bits = 0;
    for (uint8_t b : bytes) {
        buffer = (buffer << 8) | b;
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            out.push_back(kAlphabet[(buffer >> bits) & 0x1F]);
        }
    }
    if (bits > 0) {
        out.push_back(kAlphabet[(buffer << (5 - bits)) & 0x1F]);
    }
    return out;
}

std::vector<uint8_t> base32_decode(const std::string& text) {
    std::vector<uint8_t> out;
    uint32_t buffer = 0;
    int bits = 0;
    for (char ch : text) {
        if (ch == '=' || ch == ' ' || ch == '-') continue;
        int val = -1;
        if (ch >= 'A' && ch <= 'Z') val = ch - 'A';
        else if (ch >= 'a' && ch <= 'z') val = ch - 'a';
        else if (ch >= '2' && ch <= '7') val = 26 + (ch - '2');
        else throw std::runtime_error("invalid base32 character");
        buffer = (buffer << 5) | static_cast<uint32_t>(val);
        bits += 5;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((buffer >> bits) & 0xFF));
        }
    }
    return out;
}

Totp::Totp(std::vector<uint8_t> secret,
           size_t digits,
           uint64_t skew,
           uint64_t step,
           std::string issuer,
           std::string account_name)
    : secret_(std::move(secret)),
      digits_(digits),
      skew_(skew),
      step_(step),
      issuer_(std::move(issuer)),
      account_name_(std::move(account_name)) {
    if (secret_.empty()) {
        throw std::invalid_argument("TOTP secret must not be empty");
    }
    if (digits_ < 6 || digits_ > 8) {
        throw std::invalid_argument("TOTP digits must be in [6, 8]");
    }
    if (step_ == 0) {
        throw std::invalid_argument("TOTP step must be > 0");
    }
}

std::string Totp::generate_at(uint64_t unix_seconds) const {
    const uint64_t counter = unix_seconds / step_;
    uint8_t msg[8];
    for (int i = 7; i >= 0; --i) {
        msg[i] = static_cast<uint8_t>(counter >> ((7 - i) * 8));
    }
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_len = 0;
    if (!HMAC(EVP_sha1(), secret_.data(), static_cast<int>(secret_.size()),
              msg, sizeof(msg), digest, &digest_len) ||
        digest_len < 20) {
        throw std::runtime_error("HMAC-SHA1 failed in TOTP");
    }
    const size_t offset = digest[digest_len - 1] & 0x0F;
    const uint32_t bin_code =
        ((static_cast<uint32_t>(digest[offset]) & 0x7F) << 24) |
        ((static_cast<uint32_t>(digest[offset + 1]) & 0xFF) << 16) |
        ((static_cast<uint32_t>(digest[offset + 2]) & 0xFF) << 8) |
        (static_cast<uint32_t>(digest[offset + 3]) & 0xFF);

    uint32_t mod = 1;
    for (size_t i = 0; i < digits_; ++i) mod *= 10;
    const uint32_t code = bin_code % mod;

    std::ostringstream oss;
    oss << std::setw(static_cast<int>(digits_)) << std::setfill('0') << code;
    return oss.str();
}

std::string Totp::generate_current() const {
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return generate_at(now > 0 ? static_cast<uint64_t>(now) : 0);
}

bool Totp::check_at(const std::string& token, uint64_t unix_seconds) const {
    if (token.size() != digits_) return false;
    const uint64_t base_step = unix_seconds / step_;
    for (int64_t delta = -static_cast<int64_t>(skew_); delta <= static_cast<int64_t>(skew_); ++delta) {
        if (delta < 0 && static_cast<uint64_t>(-delta) > base_step) continue;
        const uint64_t candidate_time =
            static_cast<uint64_t>(static_cast<int64_t>(base_step) + delta) * step_;
        const std::string expected = generate_at(candidate_time);
        // Constant-time comparison
        unsigned char diff = 0;
        for (size_t i = 0; i < digits_; ++i) {
            diff |= static_cast<unsigned char>(expected[i] ^ token[i]);
        }
        if (diff == 0) return true;
    }
    return false;
}

bool Totp::check_current(const std::string& token) const {
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return check_at(token, now > 0 ? static_cast<uint64_t>(now) : 0);
}

std::string Totp::secret_base32() const { return base32_encode(secret_); }

std::string Totp::get_url() const {
    const std::string label = issuer_.empty()
        ? url_encode(account_name_)
        : url_encode(issuer_) + ":" + url_encode(account_name_);
    std::ostringstream oss;
    oss << "otpauth://totp/" << label
        << "?secret=" << secret_base32()
        << "&digits=" << digits_
        << "&algorithm=SHA1"
        << "&period=" << step_;
    if (!issuer_.empty()) {
        oss << "&issuer=" << url_encode(issuer_);
    }
    return oss.str();
}

Totp TOTPInfo::new_totp() const {
    return Totp(secret, digits, 1, 30, std::string(kIssuer) + " " + kTagLogin, name);
}

TOTPInfo TOTPInfo::gen_totp_info(const std::string& name, size_t digits) {
    TOTPInfo info;
    info.name = name;
    info.digits = digits;
    info.created_at = hbb_common::get_time();
    info.secret.resize(20);
    if (RAND_bytes(info.secret.data(), static_cast<int>(info.secret.size())) != 1) {
        throw std::runtime_error("RAND_bytes failed generating TOTP secret");
    }
    return info;
}

std::string TOTPInfo::into_string() const {
    const auto enc_secret = hbb_common::password_security::encrypt_vec_or_original(secret, "00", 1024);
    hbb_common::json::Array arr;
    arr.reserve(enc_secret.size());
    for (uint8_t b : enc_secret) arr.emplace_back(static_cast<uint64_t>(b));
    hbb_common::json::Object obj{
        {"name", name},
        {"secret", std::move(arr)},
        {"digits", static_cast<uint64_t>(digits)},
        {"created_at", created_at},
    };
    return hbb_common::json::dump(hbb_common::json::Value(std::move(obj)));
}

Totp TOTPInfo::from_str(const std::string& data) {
    const auto val = hbb_common::json::parse(data);
    const auto* obj = val.as_object();
    if (!obj) throw std::runtime_error("invalid TOTPInfo JSON");
    TOTPInfo info;
    for (const auto& m : *obj) {
        if (m.key == "name" && m.value.as_string()) info.name = *m.value.as_string();
        else if (m.key == "digits" && m.value.as_u64()) info.digits = static_cast<size_t>(*m.value.as_u64());
        else if (m.key == "created_at" && m.value.as_i64()) info.created_at = *m.value.as_i64();
        else if (m.key == "secret" && m.value.as_array()) {
            for (const auto& b : *m.value.as_array()) {
                auto u = b.as_u64();
                if (!u || *u > 255) throw std::runtime_error("invalid byte in TOTP secret");
                info.secret.push_back(static_cast<uint8_t>(*u));
            }
        }
    }
    const auto [decrypted, success, _] =
        hbb_common::password_security::decrypt_vec_or_original(info.secret, "00");
    if (!success) {
        throw std::runtime_error("decrypt_vec_or_original 2fa secret failed");
    }
    info.secret = decrypted;
    return info.new_totp();
}

std::string generate2fa(const std::string& account_id) {
    try {
        const std::string id = account_id.empty() ? hbb_common::Config::get_id() : account_id;
        auto info = TOTPInfo::gen_totp_info(id, 6);
        auto totp = info.new_totp();
        std::string url = totp.get_url();
        std::lock_guard<std::mutex> lk(g_2fa_mu);
        g_current_2fa.emplace(std::move(info), std::move(totp));
        return url;
    } catch (...) {
        return {};
    }
}

bool verify2fa(const std::string& code) {
    std::lock_guard<std::mutex> lk(g_2fa_mu);
    if (!g_current_2fa.has_value()) return false;
    const auto& [info, totp] = *g_current_2fa;
    if (!totp.check_current(code)) return false;
    try {
        hbb_common::Config2::set_option("2fa", info.into_string());
        return true;
    } catch (...) {
        return false;
    }
}

std::optional<Totp> get_2fa(const std::optional<std::string>& raw) {
    const std::string data = raw.has_value() ? *raw : hbb_common::Config2::get_option("2fa");
    if (data.empty()) return std::nullopt;
    try {
        return TOTPInfo::from_str(data);
    } catch (...) {
        return std::nullopt;
    }
}

std::string TelegramBot::debug_string() const {
    return "TelegramBot { token_str: \"[redacted]\", token: \"[redacted]\", chat_id: \"" +
           chat_id + "\" }";
}

std::string TelegramBot::into_string() const {
    std::vector<uint8_t> raw(token_str.begin(), token_str.end());
    const auto enc = hbb_common::password_security::encrypt_vec_or_original(raw, "00", 1024);
    hbb_common::json::Array arr;
    arr.reserve(enc.size());
    for (uint8_t b : enc) arr.emplace_back(static_cast<uint64_t>(b));
    hbb_common::json::Object obj{
        {"token", std::move(arr)},
        {"chat_id", chat_id},
    };
    return hbb_common::json::dump(hbb_common::json::Value(std::move(obj)));
}

void TelegramBot::save() const {
    hbb_common::Config2::set_option("bot", into_string());
}

std::optional<TelegramBot> TelegramBot::get() {
    const std::string data = hbb_common::Config2::get_option("bot");
    if (data.empty()) return std::nullopt;
    const auto val = hbb_common::json::parse(data);
    const auto* obj = val.as_object();
    if (!obj) throw std::runtime_error("invalid TelegramBot JSON");
    TelegramBot bot;
    for (const auto& m : *obj) {
        if (m.key == "chat_id" && m.value.as_string()) bot.chat_id = *m.value.as_string();
        else if (m.key == "token" && m.value.as_array()) {
            for (const auto& b : *m.value.as_array()) {
                auto u = b.as_u64();
                if (!u || *u > 255) throw std::runtime_error("invalid byte in TelegramBot token");
                bot.token.push_back(static_cast<uint8_t>(*u));
            }
        }
    }
    const auto [decrypted, success, _] =
        hbb_common::password_security::decrypt_vec_or_original(bot.token, "00");
    if (!success) {
        throw std::runtime_error("decrypt_vec_or_original telegram bot token failed");
    }
    bot.token_str.assign(decrypted.begin(), decrypted.end());
    return bot;
}

std::string post_telegram(const std::string& url, const std::string& body) {
    CURL* curl = curl_easy_init();
    if (!curl) throw std::runtime_error("curl_easy_init failed");

    std::string response;
    char errbuf[CURL_ERROR_SIZE] = {0};
    struct curl_slist* headers = curl_slist_append(nullptr, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 12L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    // Strict TLS verification: never fall back to accepting invalid certs.
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);

    const CURLcode rc = curl_easy_perform(curl);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        std::string err = errbuf[0] ? std::string(errbuf) : std::string(curl_easy_strerror(rc));
        throw std::runtime_error("Telegram request failed: " + sanitize_error_without_url(err, url));
    }
    return response;
}

void send_2fa_code_to_telegram(const std::string& text, const TelegramBot& bot) {
    const std::string url = "https://api.telegram.org/bot" + bot.token_str + "/sendMessage";
    hbb_common::json::Object obj{
        {"chat_id", bot.chat_id},
        {"text", text},
    };
    (void)post_telegram(url, hbb_common::json::dump(hbb_common::json::Value(std::move(obj))));
}

std::optional<std::string> get_chatid_telegram(const std::string& bot_token) {
    const std::string url = "https://api.telegram.org/bot" + bot_token + "/getUpdates";
    const std::string resp = post_telegram(url, "");
    const auto val = hbb_common::json::parse(resp);
    const auto* root = val.as_object();
    if (!root) return std::nullopt;

    std::optional<int64_t> error_code;
    std::string description = "Unknown error occurred";
    const hbb_common::json::Array* result_arr = nullptr;
    for (const auto& m : *root) {
        if (m.key == "error_code") error_code = m.value.as_i64();
        else if (m.key == "description" && m.value.as_string()) description = *m.value.as_string();
        else if (m.key == "result") result_arr = m.value.as_array();
    }
    if (error_code.has_value()) {
        throw std::runtime_error("Telegram API error: " + description +
                                 " (error_code: " + std::to_string(*error_code) + ")");
    }
    if (!result_arr || result_arr->empty()) return std::nullopt;

    const auto* first_obj = (*result_arr)[0].as_object();
    if (!first_obj) return std::nullopt;
    const hbb_common::json::Object* msg_obj = nullptr;
    for (const auto& m : *first_obj) {
        if (m.key == "message") msg_obj = m.value.as_object();
    }
    if (!msg_obj) return std::nullopt;
    const hbb_common::json::Object* chat_obj = nullptr;
    for (const auto& m : *msg_obj) {
        if (m.key == "chat") chat_obj = m.value.as_object();
    }
    if (!chat_obj) return std::nullopt;

    std::optional<std::string> chat_id;
    for (const auto& m : *chat_obj) {
        if (m.key == "id") {
            if (auto i = m.value.as_i64()) chat_id = std::to_string(*i);
            else if (auto* s = m.value.as_string()) chat_id = *s;
        }
    }
    if (chat_id.has_value()) {
        TelegramBot bot;
        bot.token_str = bot_token;
        bot.chat_id = *chat_id;
        bot.save();
    }
    return chat_id;
}

}  // namespace rustdesk::auth_2fa
