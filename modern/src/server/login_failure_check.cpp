// SPDX-License-Identifier: AGPL-3.0-only
// login_failure_check.cpp — C++20 implementation of modern
// src/server/login_failure_check.rs (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/server/login_failure_check.hpp>

namespace rustdesk::server {

LoginFailureChecker::LoginFailureChecker(LoginCheckPolicy policy) : policy_(policy) {}

LoginCheckVerdict LoginFailureChecker::check(const std::string& key,
                                             std::chrono::steady_clock::time_point now) const {
    std::lock_guard<std::mutex> lk(mu_);
    LoginCheckVerdict v;
    auto it = records_.find(key);
    if (it == records_.end()) return v;

    const auto& rec = it->second;
    if (rec.has_ban && now < rec.banned_until) {
        const auto rem =
            std::chrono::duration_cast<std::chrono::seconds>(rec.banned_until - now).count();
        v.allowed = false;
        v.failure_count = rec.consecutive_failures;
        v.retry_after_secs = static_cast<uint64_t>(rem > 0 ? rem : 1);
        v.reason = "Too many failed login attempts, retry after " +
                   std::to_string(v.retry_after_secs) + "s";
        return v;
    }
    v.failure_count = rec.consecutive_failures;
    return v;
}

LoginCheckVerdict LoginFailureChecker::record_failure(const std::string& key,
                                                      std::chrono::steady_clock::time_point now) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& rec = records_[key];
    if (rec.consecutive_failures > 0 &&
        static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::seconds>(now - rec.last_failure).count()) >
            policy_.failure_window_secs &&
        (!rec.has_ban || now >= rec.banned_until)) {
        rec.consecutive_failures = 0;
        rec.has_ban = false;
    }
    ++rec.consecutive_failures;
    rec.last_failure = now;

    LoginCheckVerdict v;
    v.failure_count = rec.consecutive_failures;
    if (rec.consecutive_failures >= policy_.max_long_failures) {
        rec.has_ban = true;
        rec.banned_until = now + std::chrono::seconds(policy_.long_ban_secs);
        v.allowed = false;
        v.retry_after_secs = policy_.long_ban_secs;
        v.reason = "Too many failed login attempts (long cooldown)";
    } else if (rec.consecutive_failures >= policy_.max_short_failures &&
               (rec.consecutive_failures % policy_.max_short_failures) == 0) {
        rec.has_ban = true;
        rec.banned_until = now + std::chrono::seconds(policy_.short_ban_secs);
        v.allowed = false;
        v.retry_after_secs = policy_.short_ban_secs;
        v.reason = "Too many failed login attempts (short cooldown)";
    }
    return v;
}

void LoginFailureChecker::record_success(const std::string& key) {
    std::lock_guard<std::mutex> lk(mu_);
    records_.erase(key);
}

void LoginFailureChecker::clear_all() {
    std::lock_guard<std::mutex> lk(mu_);
    records_.clear();
}

}  // namespace rustdesk::server
