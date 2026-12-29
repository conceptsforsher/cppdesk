// SPDX-License-Identifier: AGPL-3.0-only
// hbbs_http.cpp — translation of modern src/hbbs_http/ (commit 8cf2266).
#include <rustdesk/hbbs_http.hpp>

#include <base/config/keys.hpp>
#include <hbb_common/proxy.hpp>

#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace rustdesk::hbbs_http {

namespace {

size_t write_body_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

size_t write_header_cb(char* buffer, size_t size, size_t nitems, void* userdata) {
    const size_t total = size * nitems;
    auto* headers = static_cast<std::map<std::string, std::string>*>(userdata);
    std::string line(buffer, total);
    const size_t colon = line.find(':');
    if (colon != std::string::npos) {
        std::string key = line.substr(0, colon);
        std::string val = line.substr(colon + 1);
        while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.erase(0, 1);
        while (!val.empty() && (val.back() == '\r' || val.back() == '\n' || val.back() == ' ')) {
            val.pop_back();
        }
        std::transform(key.begin(), key.end(), key.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        (*headers)[key] = val;
    }
    return total;
}

std::string url_encode_query(const std::string& s) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

const hbb_common::json::Value* find_field(const hbb_common::json::Object& obj, const std::string& k) {
    for (const auto& m : obj) {
        if (m.key == k) return &m.value;
    }
    return nullptr;
}

}  // namespace

std::string get_url_for_tls(const std::string& url,
                            const std::optional<hbb_common::Socks5Server>& proxy_conf) {
    if (hbb_common::is_plain(url) && proxy_conf.has_value()) {
        if (proxy_conf->proxy.starts_with("https://")) {
            return proxy_conf->proxy;
        }
    }
    return url;
}

HttpResponse request(const std::string& method,
                     const std::string& url,
                     const std::string& body,
                     const std::map<std::string, std::string>& headers,
                     const HttpClientOptions& opts) {
    if (opts.strict_https && !url.starts_with("https://")) {
        throw std::runtime_error("Strict HTTP client requires HTTPS: " + url);
    }
    CURL* curl = curl_easy_init();
    if (!curl) throw std::runtime_error("curl_easy_init failed");

    HttpResponse resp;
    char errbuf[CURL_ERROR_SIZE] = {0};
    struct curl_slist* slist = nullptr;
    for (const auto& [k, v] : headers) {
        slist = curl_slist_append(slist, (k + ": " + v).c_str());
    }

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    if (method == "HEAD") {
        curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
    }
    if (slist) curl_easy_setopt(curl, CURLOPT_HTTPHEADER, slist);
    if (!body.empty() || method == "POST" || method == "PUT") {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.data());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    }
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, opts.timeout_secs);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    // Upstream no_proxy() parity unless explicitly configured via Config2::get_socks().
    const auto proxy = opts.proxy.has_value() ? opts.proxy : hbb_common::Config2::get_socks();
    if (proxy.has_value() && !proxy->proxy.empty()) {
        std::string purl = proxy->proxy;
        if (purl.find("://") == std::string::npos) purl = "socks5://" + purl;
        curl_easy_setopt(curl, CURLOPT_PROXY, purl.c_str());
        if (!proxy->username.empty() && !proxy->password.empty()) {
            curl_easy_setopt(curl, CURLOPT_PROXYUSERNAME, proxy->username.c_str());
            curl_easy_setopt(curl, CURLOPT_PROXYPASSWORD, proxy->password.c_str());
        }
    } else {
        curl_easy_setopt(curl, CURLOPT_PROXY, "");
    }

    const bool verify = opts.strict_https ? true : !opts.danger_accept_invalid_cert;
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, verify ? 1L : 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, verify ? 2L : 0L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_body_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp.body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, write_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &resp.headers);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);

    const CURLcode rc = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.status);
    if (slist) curl_slist_free_all(slist);
    curl_easy_cleanup(curl);

    if (rc != CURLE_OK) {
        std::string err = errbuf[0] ? std::string(errbuf) : std::string(curl_easy_strerror(rc));
        throw std::runtime_error("HTTP request failed: " + err);
    }
    return resp;
}

HttpResponse request_strict_https(const std::string& method,
                                  const std::string& url,
                                  const std::string& body,
                                  const std::map<std::string, std::string>& headers,
                                  long timeout_secs) {
    HttpClientOptions opts;
    opts.tls_type = hbb_common::TlsType::Rustls;
    opts.danger_accept_invalid_cert = false;
    opts.strict_https = true;
    opts.timeout_secs = timeout_secs;
    return request(method, url, body, headers, opts);
}

HttpResponse request_with_url(const std::string& method,
                              const std::string& url,
                              const std::string& body,
                              const std::map<std::string, std::string>& headers,
                              long timeout_secs) {
    const auto proxy = hbb_common::Config2::get_socks();
    const std::string tls_url = get_url_for_tls(url, proxy);
    HttpClientOptions opts;
    opts.tls_type = hbb_common::get_cached_tls_type(tls_url).value_or(hbb_common::TlsType::Rustls);
    opts.danger_accept_invalid_cert =
        hbb_common::get_cached_tls_accept_invalid_cert(tls_url).value_or(false);
    opts.timeout_secs = timeout_secs;
    opts.proxy = proxy;
    try {
        auto r = request(method, url, body, headers, opts);
        hbb_common::upsert_tls_cache(tls_url, opts.tls_type, opts.danger_accept_invalid_cert);
        return r;
    } catch (...) {
        if (!opts.danger_accept_invalid_cert && !hbb_common::is_plain(tls_url)) {
            opts.danger_accept_invalid_cert = true;
            auto r = request(method, url, body, headers, opts);
            hbb_common::upsert_tls_cache(tls_url, opts.tls_type, true);
            return r;
        }
        throw;
    }
}

// --- Account / OIDC ---------------------------------------------------------

bool is_safe_oidc_redirect_url(const std::string& url) {
    return url.starts_with("http://") || url.starts_with("https://");
}

AuthBody AuthBody::from_json(const hbb_common::json::Value& val) {
    const auto* obj = val.as_object();
    if (!obj) throw std::runtime_error("Invalid AuthBody JSON");
    AuthBody out;
    if (const auto* v = find_field(*obj, "access_token"); v && v->as_string()) out.access_token = *v->as_string();
    if (const auto* v = find_field(*obj, "type"); v && v->as_string()) out.type = *v->as_string();
    if (const auto* v = find_field(*obj, "tfa_type"); v && v->as_string()) out.tfa_type = *v->as_string();
    if (const auto* v = find_field(*obj, "secret"); v && v->as_string()) out.secret = *v->as_string();
    if (const auto* u = find_field(*obj, "user"); u && u->as_object()) {
        const auto* uo = u->as_object();
        if (const auto* v = find_field(*uo, "name"); v && v->as_string()) out.user.name = *v->as_string();
        if (const auto* v = find_field(*uo, "display_name"); v && v->as_string()) out.user.display_name = *v->as_string();
        if (const auto* v = find_field(*uo, "avatar"); v && v->as_string()) out.user.avatar = *v->as_string();
        if (const auto* v = find_field(*uo, "email"); v && v->as_string()) out.user.email = *v->as_string();
        if (const auto* v = find_field(*uo, "note"); v && v->as_string()) out.user.note = *v->as_string();
        if (const auto* v = find_field(*uo, "is_admin"); v && v->as_bool()) out.user.is_admin = *v->as_bool();
        if (const auto* v = find_field(*uo, "status"); v && v->as_i64()) {
            out.user.status = static_cast<UserStatus>(*v->as_i64());
        }
    }
    return out;
}

namespace {
struct OidcState {
    std::mutex mu;
    uint64_t attempt = 0;
    std::string state_msg = "Requesting account auth";
    std::string failed_msg;
    std::optional<std::string> url;
    std::optional<AuthBody> auth_body;
};
OidcState& oidc_state() {
    static OidcState s;
    return s;
}
}  // namespace

void OidcSession::cancel() {
    std::lock_guard<std::mutex> lk(oidc_state().mu);
    oidc_state().attempt++;
}

OidcAuthResult OidcSession::get_result() {
    std::lock_guard<std::mutex> lk(oidc_state().mu);
    return {oidc_state().state_msg, oidc_state().failed_msg, oidc_state().url, oidc_state().auth_body};
}

void OidcSession::start_auth(const std::string& api_server,
                             const std::string& op,
                             const std::string& id,
                             const std::string& uuid,
                             bool remember_me) {
    uint64_t attempt = 0;
    {
        std::lock_guard<std::mutex> lk(oidc_state().mu);
        attempt = ++oidc_state().attempt;
        oidc_state().state_msg = "Requesting account auth";
        oidc_state().failed_msg.clear();
        oidc_state().url.reset();
        oidc_state().auth_body.reset();
    }
    std::thread([api_server, op, id, uuid, remember_me, attempt]() {
        (void)remember_me;
        try {
            hbb_common::json::Object req_body{
                {"op", op},
                {"id", id},
                {"uuid", uuid},
                {"apiDomain", api_server},
            };
            const auto resp = request_with_url(
                "POST", api_server + "/api/oidc/auth",
                hbb_common::json::dump(hbb_common::json::Value(std::move(req_body))),
                {{"Content-Type", "application/json"}}, 15);
            const auto val = hbb_common::json::parse(resp.body);
            const auto* obj = val.as_object();
            if (!obj) throw std::runtime_error("Invalid auth response");
            if (const auto* err = find_field(*obj, "error"); err && err->as_string()) {
                throw std::runtime_error(*err->as_string());
            }
            std::string code, auth_url;
            if (const auto* v = find_field(*obj, "code"); v && v->as_string()) code = *v->as_string();
            if (const auto* v = find_field(*obj, "url"); v && v->as_string()) auth_url = *v->as_string();
            if (code.empty() || !is_safe_oidc_redirect_url(auth_url)) {
                throw std::runtime_error("Invalid auth response");
            }
            {
                std::lock_guard<std::mutex> lk(oidc_state().mu);
                if (oidc_state().attempt != attempt) return;
                oidc_state().state_msg = "Waiting account auth";
                oidc_state().url = auth_url;
            }
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(3);
            while (std::chrono::steady_clock::now() < deadline) {
                {
                    std::lock_guard<std::mutex> lk(oidc_state().mu);
                    if (oidc_state().attempt != attempt) return;
                }
                const std::string qurl = api_server + "/api/oidc/auth-query?code=" +
                                         url_encode_query(code) + "&id=" + url_encode_query(id) +
                                         "&uuid=" + url_encode_query(uuid);
                try {
                    const auto qr = request_with_url("GET", qurl, "", {}, 10);
                    const auto qv = hbb_common::json::parse(qr.body);
                    if (const auto* qo = qv.as_object()) {
                        if (const auto* err = find_field(*qo, "error"); err && err->as_string()) {
                            if (err->as_string()->find("No authed oidc is found") == std::string::npos) {
                                std::lock_guard<std::mutex> lk(oidc_state().mu);
                                if (oidc_state().attempt == attempt) oidc_state().failed_msg = *err->as_string();
                                return;
                            }
                        } else if (find_field(*qo, "access_token")) {
                            auto ab = AuthBody::from_json(qv);
                            std::lock_guard<std::mutex> lk(oidc_state().mu);
                            if (oidc_state().attempt == attempt) {
                                oidc_state().state_msg = "Login account auth";
                                oidc_state().auth_body = std::move(ab);
                            }
                            return;
                        }
                    }
                } catch (...) {
                }
                std::this_thread::sleep_for(std::chrono::seconds(1));
            }
            std::lock_guard<std::mutex> lk(oidc_state().mu);
            if (oidc_state().attempt == attempt) oidc_state().failed_msg = "timeout";
        } catch (const std::exception& e) {
            std::lock_guard<std::mutex> lk(oidc_state().mu);
            if (oidc_state().attempt == attempt) oidc_state().failed_msg = e.what();
        }
    }).detach();
}

// --- Sync & StrategyOptions -------------------------------------------------

std::string StrategyOptions::to_json() const {
    hbb_common::json::Object root;
    if (!config_options.empty()) {
        hbb_common::json::Object co;
        for (const auto& [k, v] : config_options) co.push_back({k, v});
        root.push_back({"config_options", std::move(co)});
    }
    if (!extra.empty()) {
        hbb_common::json::Object ex;
        for (const auto& [k, v] : extra) ex.push_back({k, v});
        root.push_back({"extra", std::move(ex)});
    }
    return hbb_common::json::dump(hbb_common::json::Value(std::move(root)));
}

StrategyOptions StrategyOptions::from_json(const std::string& json) {
    StrategyOptions out;
    const auto val = hbb_common::json::parse(json);
    const auto* obj = val.as_object();
    if (!obj) return out;
    if (const auto* co = find_field(*obj, "config_options"); co && co->as_object()) {
        for (const auto& m : *co->as_object()) {
            if (m.value.as_string()) out.config_options[m.key] = *m.value.as_string();
        }
    }
    if (const auto* ex = find_field(*obj, "extra"); ex && ex->as_object()) {
        for (const auto& m : *ex->as_object()) {
            if (m.value.as_string()) out.extra[m.key] = *m.value.as_string();
        }
    }
    return out;
}

std::chrono::seconds idle_heartbeat_interval() {
    constexpr uint64_t kMin = 15;
    constexpr uint64_t kMax = 300;
    const std::string val =
        hbb_common::Config2::get_option(base::config::keys::OPTION_API_IDLE_HEARTBEAT_INTERVAL_SECONDS);
    uint64_t secs = kMin;
    try {
        if (!val.empty()) secs = std::stoull(val);
    } catch (...) {
    }
    return std::chrono::seconds(std::clamp(secs, kMin, kMax));
}

bool idle_heartbeat_due(
    const std::string& url,
    const std::optional<std::pair<std::string, std::chrono::steady_clock::time_point>>& last_sent) {
    if (!last_sent.has_value()) return true;
    return last_sent->first != url ||
           (std::chrono::steady_clock::now() - last_sent->second) >= idle_heartbeat_interval();
}

// --- DownloadManager --------------------------------------------------------

namespace {
struct DlJob {
    std::vector<uint8_t> data;
    std::optional<std::filesystem::path> path;
    uint64_t expected_size = 0;
    std::string sha256;
    uint64_t downloaded_size = 0;
    std::optional<std::string> error;
    bool finished = false;
    std::shared_ptr<std::atomic<bool>> canceled = std::make_shared<std::atomic<bool>>(false);
};

std::mutex g_dl_mu;
std::unordered_map<std::string, DlJob> g_downloads;
}  // namespace

std::string DownloadManager::download_file(const std::string& url,
                                           const std::optional<std::filesystem::path>& path,
                                           const DownloadOptions& options) {
    std::shared_ptr<std::atomic<bool>> cancel_flag;
    {
        std::lock_guard<std::mutex> lk(g_dl_mu);
        if (auto it = g_downloads.find(url); it != g_downloads.end() && !it->second.error.has_value()) {
            if (it->second.path == path && it->second.expected_size == options.expected_size &&
                it->second.sha256 == options.artifact_sha256) {
                return url;
            }
            throw std::runtime_error("Existing download job does not match requested artifact");
        }
        if (path.has_value()) {
            std::error_code ec;
            std::filesystem::remove(*path, ec);
            if (!path->parent_path().empty()) {
                std::filesystem::create_directories(path->parent_path(), ec);
            }
        }
        DlJob job;
        job.path = path;
        job.expected_size = options.expected_size;
        job.sha256 = options.artifact_sha256;
        cancel_flag = job.canceled;
        g_downloads[url] = std::move(job);
    }

    std::thread([url, path, options, cancel_flag]() {
        try {
            HttpClientOptions copts;
            copts.strict_https = !options.allow_http_for_test;
            copts.timeout_secs = 60;
            const auto resp = request("GET", url, "", {}, copts);
            if (cancel_flag->load()) {
                std::lock_guard<std::mutex> lk(g_dl_mu);
                g_downloads.erase(url);
                return;
            }
            if (!resp.is_success()) {
                throw std::runtime_error("HTTP status " + std::to_string(resp.status));
            }
            if (resp.body.size() != options.expected_size) {
                throw std::runtime_error("Download size mismatch: expected " +
                                         std::to_string(options.expected_size) + ", got " +
                                         std::to_string(resp.body.size()));
            }
            if (path.has_value()) {
                std::ofstream f(*path, std::ios::binary | std::ios::trunc);
                if (!f) throw std::runtime_error("Failed to open download output file");
                f.write(resp.body.data(), static_cast<std::streamsize>(resp.body.size()));
            }
            std::lock_guard<std::mutex> lk(g_dl_mu);
            if (auto it = g_downloads.find(url); it != g_downloads.end()) {
                if (!path.has_value()) {
                    it->second.data.assign(resp.body.begin(), resp.body.end());
                }
                it->second.downloaded_size = resp.body.size();
                it->second.finished = true;
            }
        } catch (const std::exception& e) {
            std::lock_guard<std::mutex> lk(g_dl_mu);
            if (auto it = g_downloads.find(url); it != g_downloads.end()) {
                it->second.error = e.what();
            }
        }
    }).detach();
    return url;
}

DownloadData DownloadManager::get_download_data(const std::string& id) {
    std::lock_guard<std::mutex> lk(g_dl_mu);
    auto it = g_downloads.find(id);
    if (it == g_downloads.end()) throw std::runtime_error("Downloader not found");
    DownloadData d;
    if (it->second.finished && !it->second.path.has_value()) d.data = it->second.data;
    d.path = it->second.path;
    d.total_size = it->second.expected_size;
    d.downloaded_size = it->second.downloaded_size;
    d.finished = it->second.finished;
    d.error = it->second.error;
    return d;
}

void DownloadManager::cancel(const std::string& id) {
    std::lock_guard<std::mutex> lk(g_dl_mu);
    if (auto it = g_downloads.find(id); it != g_downloads.end()) {
        it->second.canceled->store(true);
    }
}

void DownloadManager::remove(const std::string& id) {
    std::lock_guard<std::mutex> lk(g_dl_mu);
    g_downloads.erase(id);
}

// --- RecordUploader ---------------------------------------------------------

RecordUploader::RecordUploader(std::string api_server, bool strict_https)
    : api_server_(std::move(api_server)), strict_https_(strict_https) {}

void RecordUploader::post_record(const std::string& query_str, const std::string& body) {
    HttpClientOptions opts;
    opts.strict_https = strict_https_;
    opts.timeout_secs = 15;
    const auto resp = request("POST", api_server_ + "/api/record?" + query_str, body, {}, opts);
    if (!resp.body.empty() && resp.body.front() == '{') {
        try {
            const auto val = hbb_common::json::parse(resp.body);
            if (const auto* obj = val.as_object()) {
                if (const auto* err = find_field(*obj, "error")) {
                    throw std::runtime_error(hbb_common::json::dump(*err));
                }
            }
        } catch (const hbb_common::json::JsonError&) {
        }
    }
}

void RecordUploader::handle_new_file(const std::string& filepath) {
    const std::filesystem::path p(filepath);
    const std::string fn = p.filename().string();
    if (fn.empty()) throw std::runtime_error("cannot parse filename: " + filepath);
    filepath_ = filepath;
    filename_ = fn;
    upload_size_ = 0;
    running_ = true;
    last_send_ = std::chrono::steady_clock::now();
    post_record("type=new&file=" + url_encode_query(filename_), "");
}

void RecordUploader::handle_frame(bool flush) {
    if (!flush && (std::chrono::steady_clock::now() - last_send_) < std::chrono::seconds(1)) return;
    std::error_code ec;
    const uint64_t len = std::filesystem::file_size(filepath_, ec);
    if (ec || len <= upload_size_) return;
    if (!flush && (len - upload_size_) < (1024ULL * 1024ULL)) return;

    std::ifstream f(filepath_, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open record file: " + filepath_);
    f.seekg(static_cast<std::streamoff>(upload_size_));
    std::string chunk(len - upload_size_, '\0');
    f.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    const auto got = static_cast<uint64_t>(f.gcount());
    chunk.resize(got);
    post_record("type=part&file=" + url_encode_query(filename_) +
                    "&offset=" + std::to_string(upload_size_) +
                    "&length=" + std::to_string(got),
                chunk);
    upload_size_ += got;
    last_send_ = std::chrono::steady_clock::now();
}

void RecordUploader::handle_tail() {
    handle_frame(true);
    std::ifstream f(filepath_, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open record file for tail: " + filepath_);
    std::string hdr(1024, '\0');
    f.read(hdr.data(), static_cast<std::streamsize>(hdr.size()));
    hdr.resize(static_cast<size_t>(f.gcount()));
    post_record("type=tail&file=" + url_encode_query(filename_) +
                    "&offset=0&length=" + std::to_string(hdr.size()),
                hdr);
}

void RecordUploader::handle_remove() {
    post_record("type=remove&file=" + url_encode_query(filename_), "");
    running_ = false;
}

void RecordUploader::handle_event(const RecordEvent& evt) {
    try {
        switch (evt.kind) {
            case RecordEventKind::NewFile: handle_new_file(evt.filepath); break;
            case RecordEventKind::NewFrame: if (running_) handle_frame(false); break;
            case RecordEventKind::WriteTail: if (running_) handle_tail(); break;
            case RecordEventKind::RemoveFile: if (running_) handle_remove(); break;
        }
    } catch (...) {
        running_ = false;
        throw;
    }
}

}  // namespace rustdesk::hbbs_http
