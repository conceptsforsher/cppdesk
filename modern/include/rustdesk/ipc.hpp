// SPDX-License-Identifier: AGPL-3.0-only
// ipc.hpp — C++20 translation of modern src/ipc.rs and src/ipc/{auth,drm,fs,
// portable,unix_credentials,windows}.rs (rustdesk@8cf2266, v1.5.5).
#pragma once

#include <hbb_common/config.hpp>
#include <hbb_common/json.hpp>
#include <parity_tokio_ipc/parity_tokio_ipc.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rustdesk::ipc {

// Peer process credentials extracted via Linux SO_PEERCRED / macOS getpeereid.
struct PeerCredentials {
    uint32_t uid = 0;
    uint32_t gid = 0;
    int32_t pid = 0;
    std::string exe_path;  // /proc/<pid>/exe on Linux when readable
};

enum class PeerAuthPolicy {
    SameUserOrRoot,
    SameExecutableOrRoot,
    AllowAllLocal,
};

struct PeerAuthResult {
    bool allowed = false;
    PeerCredentials creds{};
    std::string reason;
};

// Extracts OS-level peer credentials from an accepted Unix domain socket fd.
std::optional<PeerCredentials> query_peer_credentials(int fd);

// Authorizes a local IPC client against `policy` (src/ipc/unix_credentials.rs + auth.rs).
PeerAuthResult authorize_peer_fd(int fd, PeerAuthPolicy policy = PeerAuthPolicy::SameUserOrRoot);

// --- IPC Data Protocol (src/ipc.rs enum Data + enum FS) ----------------------

enum class DataKind {
    SystemInfo,
    ClickTime,
    MouseMoveTime,
    Id,
    Uuid,
    Password,
    TemporaryPassword,
    PermanentPassword,
    Salt,
    KeyPair,
    Config,
    Options,
    NatTested,
    ConfirmedKey,
    Socks,
    RawMessage,
    SyncConfig,
    ClipboardFile,
    PrivacyModeState,
    Theme,
    Language,
    DataDir,
    ControlledSessionCount,
    OnlineStatus,
    FsRequest,
    FsResponse,
    PortableService,
    DrmRequest,
    DrmResponse,
    Close,
    Test,
    Error,
};

struct IpcData {
    DataKind kind = DataKind::Test;
    std::string str_val;
    std::string str_val2;
    int64_t int_val = 0;
    bool bool_val = false;
    std::vector<uint8_t> bytes_val;
    std::unordered_map<std::string, std::string> map_val;

    std::string to_json() const;
    static std::optional<IpcData> from_json(const std::string& json);
    bool operator==(const IpcData&) const = default;

    static IpcData make_id(const std::string& id = {});
    static IpcData make_password(const std::string& pwd = {});
    static IpcData make_temporary_password(const std::string& pwd = {});
    static IpcData make_options(const std::unordered_map<std::string, std::string>& opts = {});
    static IpcData make_online_status(int64_t state, bool confirmed);
    static IpcData make_privacy_mode(bool on, const std::string& impl = {});
    static IpcData make_raw_message(const std::vector<uint8_t>& raw);
    static IpcData make_error(const std::string& msg);
    static IpcData make_close();
    static IpcData make_test(const std::string& payload = "ping");
};

// --- IPC Client & Server -----------------------------------------------------

class IpcConnection {
public:
    explicit IpcConnection(parity_tokio_ipc::Connection conn, PeerCredentials creds = {});

    bool send(const IpcData& msg);
    std::optional<IpcData> next_timeout(uint64_t timeout_ms);
    void close();
    bool is_open() const;
    const PeerCredentials& peer_credentials() const { return creds_; }

private:
    parity_tokio_ipc::Connection conn_;
    PeerCredentials creds_;
};

class IpcClient {
public:
    static std::optional<IpcConnection> connect(const std::string& path,
                                                uint64_t timeout_ms = 2000);

    // Convenience request-response RPC call over a fresh IPC connection.
    static std::optional<IpcData> request(const std::string& path, const IpcData& req,
                                          uint64_t timeout_ms = 2000);
};

class IpcServer {
public:
    using Handler = std::function<std::optional<IpcData>(const IpcData& req,
                                                         const PeerCredentials& peer)>;

    explicit IpcServer(PeerAuthPolicy policy = PeerAuthPolicy::SameUserOrRoot);
    ~IpcServer();

    IpcServer(const IpcServer&) = delete;
    IpcServer& operator=(const IpcServer&) = delete;

    // Binds the Unix domain socket at `path` (removing any stale socket) and starts
    // the background accept/dispatch loop.
    bool start(const std::string& path, Handler handler);
    void stop();
    bool is_running() const;
    std::string endpoint() const;
    uint64_t handled_requests() const;
    uint64_t rejected_peers() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Built-in default handler serving config/options/ID/password/online-status/privacy IPC calls.
IpcServer::Handler make_default_service_ipc_handler();

}  // namespace rustdesk::ipc
