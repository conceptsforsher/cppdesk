// SPDX-License-Identifier: AGPL-3.0-only
// ipc_auth.cpp — C++20 implementation of modern src/ipc/auth.rs
// (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/ipc_auth.hpp>

#if defined(__linux__)
#include <sys/socket.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <libproc.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <cstring>

namespace rustdesk::ipc::auth {

std::optional<PeerCredentials> peer_cred_from_fd(int fd) {
    if (fd < 0) return std::nullopt;
#if defined(__linux__)
    struct ucred cred{};
    socklen_t len = sizeof(cred);
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0 && len == sizeof(cred)) {
        PeerCredentials out;
        out.pid = static_cast<int32_t>(cred.pid);
        out.uid = static_cast<uint32_t>(cred.uid);
        out.gid = static_cast<uint32_t>(cred.gid);
        return out;
    }
#elif defined(__APPLE__)
    uid_t uid = 0;
    gid_t gid = 0;
    if (::getpeereid(fd, &uid, &gid) == 0) {
        PeerCredentials out;
        pid_t pid = -1;
        socklen_t plen = sizeof(pid);
        if (::getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &plen) == 0) {
            out.pid = static_cast<int32_t>(pid);
        }
        out.uid = static_cast<uint32_t>(uid);
        out.gid = static_cast<uint32_t>(gid);
        return out;
    }
#endif
    return std::nullopt;
}

std::optional<std::filesystem::path> peer_exe_from_pid(int32_t pid) {
    if (pid <= 0) return std::nullopt;
    std::error_code ec;
#if defined(__linux__)
    const std::filesystem::path link = "/proc/" + std::to_string(pid) + "/exe";
    const auto target = std::filesystem::canonical(link, ec);
    if (!ec && !target.empty()) return target;
#elif defined(__APPLE__)
    char buf[PROC_PIDPATHINFO_MAXSIZE]{};
    if (::proc_pidpath(pid, buf, sizeof(buf)) > 0) {
        const auto target = std::filesystem::canonical(buf, ec);
        if (!ec) return target;
        return std::filesystem::path(buf);
    }
#endif
    return std::nullopt;
}

std::optional<std::filesystem::path> current_exe_path() {
#if defined(__linux__)
    std::error_code ec;
    const auto p = std::filesystem::canonical("/proc/self/exe", ec);
    if (!ec && !p.empty()) return p;
    return peer_exe_from_pid(static_cast<int32_t>(::getpid()));
#elif defined(__APPLE__)
    return peer_exe_from_pid(static_cast<int32_t>(::getpid()));
#else
    return std::nullopt;
#endif
}

bool is_allowed_service_peer_uid(uint32_t peer_uid, std::optional<uint32_t> active_uid) {
    return peer_uid == 0 || (active_uid.has_value() && *active_uid == peer_uid);
}

bool is_allowed_unix_main_peer_uid(std::optional<uint32_t> peer_uid, uint32_t server_uid) {
    return peer_uid.has_value() && (*peer_uid == 0 || *peer_uid == server_uid);
}

bool is_root_service_uid(std::optional<uint32_t> peer_uid) {
    return peer_uid.has_value() && *peer_uid == 0;
}

PeerAuthVerdict verify_unix_ipc_peer(int fd, IpcChannelKind kind,
                                     std::optional<uint32_t> active_session_uid,
                                     bool require_same_executable) {
    PeerAuthVerdict v;
    v.creds = peer_cred_from_fd(fd);
    if (!v.creds.has_value()) {
        v.reason = "Unable to obtain SO_PEERCRED from Unix IPC socket";
        return v;
    }

#if defined(__linux__) || defined(__APPLE__)
    const uint32_t server_uid = static_cast<uint32_t>(::geteuid());
#else
    const uint32_t server_uid = 0;
#endif

    bool uid_ok = false;
    switch (kind) {
        case IpcChannelKind::Main:
        case IpcChannelKind::Mcp:
            uid_ok = is_allowed_unix_main_peer_uid(v.creds->uid, server_uid);
            break;
        case IpcChannelKind::Service:
        case IpcChannelKind::DrmCapture:
            uid_ok = is_allowed_service_peer_uid(
                v.creds->uid, active_session_uid.has_value() ? active_session_uid
                                                             : std::optional<uint32_t>(server_uid));
            break;
        case IpcChannelKind::PortableService:
            uid_ok = is_root_service_uid(v.creds->uid);
            break;
    }

    if (!uid_ok) {
        v.reason = "Unix IPC peer UID " + std::to_string(v.creds->uid) + " rejected";
        return v;
    }

    if (v.creds->pid > 0) {
        v.peer_exe = peer_exe_from_pid(v.creds->pid);
    }

    if (require_same_executable) {
        const auto self_exe = current_exe_path();
        if (!self_exe.has_value() || !v.peer_exe.has_value()) {
            v.reason = "Unable to resolve peer/self executable path";
            return v;
        }
        std::error_code ec;
        if (!std::filesystem::equivalent(*self_exe, *v.peer_exe, ec)) {
            v.reason = "Peer executable mismatch: " + v.peer_exe->string();
            return v;
        }
    }

    v.allowed = true;
    return v;
}

}  // namespace rustdesk::ipc::auth
