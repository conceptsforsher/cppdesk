// SPDX-License-Identifier: AGPL-3.0-only
// hbbs_http.hpp — translation of modern src/hbbs_http/ (http_client, account, sync, downloader, record_upload; commit 8cf2266).
#pragma once

#include <hbb_common/config.hpp>
#include <hbb_common/json.hpp>
#include <hbb_common/tls.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk::hbbs_http {

struct HttpResponse {
    long status = 0;
    std::string body;
    std::map<std::string, std::string> headers;

    bool is_success() const { return status >= 200 && status < 300; }
};

struct HttpClientOptions {
    hbb_common::TlsType tls_type = hbb_common::TlsType::Rustls;
    bool danger_accept_invalid_cert = false;
    bool strict_https = false;
    long timeout_secs = 30;
    std::optional<hbb_common::Socks5Server> proxy;
};

// Selects the effective TLS URL (proxy URL when plain HTTP goes through https:// proxy).
std::string get_url_for_tls(const std::string& url,
                            const std::optional<hbb_common::Socks5Server>& proxy_conf);

// Synchronous HTTP/HTTPS request over libcurl with proxy and TLS options.
HttpResponse request(const std::string& method,
                     const std::string& url,
                     const std::string& body = {},
                     const std::map<std::string, std::string>& headers = {},
                     const HttpClientOptions& opts = {});

// Strict HTTPS request (rejects non-https schemes and enforces peer/host cert verification).
HttpResponse request_strict_https(const std::string& method,
                                  const std::string& url,
                                  const std::string& body = {},
                                  const std::map<std::string, std::string>& headers = {},
                                  long timeout_secs = 30);

// Auto-probing request respecting hbb_common TLS cache.
HttpResponse request_with_url(const std::string& method,
                              const std::string& url,
                              const std::string& body = {},
                              const std::map<std::string, std::string>& headers = {},
                              long timeout_secs = 30);

// --- Account / OIDC types (account.rs parity) -------------------------------

enum class UserStatus : int64_t {
    Disabled = 0,
    Normal = 1,
    Unverified = -1,
};

struct LoginDeviceInfo {
    std::string os;
    std::string type;
    std::string name;
};

struct UserSettings {
    bool email_verification = false;
    bool email_alarm_notification = false;
};

struct UserPayload {
    std::string name;
    std::optional<std::string> display_name;
    std::optional<std::string> avatar;
    std::optional<std::string> email;
    std::optional<std::string> note;
    UserStatus status = UserStatus::Normal;
    UserSettings settings;
    bool is_admin = false;
    std::optional<std::string> third_auth_type;
};

struct AuthBody {
    std::string access_token;
    std::string type;
    std::string tfa_type;
    std::string secret;
    UserPayload user;

    static AuthBody from_json(const hbb_common::json::Value& val);
};

struct OidcAuthResult {
    std::string state_msg;
    std::string failed_msg;
    std::optional<std::string> url;
    std::optional<AuthBody> auth_body;
};

// Validates that an OIDC redirect URL uses only http:// or https:// (never file:/UNC).
bool is_safe_oidc_redirect_url(const std::string& url);

class OidcSession {
public:
    static void start_auth(const std::string& api_server,
                           const std::string& op,
                           const std::string& id,
                           const std::string& uuid,
                           bool remember_me);
    static void cancel();
    static OidcAuthResult get_result();
};

// --- Sync & StrategyOptions (sync.rs parity) --------------------------------

struct StrategyOptions {
    std::unordered_map<std::string, std::string> config_options;
    std::unordered_map<std::string, std::string> extra;

    std::string to_json() const;
    static StrategyOptions from_json(const std::string& json);
};

std::chrono::seconds idle_heartbeat_interval();
bool idle_heartbeat_due(
    const std::string& url,
    const std::optional<std::pair<std::string, std::chrono::steady_clock::time_point>>& last_sent);

// --- Managed HTTPS Downloader (downloader.rs parity) ------------------------

struct DownloadOptions {
    uint64_t expected_size = 0;
    std::string artifact_sha256;
    bool allow_http_for_test = false;
};

struct DownloadData {
    std::vector<uint8_t> data;
    std::optional<std::filesystem::path> path;
    std::optional<uint64_t> total_size;
    uint64_t downloaded_size = 0;
    bool finished = false;
    std::optional<std::string> error;
};

class DownloadManager {
public:
    static std::string download_file(const std::string& url,
                                     const std::optional<std::filesystem::path>& path,
                                     const DownloadOptions& options);
    static DownloadData get_download_data(const std::string& id);
    static void cancel(const std::string& id);
    static void remove(const std::string& id);
};

// --- Session Recording Uploader (record_upload.rs parity) -------------------

enum class RecordEventKind { NewFile, NewFrame, WriteTail, RemoveFile };

struct RecordEvent {
    RecordEventKind kind = RecordEventKind::NewFrame;
    std::string filepath;
};

class RecordUploader {
public:
    explicit RecordUploader(std::string api_server, bool strict_https = false);

    void handle_event(const RecordEvent& evt);
    uint64_t uploaded_bytes() const { return upload_size_; }
    bool running() const { return running_; }

private:
    void post_record(const std::string& query_str, const std::string& body);
    void handle_new_file(const std::string& filepath);
    void handle_frame(bool flush);
    void handle_tail();
    void handle_remove();

    std::string api_server_;
    bool strict_https_ = false;
    std::string filepath_;
    std::string filename_;
    uint64_t upload_size_ = 0;
    bool running_ = false;
    std::chrono::steady_clock::time_point last_send_ = std::chrono::steady_clock::now();
};

}  // namespace rustdesk::hbbs_http
