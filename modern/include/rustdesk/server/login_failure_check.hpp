// SPDX-License-Identifier: AGPL-3.0-only
// login_failure_check.hpp — C++20 translation of modern
// src/server/login_failure_check.rs (rustdesk@8cf2266, v1.5.5).
// Brute-force login protection: per-IP / per-peer failure windowing, short &
// long ban durations, and automatic reset on successful login.
#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

namespace rustdesk::server {

struct LoginCheckPolicy {
    uint32_t max_short_failures = 6;       // trigger short ban after 6 consecutive fails
    uint32_t max_long_failures = 18;       // trigger long ban after 18 fails
    uint64_t short_ban_secs = 60;          // 1 minute cooldown
    uint64_t long_ban_secs = 3600;         // 1 hour ban
    uint64_t failure_window_secs = 600;    // reset window after 10 minutes of quiet
};

struct LoginCheckVerdict {
    bool allowed = true;
    uint32_t failure_count = 0;
    uint64_t retry_after_secs = 0;
    std::string reason;
};

class LoginFailureChecker {
public:
    explicit LoginFailureChecker(LoginCheckPolicy policy = {});

    // Checks whether `key` (typically peer IP address) is currently allowed to attempt login.
    LoginCheckVerdict check(const std::string& key,
                            std::chrono::steady_clock::time_point now =
                                std::chrono::steady_clock::now()) const;

    // Records a failed login attempt for `key` and returns the updated verdict.
    LoginCheckVerdict record_failure(const std::string& key,
                                     std::chrono::steady_clock::time_point now =
                                         std::chrono::steady_clock::now());

    // Clears failure history for `key` after a successful login.
    void record_success(const std::string& key);

    void clear_all();

private:
    struct Record {
        uint32_t consecutive_failures = 0;
        std::chrono::steady_clock::time_point last_failure{};
        std::chrono::steady_clock::time_point banned_until{};
        bool has_ban = false;
    };

    LoginCheckPolicy policy_;
    mutable std::mutex mu_;
    std::unordered_map<std::string, Record> records_;
};

}  // namespace rustdesk::server
