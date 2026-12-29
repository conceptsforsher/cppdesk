// SPDX-License-Identifier: AGPL-3.0-only
// portable_and_terminal_helper.cpp — C++20 implementation of modern
// src/server/portable_service.rs, src/server/terminal_helper.rs, and
// src/hbbs_http/downloader.rs (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/server/portable_and_terminal_helper.hpp>

#include <curl/curl.h>
#include <openssl/sha.h>

#if defined(__linux__) || defined(__APPLE__)
#include <pwd.h>
#include <signal.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace rustdesk {

namespace server {

bool PortableServiceHost::start(int32_t parent_pid, const std::filesystem::path& ipc_socket) {
    if (parent_pid <= 0 || ipc_socket.empty()) return false;
    parent_pid_ = parent_pid;
    ipc_socket_ = ipc_socket;
    running_.store(true, std::memory_order_release);
    return true;
}

void PortableServiceHost::stop() {
    running_.store(false, std::memory_order_release);
}

bool PortableServiceHost::is_process_alive(int32_t pid) {
    if (pid <= 0) return false;
#if defined(__linux__) || defined(__APPLE__)
    return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#else
    return false;
#endif
}

TerminalLaunchEnv build_sanitized_terminal_env(const std::string& requested_user) {
    TerminalLaunchEnv out;
    out.shell = "/bin/sh";
    out.home_dir = "/tmp";
    out.username = "user";

#if defined(__linux__) || defined(__APPLE__)
    struct passwd* pw = nullptr;
    if (!requested_user.empty()) {
        pw = ::getpwnam(requested_user.c_str());
    }
    if (!pw) {
        pw = ::getpwuid(::geteuid());
    }
    if (pw) {
        if (pw->pw_name && *pw->pw_name) out.username = pw->pw_name;
        if (pw->pw_dir && *pw->pw_dir) out.home_dir = pw->pw_dir;
        if (pw->pw_shell && *pw->pw_shell) out.shell = pw->pw_shell;
    }
#else
    (void)requested_user;
#endif

    out.env["TERM"] = "xterm-256color";
    out.env["COLORTERM"] = "truecolor";
    out.env["LANG"] = "C.UTF-8";
    out.env["USER"] = out.username;
    out.env["LOGNAME"] = out.username;
    out.env["HOME"] = out.home_dir;
    out.env["SHELL"] = out.shell;
    out.env["PATH"] = "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
    return out;
}

ScrollbackBuffer::ScrollbackBuffer(size_t max_lines, size_t max_bytes)
    : max_lines_(std::max<size_t>(1, max_lines)),
      max_bytes_(std::max<size_t>(64, max_bytes)) {}

void ScrollbackBuffer::append(const std::string& chunk) {
    std::lock_guard<std::mutex> lk(mu_);
    for (char c : chunk) {
        if (c == '\r') continue;
        if (c == '\n') {
            current_bytes_ += partial_.size() + 1;
            lines_.push_back(std::move(partial_));
            partial_.clear();
            while (lines_.size() > max_lines_ || (current_bytes_ > max_bytes_ && !lines_.empty())) {
                current_bytes_ -= (lines_.front().size() + 1);
                lines_.pop_front();
            }
        } else {
            partial_.push_back(c);
        }
    }
}

std::vector<std::string> ScrollbackBuffer::lines() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<std::string> out(lines_.begin(), lines_.end());
    if (!partial_.empty()) out.push_back(partial_);
    return out;
}

std::string ScrollbackBuffer::text() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::string out;
    for (const auto& l : lines_) {
        out += l;
        out.push_back('\n');
    }
    out += partial_;
    return out;
}

size_t ScrollbackBuffer::line_count() const {
    std::lock_guard<std::mutex> lk(mu_);
    return lines_.size() + (partial_.empty() ? 0 : 1);
}

size_t ScrollbackBuffer::total_bytes() const {
    std::lock_guard<std::mutex> lk(mu_);
    return current_bytes_ + partial_.size();
}

void ScrollbackBuffer::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    lines_.clear();
    partial_.clear();
    current_bytes_ = 0;
}

}  // namespace server

namespace hbbs_http {

namespace {

std::string to_lower_hex(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

struct WriteCtx {
    std::ofstream* ofs = nullptr;
    uint64_t written = 0;
};

size_t dl_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* ctx = static_cast<WriteCtx*>(userdata);
    const size_t total = size * nmemb;
    if (!ctx || !ctx->ofs || !(*ctx->ofs)) return 0;
    ctx->ofs->write(ptr, static_cast<std::streamsize>(total));
    if (!(*ctx->ofs)) return 0;
    ctx->written += total;
    return total;
}

struct ProgCtx {
    uint64_t resume_offset = 0;
    DownloadProgressFn cb;
};

int dl_progress_cb(void* clientp, curl_off_t dltotal, curl_off_t dlnow, curl_off_t, curl_off_t) {
    auto* ctx = static_cast<ProgCtx*>(clientp);
    if (ctx && ctx->cb && dlnow >= 0) {
        const uint64_t now = ctx->resume_offset + static_cast<uint64_t>(dlnow);
        const uint64_t tot =
            (dltotal > 0) ? (ctx->resume_offset + static_cast<uint64_t>(dltotal)) : 0;
        ctx->cb(now, tot);
    }
    return 0;
}

}  // namespace

std::optional<std::string> file_sha256_hex(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return std::nullopt;
    SHA256_CTX ctx{};
    SHA256_Init(&ctx);
    char buf[16384];
    while (ifs) {
        ifs.read(buf, sizeof(buf));
        const std::streamsize n = ifs.gcount();
        if (n > 0) SHA256_Update(&ctx, buf, static_cast<size_t>(n));
    }
    uint8_t digest[SHA256_DIGEST_LENGTH]{};
    SHA256_Final(digest, &ctx);
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (uint8_t b : digest) oss << std::setw(2) << static_cast<unsigned>(b);
    return oss.str();
}

DownloadResult download_file_resumable(const std::string& url,
                                       const std::filesystem::path& dest_path,
                                       const std::string& expected_sha256_hex,
                                       DownloadProgressFn on_progress, long timeout_secs) {
    DownloadResult res;
    if (url.empty() || dest_path.empty()) {
        res.error = "Empty URL or destination path";
        return res;
    }

    std::error_code ec;
    if (dest_path.has_parent_path()) {
        std::filesystem::create_directories(dest_path.parent_path(), ec);
    }

    const std::filesystem::path part_path = dest_path.string() + ".part";
    uint64_t existing = 0;
    if (std::filesystem::is_regular_file(part_path, ec)) {
        existing = std::filesystem::file_size(part_path, ec);
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        res.error = "curl_easy_init failed";
        return res;
    }

    std::ofstream ofs(part_path, existing > 0 ? (std::ios::binary | std::ios::app)
                                              : (std::ios::binary | std::ios::trunc));
    if (!ofs) {
        curl_easy_cleanup(curl);
        res.error = "Failed to open partial file for writing";
        return res;
    }

    WriteCtx wctx{&ofs, 0};
    ProgCtx pctx{existing, std::move(on_progress)};

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_secs);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, dl_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &wctx);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, dl_progress_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &pctx);
    if (existing > 0) {
        curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE, static_cast<curl_off_t>(existing));
    }

    const CURLcode rc = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &res.http_status);
    curl_easy_cleanup(curl);
    ofs.flush();
    ofs.close();

    if (rc != CURLE_OK || (res.http_status != 200 && res.http_status != 206)) {
        res.error = (rc != CURLE_OK) ? curl_easy_strerror(rc)
                                     : ("HTTP status " + std::to_string(res.http_status));
        return res;
    }

    res.resumed = (existing > 0 && res.http_status == 206);
    res.bytes_downloaded = std::filesystem::file_size(part_path, ec);

    const auto got_sha = file_sha256_hex(part_path);
    if (!got_sha.has_value()) {
        res.error = "Failed to hash downloaded file";
        return res;
    }
    res.sha256_hex = *got_sha;

    if (!expected_sha256_hex.empty() &&
        to_lower_hex(expected_sha256_hex) != to_lower_hex(*got_sha)) {
        std::filesystem::remove(part_path, ec);
        res.error = "SHA-256 checksum mismatch";
        return res;
    }

    std::filesystem::rename(part_path, dest_path, ec);
    if (ec) {
        res.error = "Failed to rename completed file: " + ec.message();
        return res;
    }
    res.success = true;
    return res;
}

}  // namespace hbbs_http

}  // namespace rustdesk
