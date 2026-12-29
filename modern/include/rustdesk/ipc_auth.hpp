// SPDX-License-Identifier: AGPL-3.0-only
// ipc_auth.hpp — C++20 translation of modern src/ipc/auth.rs
// (rustdesk@8cf2266, v1.5.5).
//
// Kernel-enforced Unix IPC peer authentication using SO_PEERCRED (Linux) /
// getpeereid (macOS) and /proc/<pid>/exe canonical executable verification.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace rustdesk::ipc::auth {

struct PeerCredentials {
    int32_t pid = -1;
    uint32_t uid = 0;
    uint32_t gid = 0;
};

enum class IpcChannelKind {
    Main,
    Service,
    PortableService,
    DrmCapture,
    Mcp,
};

struct PeerAuthVerdict {
    bool allowed = false;
    std::optional<PeerCredentials> creds;
    std::optional<std::filesystem::path> peer_exe;
    std::string reason;
};

// Queries kernel peer credentials (PID/UID/GID) from a connected AF_UNIX socket fd.
std::optional<PeerCredentials> peer_cred_from_fd(int fd);

// Resolves canonical executable path of `pid` (via /proc/<pid>/exe on Linux).
std::optional<std::filesystem::path> peer_exe_from_pid(int32_t pid);

// Resolves canonical executable path of the current process.
std::optional<std::filesystem::path> current_exe_path();

// Upstream UID access policy helpers (src/ipc/auth.rs parity).
bool is_allowed_service_peer_uid(uint32_t peer_uid, std::optional<uint32_t> active_uid);
bool is_allowed_unix_main_peer_uid(std::optional<uint32_t> peer_uid, uint32_t server_uid);
bool is_root_service_uid(std::optional<uint32_t> peer_uid);

// Full fail-closed Unix IPC peer verification (UID + optional same-executable check).
PeerAuthVerdict verify_unix_ipc_peer(int fd, IpcChannelKind kind,
                                     std::optional<uint32_t> active_session_uid = std::nullopt,
                                     bool require_same_executable = false);

}  // namespace rustdesk::ipc::auth
