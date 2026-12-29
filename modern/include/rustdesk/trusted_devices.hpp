// SPDX-License-Identifier: AGPL-3.0-only
// trusted_devices.hpp — translation of modern src/trusted_devices/ (mod, authority, policy, storage, host, client, legacy, management, config; commit 8cf2266).
#pragma once

#include <hbb_common/config.hpp>
#include <hbb_common/json.hpp>
#include <message.pb.h>

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rustdesk::trusted_devices {

inline constexpr size_t kTokenBytes = 32;
inline constexpr size_t kMaxRecords = 128;
inline constexpr uint32_t kDefaultDays = 90;
inline constexpr uint32_t kNeverExpire = 0;
inline constexpr int64_t kDayMillis = 24LL * 60 * 60 * 1000;
inline constexpr uint32_t kLegacyDays = 90;

using Digest = std::array<uint8_t, kTokenBytes>;

struct UnavailableError : std::runtime_error {
    explicit UnavailableError(const std::string& msg) : std::runtime_error(msg) {}
};

struct DeviceInfo {
    int64_t time = 0;
    std::optional<int64_t> expires_at;
    std::string id;
    std::string name;
    std::string platform;

    bool operator==(const DeviceInfo&) const = default;
};

struct Record {
    Digest verifier{};
    DeviceInfo info;
    bool legacy = false;
    std::optional<Digest> origin;

    Digest id() const;
    bool current(int64_t now) const;
};

struct Ticket {
    Digest scope{};
    Digest generation{};
};

struct Grants {
    std::optional<Digest> scope;
    Digest generation{};
    std::vector<Record> records;

    bool matches_scope(const Digest& s) const;
    void revoke(std::optional<Digest> new_scope);
    Ticket begin(const Digest& s) const;
    void check_ticket(const Ticket& ticket) const;
    bool verify_digest(const Ticket& ticket, const std::optional<Digest>& verifier, int64_t now) const;
    void enroll_digest(const Ticket& ticket, const Digest& verifier, DeviceInfo info);
    bool cleanup(int64_t now);

    // Legacy migration helpers (legacy.rs parity)
    bool verify_legacy(const Ticket& ticket, const std::optional<Digest>& verifier, int64_t now) const;
    const Record* migration_source(const Ticket& ticket, const Digest& verifier, int64_t now) const;
    void migrate(const Ticket& ticket, const Digest& legacy_verifier, const Digest& new_verifier, int64_t now);
    bool confirm_migration(const Digest& verifier);

    std::string to_json() const;
    static Grants from_json(const std::string& text);
};

// Hashing & CSPRNG utilities
std::optional<Digest> token_verifier(const std::vector<uint8_t>& token);
Digest sha256_bytes(const uint8_t* data, size_t len);
Digest random_token();
bool constant_time_eq(const Digest& a, const Digest& b);

// Policy helpers (policy.rs parity)
namespace policy {
uint32_t days(const std::unordered_map<std::string, std::string>& options);
int64_t expires_at(int64_t time_ms, uint32_t validity_days);
bool update_expiration(Grants& grants, uint32_t validity_days, int64_t now);
}  // namespace policy

// Legacy HWID verifier and JSON import (legacy.rs parity)
namespace legacy {
std::optional<Digest> verifier(const std::vector<uint8_t>& hwid, const DeviceInfo& info);
void import_legacy(Grants& grants,
                   const std::string& encrypted_value,
                   const Digest& current_scope,
                   uint32_t validity_days,
                   bool first_store,
                   int64_t now);
}  // namespace legacy

// Encrypted grants store (storage.rs parity)
class GrantsStore {
public:
    explicit GrantsStore(std::function<std::pair<std::string, std::string>()> reader = nullptr,
                         std::function<void(const std::string&)> writer = nullptr);

    bool exists() const;
    Grants read(const std::optional<Digest>& scope_for_legacy = std::nullopt,
                uint32_t validity_days = kDefaultDays) const;
    void write(const Grants& grants) const;

    static std::string encode_encrypted(const Grants& grants);
    static Grants decode_encrypted(const std::string& value);

private:
    std::function<std::pair<std::string, std::string>()> reader_;
    std::function<void(const std::string&)> writer_;
};

// Authority & management operations (authority.rs & management.rs parity)
namespace authority {

enum class RequestKind { List, Clear, Remove, Renew };

struct Request {
    RequestKind kind = RequestKind::List;
    std::vector<Digest> record_ids;
};

struct Response {
    bool is_devices = false;
    std::string devices_json;
};

enum class CredentialKind { Token, Legacy };

struct Credential {
    CredentialKind kind = CredentialKind::Token;
    Digest verifier{};
};

struct SettingsSnapshot {
    Digest scope{};
    std::optional<Digest> h1;
    std::string salt;
    std::string totp;
    bool enabled = false;
    uint32_t validity_days = kDefaultDays;

    static SettingsSnapshot compute(const std::optional<Digest>& h1,
                                    const std::string& salt,
                                    const std::string& totp,
                                    bool enabled,
                                    uint32_t validity_days);
    void verify_password(const std::vector<uint8_t>& proof_password,
                         const std::string& proof_challenge,
                         const std::string& proof_salt) const;
};

std::pair<Ticket, std::optional<Credential>> begin_session(
    GrantsStore& store,
    const SettingsSnapshot& settings,
    const Digest& scope,
    const std::optional<Digest>& verifier,
    const std::optional<Digest>& legacy_verifier,
    int64_t now);

Response handle_request(GrantsStore& store,
                        const SettingsSnapshot& settings,
                        const Request& req,
                        int64_t now);

}  // namespace authority

// Host-side login proof & enrollment attempt (host.rs parity)
namespace host {

struct LoginProof {
    std::vector<uint8_t> password;
    std::string challenge;
    std::string salt;
    std::vector<uint8_t> token;
    std::optional<Digest> legacy;
    bool supports_v2 = false;

    static LoginProof from_login(hbb::LoginRequest& request, const hbb::Hash& hash);
};

class Attempt {
public:
    Attempt(Ticket ticket, std::optional<authority::Credential> credential, bool enroll)
        : ticket_(std::move(ticket)), credential_(std::move(credential)), enroll_(enroll) {}

    bool enroll() const { return enroll_; }
    void set_enroll(bool v) { enroll_ = v; }
    const Ticket& ticket() const { return ticket_; }
    const std::optional<authority::Credential>& credential() const { return credential_; }

    void check(GrantsStore& store, const authority::SettingsSnapshot& settings, int64_t now) const;
    std::vector<uint8_t> finish(GrantsStore& store,
                                const authority::SettingsSnapshot& settings,
                                DeviceInfo info,
                                int64_t now) const;

private:
    Ticket ticket_;
    std::optional<authority::Credential> credential_;
    bool enroll_ = false;
};

}  // namespace host

// Client-side issuer-bound encrypted credentials & handshake session (client.rs parity)
namespace client {

struct Issuer {
    std::string ns;
    std::optional<Digest> public_key;

    bool operator==(const Issuer&) const = default;
};

class Credentials {
public:
    static Credentials direct_ip(const std::string& peer_id);
    static Credentials create(const std::string& peer_id,
                              const std::string& ns,
                              const std::vector<uint8_t>& public_key);

    std::optional<std::vector<uint8_t>> decode_stored(const std::string& value) const;
    std::string encode_stored(const std::vector<uint8_t>& token) const;

    const std::string& peer_id() const { return peer_id_; }
    const Issuer& issuer() const { return issuer_; }

private:
    Credentials(std::string peer_id, Issuer issuer)
        : peer_id_(std::move(peer_id)), issuer_(std::move(issuer)) {}

    std::string peer_id_;
    Issuer issuer_;
};

class Session {
public:
    explicit Session(std::optional<Credentials> creds = std::nullopt,
                     std::function<std::string(const std::string&)> load_fn = nullptr,
                     std::function<void(const std::string&, const std::string&, const hbb_common::PeerInfoSerde&)> save_fn = nullptr);

    hbb::Message login(hbb::Message message);
    hbb::Message outgoing(hbb::Message message);
    bool response(const hbb::LoginResponse& resp);

    bool supported() const { return supported_; }
    bool requested() const { return requested_; }

private:
    std::optional<Credentials> credentials_;
    std::function<std::string(const std::string&)> load_fn_;
    std::function<void(const std::string&, const std::string&, const hbb_common::PeerInfoSerde&)> save_fn_;
    bool supported_ = false;
    bool requested_ = false;
    bool legacy_ = false;
};

}  // namespace client

}  // namespace rustdesk::trusted_devices
