// SPDX-License-Identifier: AGPL-3.0-only
// portable_and_terminal_helper.hpp — C++20 translation of modern
// src/server/portable_service.rs, src/server/terminal_helper.rs, and
// src/hbbs_http/downloader.rs (rustdesk@8cf2266, v1.5.5).
#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk {

namespace server {

// Portable elevation service lifecycle tracker & parent-PID watchdog.
class PortableServiceHost {
public:
    PortableServiceHost() = default;

    bool start(int32_t parent_pid, const std::filesystem::path& ipc_socket);
    void stop();
    bool is_running() const { return running_.load(std::memory_order_acquire); }
    int32_t parent_pid() const { return parent_pid_; }
    const std::filesystem::path& ipc_socket() const { return ipc_socket_; }

    // Checks whether `parent_pid` is still alive (kill(pid, 0) == 0).
    static bool is_process_alive(int32_t pid);

private:
    std::atomic<bool> running_{false};
    int32_t parent_pid_ = 0;
    std::filesystem::path ipc_socket_;
};

// Login-shell resolver & sanitized PTY environment builder (terminal_helper.rs parity).
struct TerminalLaunchEnv {
    std::string shell;
    std::string home_dir;
    std::string username;
    std::map<std::string, std::string> env;
};

TerminalLaunchEnv build_sanitized_terminal_env(const std::string& requested_user = {});

// Bounded UTF-8 scrollback ring buffer for remote terminal transcripts.
class ScrollbackBuffer {
public:
    explicit ScrollbackBuffer(size_t max_lines = 4000, size_t max_bytes = 2 * 1024 * 1024);

    void append(const std::string& chunk);
    std::vector<std::string> lines() const;
    std::string text() const;
    size_t line_count() const;
    size_t total_bytes() const;
    void clear();

private:
    mutable std::mutex mu_;
    size_t max_lines_ = 4000;
    size_t max_bytes_ = 2 * 1024 * 1024;
    size_t current_bytes_ = 0;
    std::deque<std::string> lines_;
    std::string partial_;
};

}  // namespace server

namespace hbbs_http {

struct DownloadResult {
    bool success = false;
    long http_status = 0;
    uint64_t bytes_downloaded = 0;
    bool resumed = false;
    std::string sha256_hex;
    std::string error;
};

using DownloadProgressFn =
    std::function<void(uint64_t downloaded_bytes, uint64_t total_bytes)>;

// Resumable HTTP/HTTPS file downloader via libcurl supporting Range: bytes=N-
// partial-file continuation, SHA-256 verification, and atomic rename on finish.
DownloadResult download_file_resumable(const std::string& url,
                                       const std::filesystem::path& dest_path,
                                       const std::string& expected_sha256_hex = {},
                                       DownloadProgressFn on_progress = nullptr,
                                       long timeout_secs = 30);

// Computes lowercase hex SHA-256 digest of a file on disk.
std::optional<std::string> file_sha256_hex(const std::filesystem::path& path);

}  // namespace hbbs_http

}  // namespace rustdesk
