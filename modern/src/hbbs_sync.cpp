// SPDX-License-Identifier: AGPL-3.0-only
// hbbs_sync.cpp — C++20 implementation of modern src/hbbs_http/sync.rs
// (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/hbbs_sync.hpp>

#include <hbb_common/config.hpp>
#include <hbb_common/json.hpp>
#include <hbb_common/lib.hpp>
#include <rustdesk/hbbs_http.hpp>

#include <openssl/sha.h>

#include <algorithm>
#include <set>

namespace rustdesk::hbbs_sync {

namespace {

std::string replace_tail(const std::string& url, const std::string& from, const std::string& to) {
    const auto pos = url.rfind(from);
    if (pos == std::string::npos) return url;
    std::string out = url;
    out.replace(pos, from.size(), to);
    return out;
}

}  // namespace

std::string SysinfoPayload::to_json() const {
    hbb_common::json::Object obj;
    obj["id"] = hbb_common::json::Value(id);
    obj["uuid"] = hbb_common::json::Value(uuid_b64);
    obj["version"] = hbb_common::json::Value(version);
    obj["hostname"] = hbb_common::json::Value(hostname);
    obj["username"] = hbb_common::json::Value(username);
    obj["os"] = hbb_common::json::Value(os);
    obj["cpu"] = hbb_common::json::Value(cpu);
    obj["memory"] = hbb_common::json::Value(memory);
    for (const auto& [k, v] : presets) {
        if (!v.empty()) obj[k] = hbb_common::json::Value(v);
    }
    return hbb_common::json::dump(hbb_common::json::Value(std::move(obj)));
}

std::chrono::seconds idle_heartbeat_interval() {
    const std::string raw =
        hbb_common::Config::get_option("api-idle-heartbeat-interval-seconds");
    uint64_t secs = kMinIdleHeartbeatSecs;
    try {
        if (!raw.empty()) secs = std::stoull(raw);
    } catch (...) {
        secs = kMinIdleHeartbeatSecs;
    }
    return std::chrono::seconds(
        std::clamp(secs, kMinIdleHeartbeatSecs, kMaxIdleHeartbeatSecs));
}

bool idle_heartbeat_due(
    const std::string& url,
    const std::optional<std::pair<std::string, std::chrono::steady_clock::time_point>>& last_sent,
    std::chrono::seconds interval, std::chrono::steady_clock::time_point now) {
    if (!last_sent.has_value()) return true;
    if (last_sent->first != url) return true;
    if (now < last_sent->second) return true;
    return (now - last_sent->second) >= interval;
}

std::string compute_sysinfo_digest(const std::string& url, const std::string& sysinfo_json) {
    SHA256_CTX ctx{};
    SHA256_Init(&ctx);
    SHA256_Update(&ctx, url.data(), url.size());
    SHA256_Update(&ctx, sysinfo_json.data(), sysinfo_json.size());
    uint8_t digest[SHA256_DIGEST_LENGTH]{};
    SHA256_Final(digest, &ctx);
    return hbb_common::base64_encode(digest, sizeof(digest));
}

std::optional<HeartbeatResponse> parse_heartbeat_response(const std::string& raw_json) {
    if (raw_json.empty()) return std::nullopt;
    try {
        const auto v = hbb_common::json::parse(raw_json);
        if (!v.is_object()) return std::nullopt;
        const auto& obj = v.as_object();
        HeartbeatResponse out;

        if (obj.find("sysinfo") != obj.end()) {
            out.force_sysinfo_upload = true;
        }
        if (auto it = obj.find("disconnect"); it != obj.end() && it->second.is_array()) {
            for (const auto& elem : it->second.as_array()) {
                if (elem.is_number()) {
                    out.disconnect_conn_ids.push_back(static_cast<int32_t>(elem.as_i64()));
                }
            }
        }
        if (auto it = obj.find("strategy"); it != obj.end() && it->second.is_object()) {
            StrategyOptions st;
            const auto& so = it->second.as_object();
            if (auto co = so.find("config_options"); co != so.end() && co->second.is_object()) {
                for (const auto& [k, val] : co->second.as_object()) {
                    if (val.is_string()) st.config_options[k] = val.as_string();
                }
            }
            if (auto ex = so.find("extra"); ex != so.end() && ex->second.is_object()) {
                for (const auto& [k, val] : ex->second.as_object()) {
                    if (val.is_string()) st.extra[k] = val.as_string();
                }
            }
            out.strategy = std::move(st);
        }
        if (auto it = obj.find("modified_at"); it != obj.end() && it->second.is_number()) {
            out.modified_at = it->second.as_i64();
        }
        return out;
    } catch (...) {
        return std::nullopt;
    }
}

size_t apply_strategy_options(const StrategyOptions& strategy, bool allow_auth_override) {
    static const std::set<std::string> kProtectedAuthKeys = {
        "password",
        "temporary-password",
        "approve-mode",
        "verification-method",
    };
    size_t applied = 0;
    for (const auto& [k, v] : strategy.config_options) {
        if (!allow_auth_override && kProtectedAuthKeys.count(k) > 0) continue;
        hbb_common::Config::set_option(k, v);
        ++applied;
    }
    return applied;
}

HbbsSyncEngine::HbbsSyncEngine(std::string heartbeat_url) : url_(std::move(heartbeat_url)) {}

void HbbsSyncEngine::set_heartbeat_url(std::string url) {
    if (url_ != url) {
        url_ = std::move(url);
        info_uploaded_ = false;
        is_pro_ = false;
    }
}

SyncTickResult HbbsSyncEngine::tick(const SysinfoPayload& sysinfo,
                                    const std::vector<int32_t>& active_conn_ids,
                                    std::chrono::steady_clock::time_point now) {
    SyncTickResult res;
    if (url_.empty()) {
        is_pro_ = false;
        return res;
    }

    if (info_uploaded_ && (url_ != uploaded_url_ || sysinfo.id != uploaded_id_)) {
        info_uploaded_ = false;
        is_pro_ = false;
    }

    const std::string sysinfo_json = sysinfo.to_json();
    const std::string digest = compute_sysinfo_digest(url_, sysinfo_json);

    const bool retry_ready =
        !last_upload_attempt_.has_value() ||
        (now - *last_upload_attempt_) >= std::chrono::seconds(kUploadSysinfoTimeoutSecs);
    const bool need_upload =
        (!info_uploaded_ || uploaded_username_ != sysinfo.username ||
         digest != last_sysinfo_hash_) &&
        retry_ready;

    hbbs_http::HttpOptions http_opts;
    http_opts.timeout_ms = 5000;
    const std::map<std::string, std::string> headers = {
        {"Content-Type", "application/json"},
    };

    if (need_upload) {
        const std::string sysinfo_url = replace_tail(url_, "heartbeat", "sysinfo");
        const auto hresp = hbbs_http::request("POST", sysinfo_url, sysinfo_json, headers, http_opts);
        if (hresp.is_success() && hresp.body == "SYSINFO_UPDATED") {
            info_uploaded_ = true;
            is_pro_ = true;
            uploaded_url_ = url_;
            uploaded_id_ = sysinfo.id;
            uploaded_username_ = sysinfo.username;
            last_sysinfo_hash_ = digest;
            last_upload_attempt_.reset();
            res.sysinfo_uploaded = true;
        } else if (hresp.is_success() && hresp.body == "ID_NOT_FOUND") {
            last_upload_attempt_.reset();
        } else {
            last_upload_attempt_ = now;
            if (!hresp.error.empty()) res.error = hresp.error;
        }
    }

    const auto idle_iv = idle_heartbeat_interval();
    if (active_conn_ids.empty() && !idle_heartbeat_due(url_, last_heartbeat_, idle_iv, now)) {
        res.is_pro = is_pro_;
        return res;
    }

    last_heartbeat_ = std::make_pair(url_, now);

    hbb_common::json::Object hb;
    hb["id"] = hbb_common::json::Value(sysinfo.id);
    hb["uuid"] = hbb_common::json::Value(sysinfo.uuid_b64);
    hb["ver"] = hbb_common::json::Value(
        static_cast<int64_t>(hbb_common::get_version_number(sysinfo.version)));
    hb["modified_at"] = hbb_common::json::Value(modified_at_);
    if (!active_conn_ids.empty()) {
        hbb_common::json::Array conns;
        for (int32_t c : active_conn_ids) conns.emplace_back(static_cast<int64_t>(c));
        hb["conns"] = hbb_common::json::Value(std::move(conns));
    }

    const auto hresp = hbbs_http::request(
        "POST", url_, hbb_common::json::dump(hbb_common::json::Value(std::move(hb))), headers,
        http_opts);
    res.heartbeat_sent = true;
    if (!hresp.is_success()) {
        res.error = hresp.error.empty() ? ("HTTP " + std::to_string(hresp.status)) : hresp.error;
        res.is_pro = is_pro_;
        return res;
    }

    if (const auto parsed = parse_heartbeat_response(hresp.body)) {
        if (parsed->force_sysinfo_upload) {
            info_uploaded_ = false;
            last_sysinfo_hash_.clear();
        }
        res.disconnect_conn_ids = parsed->disconnect_conn_ids;
        if (parsed->strategy.has_value()) {
            res.strategy_options_applied = apply_strategy_options(*parsed->strategy, false);
        }
        if (parsed->modified_at.has_value() && *parsed->modified_at != modified_at_) {
            modified_at_ = *parsed->modified_at;
            hbb_common::LocalConfig::set_option("strategy_timestamp",
                                                std::to_string(modified_at_));
        }
    }
    res.is_pro = is_pro_;
    return res;
}

}  // namespace rustdesk::hbbs_sync
