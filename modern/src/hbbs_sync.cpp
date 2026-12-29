// SPDX-License-Identifier: AGPL-3.0-only
// hbbs_sync.cpp — C++20 implementation of modern src/hbbs_http/sync.rs
// (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/hbbs_sync.hpp>

#include <hbb_common/config.hpp>
#include <hbb_common/config_ext.hpp>
#include <hbb_common/json.hpp>
#include <hbb_common/lib.hpp>
#include <rustdesk/hbbs_http.hpp>

#include <openssl/evp.h>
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

std::string b64_encode(const uint8_t* data, size_t len) {
    if (!data || len == 0) return {};
    std::string out(((len + 2) / 3) * 4, '\0');
    const int n = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()), data,
                                  static_cast<int>(len));
    if (n > 0) out.resize(static_cast<size_t>(n));
    else out.clear();
    return out;
}

const hbb_common::json::Value* find_member(const hbb_common::json::Object& obj,
                                           const std::string& key) {
    for (const auto& m : obj) {
        if (m.key == key) return &m.value;
    }
    return nullptr;
}

}  // namespace

std::string SysinfoPayload::to_json() const {
    using namespace hbb_common::json;
    Object obj;
    obj.push_back(Member{"id", Value(id)});
    obj.push_back(Member{"uuid", Value(uuid_b64)});
    obj.push_back(Member{"version", Value(version)});
    obj.push_back(Member{"hostname", Value(hostname)});
    obj.push_back(Member{"username", Value(username)});
    obj.push_back(Member{"os", Value(os)});
    obj.push_back(Member{"cpu", Value(cpu)});
    obj.push_back(Member{"memory", Value(memory)});
    for (const auto& [k, v] : presets) {
        if (!v.empty()) obj.push_back(Member{k, Value(v)});
    }
    return dump(Value(std::move(obj)));
}

std::chrono::seconds idle_heartbeat_interval() {
    const std::string raw =
        hbb_common::Config2::get_option("api-idle-heartbeat-interval-seconds");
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
    return b64_encode(digest, sizeof(digest));
}

std::optional<HeartbeatResponse> parse_heartbeat_response(const std::string& raw_json) {
    if (raw_json.empty()) return std::nullopt;
    try {
        const auto v = hbb_common::json::parse(raw_json);
        const auto* obj = v.as_object();
        if (!obj) return std::nullopt;
        HeartbeatResponse out;

        if (find_member(*obj, "sysinfo") != nullptr) {
            out.force_sysinfo_upload = true;
        }
        if (const auto* disc = find_member(*obj, "disconnect")) {
            if (const auto* arr = disc->as_array()) {
                for (const auto& elem : *arr) {
                    if (const auto n = elem.as_i64()) {
                        out.disconnect_conn_ids.push_back(static_cast<int32_t>(*n));
                    }
                }
            }
        }
        if (const auto* strat = find_member(*obj, "strategy")) {
            if (const auto* so = strat->as_object()) {
                StrategyOptions st;
                if (const auto* co = find_member(*so, "config_options")) {
                    if (const auto* coo = co->as_object()) {
                        for (const auto& m : *coo) {
                            if (const auto* s = m.value.as_string()) {
                                st.config_options[m.key] = *s;
                            }
                        }
                    }
                }
                if (const auto* ex = find_member(*so, "extra")) {
                    if (const auto* exo = ex->as_object()) {
                        for (const auto& m : *exo) {
                            if (const auto* s = m.value.as_string()) {
                                st.extra[m.key] = *s;
                            }
                        }
                    }
                }
                out.strategy = std::move(st);
            }
        }
        if (const auto* ma = find_member(*obj, "modified_at")) {
            if (const auto n = ma->as_i64()) out.modified_at = *n;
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
        hbb_common::Config2::set_option(k, v);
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

    hbbs_http::HttpClientOptions http_opts;
    http_opts.timeout_secs = 5;
    const std::map<std::string, std::string> headers = {
        {"Content-Type", "application/json"},
    };

    if (need_upload) {
        const std::string sysinfo_url = replace_tail(url_, "heartbeat", "sysinfo");
        try {
            const auto hresp =
                hbbs_http::request("POST", sysinfo_url, sysinfo_json, headers, http_opts);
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
                res.error = "HTTP " + std::to_string(hresp.status);
            }
        } catch (const std::exception& e) {
            last_upload_attempt_ = now;
            res.error = e.what();
        }
    }

    const auto idle_iv = idle_heartbeat_interval();
    if (active_conn_ids.empty() && !idle_heartbeat_due(url_, last_heartbeat_, idle_iv, now)) {
        res.is_pro = is_pro_;
        return res;
    }

    last_heartbeat_ = std::make_pair(url_, now);

    using namespace hbb_common::json;
    Object hb;
    hb.push_back(Member{"id", Value(sysinfo.id)});
    hb.push_back(Member{"uuid", Value(sysinfo.uuid_b64)});
    hb.push_back(Member{"ver", Value(static_cast<int64_t>(
                                   hbb_common::get_version_number(sysinfo.version)))});
    hb.push_back(Member{"modified_at", Value(modified_at_)});
    if (!active_conn_ids.empty()) {
        Array conns;
        for (int32_t c : active_conn_ids) conns.emplace_back(static_cast<int64_t>(c));
        hb.push_back(Member{"conns", Value(std::move(conns))});
    }

    hbbs_http::HttpResponse hresp;
    try {
        hresp = hbbs_http::request("POST", url_, dump(Value(std::move(hb))), headers, http_opts);
    } catch (const std::exception& e) {
        res.heartbeat_sent = true;
        res.error = e.what();
        res.is_pro = is_pro_;
        return res;
    }
    res.heartbeat_sent = true;
    if (!hresp.is_success()) {
        res.error = "HTTP " + std::to_string(hresp.status);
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
