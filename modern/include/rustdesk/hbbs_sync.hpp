// SPDX-License-Identifier: AGPL-3.0-only
// hbbs_sync.hpp — C++20 translation of modern src/hbbs_http/sync.rs
// (rustdesk@8cf2266, v1.5.5).
//
// HBBS Pro API heartbeat, SHA-256 deduplicated sysinfo upload, centralized
// StrategyOptions policy sync, remote forced-disconnect signaling, and
// modified_at watermark management.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::hbbs_sync {

inline constexpr uint64_t kMinIdleHeartbeatSecs = 15;
inline constexpr uint64_t kMaxIdleHeartbeatSecs = 300;
inline constexpr uint64_t kUploadSysinfoTimeoutSecs = 120;

struct StrategyOptions {
    std::map<std::string, std::string> config_options;
    std::map<std::string, std::string> extra;
};

struct HeartbeatResponse {
    bool force_sysinfo_upload = false;
    std::vector<int32_t> disconnect_conn_ids;
    std::optional<StrategyOptions> strategy;
    std::optional<int64_t> modified_at;
};

struct SysinfoPayload {
    std::string id;
    std::string uuid_b64;
    std::string version = "1.5.5";
    std::string hostname;
    std::string username;
    std::string os;
    std::string cpu;
    std::string memory;
    std::map<std::string, std::string> presets;

    std::string to_json() const;
};

// Reads & clamps `api-idle-heartbeat-interval-seconds` to [15s, 300s].
std::chrono::seconds idle_heartbeat_interval();

// Checks whether an idle heartbeat is due for `url`.
bool idle_heartbeat_due(const std::string& url,
                        const std::optional<std::pair<std::string, std::chrono::steady_clock::time_point>>& last_sent,
                        std::chrono::seconds interval,
                        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

// Computes base64(SHA-256(url || sysinfo_json)) for upload deduplication.
std::string compute_sysinfo_digest(const std::string& url, const std::string& sysinfo_json);

// Parses HBBS `/api/heartbeat` JSON response body.
std::optional<HeartbeatResponse> parse_heartbeat_response(const std::string& raw_json);

// Applies strategy config_options to Config (skipping protected auth keys if `allow_auth_override=false`).
size_t apply_strategy_options(const StrategyOptions& strategy, bool allow_auth_override = false);

struct SyncTickResult {
    bool sysinfo_uploaded = false;
    bool heartbeat_sent = false;
    bool is_pro = false;
    size_t strategy_options_applied = 0;
    std::vector<int32_t> disconnect_conn_ids;
    std::string error;
};

class HbbsSyncEngine {
public:
    explicit HbbsSyncEngine(std::string heartbeat_url = {});

    void set_heartbeat_url(std::string url);
    std::string heartbeat_url() const { return url_; }

    // Runs one synchronous sysinfo + heartbeat tick against the configured HBBS API server.
    SyncTickResult tick(const SysinfoPayload& sysinfo, const std::vector<int32_t>& active_conn_ids,
                        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    bool is_pro() const { return is_pro_; }
    int64_t strategy_timestamp() const { return modified_at_; }
    const std::string& last_sysinfo_hash() const { return last_sysinfo_hash_; }

private:
    std::string url_;
    bool info_uploaded_ = false;
    bool is_pro_ = false;
    std::string uploaded_url_;
    std::string uploaded_id_;
    std::string uploaded_username_;
    std::string last_sysinfo_hash_;
    std::optional<std::chrono::steady_clock::time_point> last_upload_attempt_;
    std::optional<std::pair<std::string, std::chrono::steady_clock::time_point>> last_heartbeat_;
    int64_t modified_at_ = 0;
};

}  // namespace rustdesk::hbbs_sync
