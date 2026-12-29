// SPDX-License-Identifier: AGPL-3.0-only
// updater.cpp — translation of modern src/updater.rs, updater/artifact.rs, and updater/download.rs.
#include <rustdesk/updater.hpp>

#include <rustdesk/update_hash.hpp>

#include <curl/curl.h>
#include <fcntl.h>
#include <sodium.h>
#include <unistd.h>

#include <algorithm>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace rustdesk::updater {

namespace {

std::mutex g_verified_mu;
std::optional<update_metadata::VerifiedUpdateArtifact> g_verified_artifact;

bool is_plain_update_filename(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    return name.find('/') == std::string::npos &&
           name.find('\\') == std::string::npos &&
           name.find(':') == std::string::npos;
}

void remove_cached_update_artifact(const std::filesystem::path& path) {
    std::error_code ec;
    const auto st = std::filesystem::symlink_metadata(path, ec);
    if (ec) return;
    if (std::filesystem::is_regular_file(st) || std::filesystem::is_symlink(st)) {
        std::filesystem::remove(path, ec);
        if (ec) throw std::runtime_error("failed to remove cached update artifact: " + ec.message());
    } else {
        throw std::runtime_error("Refusing to remove update cache path that is not a file: " + path.string());
    }
}

std::optional<uint64_t> cached_update_artifact_size(const std::filesystem::path& path) {
    std::error_code ec;
    const auto st = std::filesystem::symlink_metadata(path, ec);
    if (ec) return std::nullopt;
    if (std::filesystem::is_regular_file(st)) {
        return std::filesystem::file_size(path, ec);
    }
    if (std::filesystem::is_symlink(st)) {
        remove_cached_update_artifact(path);
        return std::nullopt;
    }
    throw std::runtime_error("Refusing to use update cache path that is not a regular file: " + path.string());
}

struct DownloadLimitCtx {
    std::string buffer;
    uint64_t limit = 0;
    bool exceeded = false;
};

size_t curl_limited_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* ctx = static_cast<DownloadLimitCtx*>(userdata);
    const size_t n = size * nmemb;
    if (ctx->buffer.size() + n > ctx->limit) {
        ctx->exceeded = true;
        return 0;
    }
    ctx->buffer.append(ptr, n);
    return n;
}

}  // namespace

std::string current_update_platform() {
#if defined(_WIN32)
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#elif defined(__linux__)
    return "linux";
#else
    return "unknown";
#endif
}

std::string current_update_arch() {
#if defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "aarch64";
#else
    return "unknown";
#endif
}

std::string current_update_format(bool update_msi) {
#if defined(_WIN32)
    return update_msi ? "msi" : "exe";
#elif defined(__APPLE__)
    (void)update_msi;
    return "dmg";
#else
    (void)update_msi;
    return "unknown";
#endif
}

update_metadata::UpdateArtifactQuery current_update_artifact_query(bool update_msi) {
    return {current_update_platform(), current_update_arch(), current_update_format(update_msi)};
}

std::optional<std::filesystem::path> get_update_download_file_from_url(const std::string& url) {
    constexpr std::string_view kPrefix = "https://github.com/";
    if (!url.starts_with(kPrefix)) return std::nullopt;
    if (url.find('?') != std::string::npos || url.find('#') != std::string::npos) return std::nullopt;

    const std::string rest = url.substr(kPrefix.size());
    std::vector<std::string> segs;
    size_t start = 0;
    while (start <= rest.size()) {
        const size_t slash = rest.find('/', start);
        if (slash == std::string::npos) {
            segs.push_back(rest.substr(start));
            break;
        }
        segs.push_back(rest.substr(start, slash - start));
        start = slash + 1;
    }
    // Expect exact 6 segments: rustdesk / rustdesk / releases / download / <tag> / <filename>
    if (segs.size() != 6) return std::nullopt;
    if (segs[0] != "rustdesk" || segs[1] != "rustdesk" || segs[2] != "releases" ||
        segs[3] != "download" || segs[4].empty() || !is_plain_update_filename(segs[5])) {
        return std::nullopt;
    }
    return std::filesystem::temp_directory_path() / segs[5];
}

void remove_update_file(const std::filesystem::path& file_path) {
    std::error_code ec;
    std::filesystem::remove(file_path, ec);
}

void write_verified_update_artifact(const std::filesystem::path& final_path,
                                    std::istream& reader,
                                    uint64_t expected_size,
                                    const std::string& expected_sha256) {
    const auto parent = final_path.parent_path();
    const auto fname = final_path.filename().string();
    if (parent.empty() || fname.empty()) {
        throw std::runtime_error("Update file has invalid path: " + final_path.string());
    }

    std::filesystem::path temp_path;
    int fd = -1;
    for (int attempt = 0; attempt < 16; ++attempt) {
        uint64_t rnd = 0;
        randombytes_buf(&rnd, sizeof(rnd));
        temp_path = parent / ("." + fname + "." + std::to_string(::getpid()) + "." +
                              std::to_string(rnd) + ".download");
        fd = ::open(temp_path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd >= 0) break;
    }
    if (fd < 0) throw std::runtime_error("Failed to create temporary update file");
    ::close(fd);

    try {
        {
            std::ofstream out(temp_path, std::ios::binary | std::ios::trunc);
            if (!out) throw std::runtime_error("Failed to open temporary update file");
            std::vector<char> buf(8192);
            uint64_t written = 0;
            while (reader) {
                reader.read(buf.data(), static_cast<std::streamsize>(buf.size()));
                const auto got = reader.gcount();
                if (got > 0) {
                    written += static_cast<uint64_t>(got);
                    if (written > expected_size) {
                        throw std::runtime_error("Update artifact exceeds expected size");
                    }
                    out.write(buf.data(), got);
                }
            }
            out.flush();
            if (written != expected_size) {
                throw std::runtime_error("Update artifact size mismatch: expected " +
                                         std::to_string(expected_size) + ", got " +
                                         std::to_string(written));
            }
        }
        {
            std::ifstream verify_in(temp_path, std::ios::binary);
            update_hash::verify_sha256_reader(verify_in, expected_sha256);
        }
        remove_cached_update_artifact(final_path);
        std::filesystem::rename(temp_path, final_path);
    } catch (...) {
        remove_update_file(temp_path);
        throw;
    }
}

void ensure_verified_update_artifact(const std::string& download_url,
                                     const std::filesystem::path& file_path,
                                     uint64_t expected_size,
                                     const std::string& expected_sha256) {
    if (auto sz = cached_update_artifact_size(file_path)) {
        if (*sz == expected_size) {
            try {
                std::ifstream f(file_path, std::ios::binary);
                update_hash::verify_sha256_reader(f, expected_sha256);
                return;
            } catch (...) {
                remove_cached_update_artifact(file_path);
            }
        } else {
            remove_cached_update_artifact(file_path);
        }
    }

    CURL* curl = curl_easy_init();
    if (!curl) throw std::runtime_error("curl_easy_init failed");
    DownloadLimitCtx ctx;
    ctx.limit = expected_size + 1;
    curl_easy_setopt(curl, CURLOPT_URL, download_url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 60L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_limited_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    const CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);

    if (ctx.exceeded) throw std::runtime_error("Update artifact exceeded expected size");
    if (rc != CURLE_OK || status < 200 || status >= 300) {
        throw std::runtime_error("Failed to download update artifact (HTTP " + std::to_string(status) + ")");
    }
    std::istringstream ss(ctx.buffer);
    write_verified_update_artifact(file_path, ss, expected_size, expected_sha256);
}

void store_verified_update_artifact(const update_metadata::VerifiedUpdateArtifact& artifact) {
    std::lock_guard<std::mutex> lk(g_verified_mu);
    g_verified_artifact = artifact;
}

update_metadata::VerifiedUpdateArtifact verified_update_artifact_for_download_url(
    const std::string& download_url) {
    std::lock_guard<std::mutex> lk(g_verified_mu);
    if (g_verified_artifact.has_value() && g_verified_artifact->url == download_url) {
        return *g_verified_artifact;
    }
    throw std::runtime_error("update artifact was not verified");
}

}  // namespace rustdesk::updater
