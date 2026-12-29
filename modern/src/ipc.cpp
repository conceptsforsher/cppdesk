// SPDX-License-Identifier: AGPL-3.0-only
// ipc.cpp — C++20 implementation of modern src/ipc.rs and src/ipc/*.rs
// (rustdesk@8cf2266, v1.5.5).
#include <rustdesk/ipc.hpp>

#include <hbb_common/config_ext.hpp>
#include <hbb_common/password_security.hpp>
#include <rustdesk/privacy_mode.hpp>

#include <sodium.h>

#if defined(__linux__) || defined(__APPLE__)
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <atomic>
#include <cstring>
#include <mutex>
#include <thread>

namespace rustdesk::ipc {

namespace {

void ensure_sodium() {
    static const bool ok = []() { return sodium_init() >= 0; }();
    (void)ok;
}

std::string b64_enc(const std::vector<uint8_t>& v) {
    ensure_sodium();
    if (v.empty()) return {};
    const size_t maxlen = sodium_base64_encoded_len(v.size(), sodium_base64_VARIANT_ORIGINAL);
    std::string out(maxlen, '\0');
    sodium_bin2base64(out.data(), maxlen, v.data(), v.size(), sodium_base64_VARIANT_ORIGINAL);
    out.resize(std::strlen(out.c_str()));
    return out;
}

std::vector<uint8_t> b64_dec(const std::string& s) {
    ensure_sodium();
    if (s.empty()) return {};
    std::vector<uint8_t> out(s.size());
    size_t bin_len = 0;
    const char* end = nullptr;
    if (sodium_base642bin(out.data(), out.size(), s.data(), s.size(), nullptr, &bin_len, &end,
                          sodium_base64_VARIANT_ORIGINAL) != 0) {
        return {};
    }
    out.resize(bin_len);
    return out;
}

std::string read_exe_for_pid(int32_t pid) {
#if defined(__linux__)
    if (pid <= 0) return {};
    std::error_code ec;
    const auto p = std::filesystem::read_symlink("/proc/" + std::to_string(pid) + "/exe", ec);
    return ec ? std::string() : p.string();
#else
    (void)pid;
    return {};
#endif
}

const char* kind_to_tag(DataKind k) {
    switch (k) {
        case DataKind::SystemInfo: return "SystemInfo";
        case DataKind::ClickTime: return "ClickTime";
        case DataKind::MouseMoveTime: return "MouseMoveTime";
        case DataKind::Id: return "Id";
        case DataKind::Uuid: return "Uuid";
        case DataKind::Password: return "Password";
        case DataKind::TemporaryPassword: return "TemporaryPassword";
        case DataKind::PermanentPassword: return "PermanentPassword";
        case DataKind::Salt: return "Salt";
        case DataKind::KeyPair: return "KeyPair";
        case DataKind::Config: return "Config";
        case DataKind::Options: return "Options";
        case DataKind::NatTested: return "NatTested";
        case DataKind::ConfirmedKey: return "ConfirmedKey";
        case DataKind::Socks: return "Socks";
        case DataKind::RawMessage: return "RawMessage";
        case DataKind::SyncConfig: return "SyncConfig";
        case DataKind::ClipboardFile: return "ClipboardFile";
        case DataKind::PrivacyModeState: return "PrivacyModeState";
        case DataKind::Theme: return "Theme";
        case DataKind::Language: return "Language";
        case DataKind::DataDir: return "DataDir";
        case DataKind::ControlledSessionCount: return "ControlledSessionCount";
        case DataKind::OnlineStatus: return "OnlineStatus";
        case DataKind::FsRequest: return "FsRequest";
        case DataKind::FsResponse: return "FsResponse";
        case DataKind::PortableService: return "PortableService";
        case DataKind::DrmRequest: return "DrmRequest";
        case DataKind::DrmResponse: return "DrmResponse";
        case DataKind::Close: return "Close";
        case DataKind::Test: return "Test";
        case DataKind::Error: return "Error";
    }
    return "Test";
}

std::optional<DataKind> tag_to_kind(const std::string& t) {
    for (int i = 0; i <= static_cast<int>(DataKind::Error); ++i) {
        const auto k = static_cast<DataKind>(i);
        if (t == kind_to_tag(k)) return k;
    }
    return std::nullopt;
}

}  // namespace

// --- Peer Credentials & Authorization ----------------------------------------

std::optional<PeerCredentials> query_peer_credentials(int fd) {
    if (fd < 0) return std::nullopt;
#if defined(__linux__)
    struct ucred cred{};
    socklen_t len = sizeof(cred);
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0) {
        return std::nullopt;
    }
    PeerCredentials out;
    out.uid = static_cast<uint32_t>(cred.uid);
    out.gid = static_cast<uint32_t>(cred.gid);
    out.pid = static_cast<int32_t>(cred.pid);
    out.exe_path = read_exe_for_pid(out.pid);
    return out;
#elif defined(__APPLE__)
    uid_t uid = 0;
    gid_t gid = 0;
    if (::getpeereid(fd, &uid, &gid) != 0) return std::nullopt;
    PeerCredentials out;
    out.uid = static_cast<uint32_t>(uid);
    out.gid = static_cast<uint32_t>(gid);
    return out;
#else
    return std::nullopt;
#endif
}

PeerAuthResult authorize_peer_fd(int fd, PeerAuthPolicy policy) {
    PeerAuthResult res;
    const auto creds = query_peer_credentials(fd);
    if (!creds.has_value()) {
        if (policy == PeerAuthPolicy::AllowAllLocal) {
            res.allowed = true;
            return res;
        }
        res.allowed = false;
        res.reason = "failed to query peer credentials";
        return res;
    }
    res.creds = *creds;
    if (policy == PeerAuthPolicy::AllowAllLocal) {
        res.allowed = true;
        return res;
    }

#if defined(__linux__) || defined(__APPLE__)
    const uint32_t my_uid = static_cast<uint32_t>(::geteuid());
    if (creds->uid == 0 || creds->uid == my_uid) {
        if (policy == PeerAuthPolicy::SameExecutableOrRoot && creds->uid != 0) {
            const std::string my_exe = read_exe_for_pid(static_cast<int32_t>(::getpid()));
            if (!my_exe.empty() && !creds->exe_path.empty() && creds->exe_path != my_exe) {
                res.allowed = false;
                res.reason = "peer executable mismatch: " + creds->exe_path;
                return res;
            }
        }
        res.allowed = true;
        return res;
    }
    res.allowed = false;
    res.reason = "peer uid " + std::to_string(creds->uid) + " does not match euid " +
                 std::to_string(my_uid);
    return res;
#else
    res.allowed = true;
    return res;
#endif
}

// --- IpcData JSON Serialization ----------------------------------------------

std::string IpcData::to_json() const {
    using namespace hbb_common::json;
    Object map_obj;
    for (const auto& [k, v] : map_val) {
        map_obj.push_back({k, Value(v)});
    }
    Object root{
        {"t", std::string(kind_to_tag(kind))},
        {"s", str_val},
        {"s2", str_val2},
        {"i", int_val},
        {"b", bool_val},
        {"raw", b64_enc(bytes_val)},
        {"m", std::move(map_obj)},
    };
    return dump(Value(std::move(root)));
}

std::optional<IpcData> IpcData::from_json(const std::string& raw) {
    using namespace hbb_common::json;
    try {
        const auto val = parse(raw);
        const auto* obj = val.as_object();
        if (!obj) return std::nullopt;
        IpcData out;
        bool has_tag = false;
        for (const auto& m : *obj) {
            if (m.key == "t" && m.value.as_string()) {
                auto k = tag_to_kind(*m.value.as_string());
                if (!k.has_value()) return std::nullopt;
                out.kind = *k;
                has_tag = true;
            } else if (m.key == "s" && m.value.as_string()) {
                out.str_val = *m.value.as_string();
            } else if (m.key == "s2" && m.value.as_string()) {
                out.str_val2 = *m.value.as_string();
            } else if (m.key == "i" && m.value.as_int()) {
                out.int_val = *m.value.as_int();
            } else if (m.key == "b" && m.value.as_bool()) {
                out.bool_val = *m.value.as_bool();
            } else if (m.key == "raw" && m.value.as_string()) {
                out.bytes_val = b64_dec(*m.value.as_string());
            } else if (m.key == "m" && m.value.as_object()) {
                for (const auto& kv : *m.value.as_object()) {
                    if (kv.value.as_string()) {
                        out.map_val[kv.key] = *kv.value.as_string();
                    }
                }
            }
        }
        return has_tag ? std::optional<IpcData>(std::move(out)) : std::nullopt;
    } catch (...) {
        return std::nullopt;
    }
}

IpcData IpcData::make_id(const std::string& id) {
    IpcData d;
    d.kind = DataKind::Id;
    d.str_val = id;
    return d;
}
IpcData IpcData::make_password(const std::string& pwd) {
    IpcData d;
    d.kind = DataKind::Password;
    d.str_val = pwd;
    return d;
}
IpcData IpcData::make_temporary_password(const std::string& pwd) {
    IpcData d;
    d.kind = DataKind::TemporaryPassword;
    d.str_val = pwd;
    return d;
}
IpcData IpcData::make_options(const std::unordered_map<std::string, std::string>& opts) {
    IpcData d;
    d.kind = DataKind::Options;
    d.map_val = opts;
    return d;
}
IpcData IpcData::make_online_status(int64_t state, bool confirmed) {
    IpcData d;
    d.kind = DataKind::OnlineStatus;
    d.int_val = state;
    d.bool_val = confirmed;
    return d;
}
IpcData IpcData::make_privacy_mode(bool on, const std::string& impl) {
    IpcData d;
    d.kind = DataKind::PrivacyModeState;
    d.bool_val = on;
    d.str_val = impl;
    return d;
}
IpcData IpcData::make_raw_message(const std::vector<uint8_t>& raw) {
    IpcData d;
    d.kind = DataKind::RawMessage;
    d.bytes_val = raw;
    return d;
}
IpcData IpcData::make_error(const std::string& msg) {
    IpcData d;
    d.kind = DataKind::Error;
    d.str_val = msg;
    return d;
}
IpcData IpcData::make_close() {
    IpcData d;
    d.kind = DataKind::Close;
    return d;
}
IpcData IpcData::make_test(const std::string& payload) {
    IpcData d;
    d.kind = DataKind::Test;
    d.str_val = payload;
    return d;
}

// --- IpcConnection & IpcClient -----------------------------------------------

IpcConnection::IpcConnection(parity_tokio_ipc::Connection conn, PeerCredentials creds)
    : conn_(std::move(conn)), creds_(std::move(creds)) {}

bool IpcConnection::send(const IpcData& msg) {
    try {
        const std::string j = msg.to_json();
        const uint32_t len = static_cast<uint32_t>(j.size());
        std::vector<uint8_t> pkt(4 + j.size());
        pkt[0] = static_cast<uint8_t>(len & 0xFF);
        pkt[1] = static_cast<uint8_t>((len >> 8) & 0xFF);
        pkt[2] = static_cast<uint8_t>((len >> 16) & 0xFF);
        pkt[3] = static_cast<uint8_t>((len >> 24) & 0xFF);
        std::memcpy(pkt.data() + 4, j.data(), j.size());
        conn_.write_all(pkt.data(), pkt.size());
        return true;
    } catch (...) {
        return false;
    }
}

namespace {
bool read_exact_conn(parity_tokio_ipc::Connection& conn, uint8_t* dst, size_t len,
                     uint64_t timeout_ms) {
    size_t got = 0;
    while (got < len) {
        if (!conn.wait_readable(static_cast<int>(timeout_ms))) return false;
        const size_t n = conn.read(dst + got, len - got);
        if (n == 0) return false;
        got += n;
    }
    return true;
}
}  // namespace

std::optional<IpcData> IpcConnection::next_timeout(uint64_t timeout_ms) {
    if (conn_.fd() < 0) return std::nullopt;
    try {
        uint8_t hdr[4]{};
        if (!read_exact_conn(conn_, hdr, 4, timeout_ms)) return std::nullopt;
        const uint32_t len = static_cast<uint32_t>(hdr[0]) | (static_cast<uint32_t>(hdr[1]) << 8) |
                             (static_cast<uint32_t>(hdr[2]) << 16) |
                             (static_cast<uint32_t>(hdr[3]) << 24);
        if (len == 0 || len > 16u * 1024u * 1024u) return std::nullopt;
        std::string payload(len, '\0');
        if (!read_exact_conn(conn_, reinterpret_cast<uint8_t*>(payload.data()), len, timeout_ms)) {
            return std::nullopt;
        }
        return IpcData::from_json(payload);
    } catch (...) {
        return std::nullopt;
    }
}

void IpcConnection::close() {
    if (conn_.fd() >= 0) {
        conn_.shutdown();
    }
}
bool IpcConnection::is_open() const { return conn_.fd() >= 0; }

std::optional<IpcConnection> IpcClient::connect(const std::string& path, uint64_t timeout_ms) {
    try {
        auto conn = parity_tokio_ipc::Endpoint::connect(path, timeout_ms);
        PeerCredentials creds;
        if (auto c = query_peer_credentials(conn.fd())) creds = *c;
        return IpcConnection(std::move(conn), std::move(creds));
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<IpcData> IpcClient::request(const std::string& path, const IpcData& req,
                                          uint64_t timeout_ms) {
    auto conn = connect(path, timeout_ms);
    if (!conn.has_value()) return std::nullopt;
    if (!conn->send(req)) return std::nullopt;
    return conn->next_timeout(timeout_ms);
}

// --- IpcServer ---------------------------------------------------------------

struct IpcServer::Impl {
    PeerAuthPolicy policy = PeerAuthPolicy::SameUserOrRoot;
    std::string path;
    std::unique_ptr<parity_tokio_ipc::Incoming> incoming;
    Handler handler;
    std::atomic<bool> running{false};
    std::atomic<uint64_t> handled{0};
    std::atomic<uint64_t> rejected{0};
    std::thread accept_thread;
    std::mutex workers_mu;
    std::vector<std::thread> workers;

    void stop() {
        running.store(false, std::memory_order_release);
        if (incoming && incoming->fd() >= 0) {
            ::shutdown(incoming->fd(), SHUT_RDWR);
        }
        if (accept_thread.joinable()) accept_thread.join();
        std::vector<std::thread> to_join;
        {
            std::lock_guard<std::mutex> lk(workers_mu);
            to_join.swap(workers);
        }
        for (auto& w : to_join) {
            if (w.joinable()) w.join();
        }
        incoming.reset();
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
    }
};

IpcServer::IpcServer(PeerAuthPolicy policy) : impl_(std::make_unique<Impl>()) {
    impl_->policy = policy;
}

IpcServer::~IpcServer() { stop(); }

bool IpcServer::start(const std::string& path, Handler handler) {
    stop();
    try {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        parity_tokio_ipc::Endpoint ep(path);
        auto inc = std::make_unique<parity_tokio_ipc::Incoming>(ep.incoming());
        impl_->incoming = std::move(inc);
        impl_->path = path;
        impl_->handler = std::move(handler);
        impl_->running.store(true, std::memory_order_release);

        impl_->accept_thread = std::thread([this]() {
            while (impl_->running.load(std::memory_order_acquire)) {
                const int lfd = impl_->incoming ? impl_->incoming->fd() : -1;
                if (lfd < 0) break;
#if defined(__linux__) || defined(__APPLE__)
                pollfd pfd{lfd, POLLIN, 0};
                if (::poll(&pfd, 1, 50) <= 0) continue;
#endif
                try {
                    auto conn = impl_->incoming->next();
                    const auto auth = authorize_peer_fd(conn.fd(), impl_->policy);
                    if (!auth.allowed) {
                        ++impl_->rejected;
                        conn.shutdown();
                        continue;
                    }
                    auto shared_conn =
                        std::make_shared<IpcConnection>(std::move(conn), auth.creds);
                    std::lock_guard<std::mutex> lk(impl_->workers_mu);
                    impl_->workers.emplace_back([this, shared_conn]() {
                        while (impl_->running.load(std::memory_order_acquire) &&
                               shared_conn->is_open()) {
                            auto req = shared_conn->next_timeout(200);
                            if (!req.has_value()) {
                                if (!impl_->running.load(std::memory_order_acquire)) break;
                                continue;
                            }
                            if (req->kind == DataKind::Close) break;
                            ++impl_->handled;
                            if (impl_->handler) {
                                auto resp = impl_->handler(*req, shared_conn->peer_credentials());
                                if (resp.has_value()) {
                                    if (!shared_conn->send(*resp)) break;
                                }
                            }
                        }
                        shared_conn->close();
                    });
                } catch (...) {
                    if (!impl_->running.load(std::memory_order_acquire)) break;
                }
            }
        });
        return true;
    } catch (...) {
        return false;
    }
}

void IpcServer::stop() { impl_->stop(); }
bool IpcServer::is_running() const { return impl_->running.load(std::memory_order_acquire); }
std::string IpcServer::endpoint() const { return impl_->path; }
uint64_t IpcServer::handled_requests() const { return impl_->handled.load(std::memory_order_acquire); }
uint64_t IpcServer::rejected_peers() const { return impl_->rejected.load(std::memory_order_acquire); }

// --- Default Service IPC Handler ---------------------------------------------

IpcServer::Handler make_default_service_ipc_handler() {
    return [](const IpcData& req, const PeerCredentials& /*peer*/) -> std::optional<IpcData> {
        switch (req.kind) {
            case DataKind::Id:
                if (!req.str_val.empty()) {
                    hbb_common::Config::set_id(req.str_val);
                }
                return IpcData::make_id(hbb_common::Config::get_id());
            case DataKind::TemporaryPassword:
                if (req.bool_val) {
                    hbb_common::update_temporary_password();
                }
                return IpcData::make_temporary_password(hbb_common::temporary_password());
            case DataKind::PermanentPassword:
                if (!req.str_val.empty()) {
                    (void)hbb_common::set_permanent_password(req.str_val);
                }
                return IpcData::make_password(
                    hbb_common::has_permanent_password() ? "set" : "");
            case DataKind::Options:
                if (!req.map_val.empty()) {
                    hbb_common::Config2::set_options(req.map_val);
                }
                return IpcData::make_options(hbb_common::Config2::get_options());
            case DataKind::OnlineStatus:
                return IpcData::make_online_status(hbb_common::get_online_state(),
                                                   hbb_common::Config::get_key_confirmed());
            case DataKind::PrivacyModeState: {
                const auto st = privacy_mode::PrivacyModeManager::instance().status();
                return IpcData::make_privacy_mode(st.active, st.active_impl);
            }
            case DataKind::Test:
                return IpcData::make_test("pong:" + req.str_val);
            default:
                return IpcData::make_error("unsupported IPC request");
        }
    };
}

}  // namespace rustdesk::ipc
