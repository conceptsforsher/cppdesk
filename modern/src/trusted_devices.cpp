// SPDX-License-Identifier: AGPL-3.0-only
// trusted_devices.cpp — translation of modern src/trusted_devices/ (commit 8cf2266).
#include <rustdesk/trusted_devices.hpp>

#include <base/config/keys.hpp>
#include <hbb_common/lib.hpp>
#include <hbb_common/password_security.hpp>

#include <openssl/evp.h>
#include <sodium.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <mutex>
#include <set>

namespace rustdesk::trusted_devices {

namespace {

constexpr const char* kEncryptionVersion = "00";
std::mutex g_grants_lock;

void ensure_sodium() {
    static const bool ok = (sodium_init() >= 0);
    if (!ok) throw std::runtime_error("Could not initialize secure random generation");
}

std::string b64_encode(const std::vector<uint8_t>& data) {
    ensure_sodium();
    const size_t max_len = sodium_base64_ENCODED_LEN(data.size(), sodium_base64_VARIANT_ORIGINAL);
    std::string out(max_len, '\0');
    sodium_bin2base64(out.data(), out.size(), data.data(), data.size(), sodium_base64_VARIANT_ORIGINAL);
    out.resize(std::strlen(out.c_str()));
    return out;
}

std::vector<uint8_t> b64_decode(const std::string& encoded) {
    ensure_sodium();
    std::vector<uint8_t> out(encoded.size());
    size_t bin_len = 0;
    if (sodium_base642bin(out.data(), out.size(), encoded.c_str(), encoded.size(),
                          nullptr, &bin_len, nullptr, sodium_base64_VARIANT_ORIGINAL) != 0) {
        throw std::runtime_error("Invalid base64 in trusted-device store");
    }
    out.resize(bin_len);
    return out;
}

hbb_common::json::Array bytes_to_json(const uint8_t* p, size_t n) {
    hbb_common::json::Array arr;
    arr.reserve(n);
    for (size_t i = 0; i < n; ++i) arr.emplace_back(static_cast<uint64_t>(p[i]));
    return arr;
}

std::vector<uint8_t> json_to_bytes(const hbb_common::json::Value& v) {
    const auto* arr = v.as_array();
    if (!arr) throw std::runtime_error("Expected byte array in trusted-device JSON");
    std::vector<uint8_t> out;
    out.reserve(arr->size());
    for (const auto& item : *arr) {
        const auto u = item.as_u64();
        if (!u || *u > 255) throw std::runtime_error("Invalid byte in trusted-device JSON");
        out.push_back(static_cast<uint8_t>(*u));
    }
    return out;
}

Digest json_to_digest(const hbb_common::json::Value& v) {
    auto b = json_to_bytes(v);
    if (b.size() != kTokenBytes) throw std::runtime_error("Invalid digest length in JSON");
    Digest d{};
    std::memcpy(d.data(), b.data(), kTokenBytes);
    return d;
}

const hbb_common::json::Value* find_key(const hbb_common::json::Object& obj, const std::string& k) {
    for (const auto& m : obj) {
        if (m.key == k) return &m.value;
    }
    return nullptr;
}

hbb_common::json::Object device_info_to_json(const DeviceInfo& info) {
    hbb_common::json::Object obj{
        {"time", info.time},
        {"id", info.id},
        {"name", info.name},
        {"platform", info.platform},
    };
    if (info.expires_at.has_value()) {
        obj.push_back({"expires_at", *info.expires_at});
    } else {
        obj.push_back({"expires_at", nullptr});
    }
    return obj;
}

DeviceInfo device_info_from_json(const hbb_common::json::Object& obj) {
    DeviceInfo info;
    if (const auto* v = find_key(obj, "time"); v && v->as_i64()) info.time = *v->as_i64();
    if (const auto* v = find_key(obj, "expires_at"); v && v->as_i64()) info.expires_at = *v->as_i64();
    if (const auto* v = find_key(obj, "id"); v && v->as_string()) info.id = *v->as_string();
    if (const auto* v = find_key(obj, "name"); v && v->as_string()) info.name = *v->as_string();
    if (const auto* v = find_key(obj, "platform"); v && v->as_string()) info.platform = *v->as_string();
    return info;
}

}  // namespace

Digest sha256_bytes(const uint8_t* data, size_t len) {
    Digest out{};
    unsigned int out_len = 0;
    if (EVP_Digest(data, len, out.data(), &out_len, EVP_sha256(), nullptr) != 1 || out_len != kTokenBytes) {
        throw std::runtime_error("EVP_Digest SHA-256 failed");
    }
    return out;
}

std::optional<Digest> token_verifier(const std::vector<uint8_t>& token) {
    if (token.size() != kTokenBytes) return std::nullopt;
    return sha256_bytes(token.data(), token.size());
}

Digest random_token() {
    ensure_sodium();
    Digest out{};
    randombytes_buf(out.data(), out.size());
    return out;
}

bool constant_time_eq(const Digest& a, const Digest& b) {
    return sodium_memcmp(a.data(), b.data(), kTokenBytes) == 0;
}

// --- Record & Grants --------------------------------------------------------

Digest Record::id() const {
    const Digest& src = origin.has_value() ? *origin : verifier;
    return sha256_bytes(src.data(), src.size());
}

bool Record::current(int64_t now) const {
    if (now < info.time) return false;
    if (!info.expires_at.has_value()) return false;
    const int64_t exp = *info.expires_at;
    return exp == 0 || now < exp;
}

bool Grants::matches_scope(const Digest& s) const {
    return scope.has_value() && constant_time_eq(*scope, s);
}

void Grants::revoke(std::optional<Digest> new_scope) {
    generation = random_token();
    records.clear();
    scope = std::move(new_scope);
}

Ticket Grants::begin(const Digest& s) const {
    if (!matches_scope(s)) {
        throw std::runtime_error(
            "Trusted-device authentication settings changed; reconnect and authenticate again");
    }
    return Ticket{s, generation};
}

void Grants::check_ticket(const Ticket& ticket) const {
    if (!matches_scope(ticket.scope) || !constant_time_eq(generation, ticket.generation)) {
        throw std::runtime_error(
            "Trusted-device authorization was revoked; reconnect and authenticate again");
    }
}

bool Grants::verify_digest(const Ticket& ticket,
                           const std::optional<Digest>& verifier,
                           int64_t now) const {
    check_ticket(ticket);
    if (!verifier.has_value()) return false;
    return std::any_of(records.begin(), records.end(), [&](const Record& r) {
        return !r.legacy && r.current(now) && constant_time_eq(r.verifier, *verifier);
    });
}

void Grants::enroll_digest(const Ticket& ticket, const Digest& verifier, DeviceInfo info) {
    check_ticket(ticket);
    if (!info.id.empty()) {
        records.erase(std::remove_if(records.begin(), records.end(),
                                     [&](const Record& r) { return r.info.id == info.id; }),
                      records.end());
    }
    const int64_t now = info.time;
    records.push_back(Record{verifier, std::move(info), false, std::nullopt});
    cleanup(now);
}

bool Grants::cleanup(int64_t now) {
    const size_t prev = records.size();
    records.erase(std::remove_if(records.begin(), records.end(),
                                 [&](const Record& r) { return !r.current(now); }),
                  records.end());
    std::stable_sort(records.begin(), records.end(),
                     [](const Record& a, const Record& b) { return a.info.time < b.info.time; });
    size_t v2_count = 0;
    for (const auto& r : records) {
        if (!r.legacy) ++v2_count;
    }
    size_t excess = (v2_count > kMaxRecords) ? (v2_count - kMaxRecords) : 0;
    if (excess > 0) {
        records.erase(std::remove_if(records.begin(), records.end(),
                                     [&](const Record& r) {
                                         if (!r.legacy && excess > 0) {
                                             --excess;
                                             return true;
                                         }
                                         return false;
                                     }),
                      records.end());
    }
    return records.size() != prev;
}

bool Grants::verify_legacy(const Ticket& ticket,
                           const std::optional<Digest>& verifier,
                           int64_t now) const {
    check_ticket(ticket);
    if (!verifier.has_value()) return false;
    return std::any_of(records.begin(), records.end(), [&](const Record& r) {
        return r.legacy && r.current(now) && constant_time_eq(r.verifier, *verifier);
    });
}

const Record* Grants::migration_source(const Ticket& ticket,
                                       const Digest& verifier,
                                       int64_t now) const {
    check_ticket(ticket);
    for (const auto& r : records) {
        if (!r.current(now)) continue;
        if (r.legacy && constant_time_eq(r.verifier, verifier)) return &r;
        if (r.origin.has_value() && constant_time_eq(*r.origin, verifier)) return &r;
    }
    return nullptr;
}

void Grants::migrate(const Ticket& ticket,
                     const Digest& legacy_verifier,
                     const Digest& new_verifier,
                     int64_t now) {
    const Record* src = migration_source(ticket, legacy_verifier, now);
    if (!src) throw std::runtime_error("Legacy trusted device expired or was revoked");
    DeviceInfo info = src->info;
    info.time = now;
    records.push_back(Record{new_verifier, std::move(info), false, legacy_verifier});
    cleanup(now);
}

bool Grants::confirm_migration(const Digest& verifier) {
    std::optional<Digest> found_origin;
    for (const auto& r : records) {
        if (!r.legacy && constant_time_eq(r.verifier, verifier) && r.origin.has_value()) {
            found_origin = r.origin;
            break;
        }
    }
    if (!found_origin.has_value()) return false;
    const size_t prev = records.size();
    records.erase(std::remove_if(records.begin(), records.end(),
                                 [&](const Record& r) {
                                     return r.legacy && constant_time_eq(r.verifier, *found_origin);
                                 }),
                  records.end());
    return records.size() != prev;
}

std::string Grants::to_json() const {
    hbb_common::json::Array recs;
    recs.reserve(records.size());
    for (const auto& r : records) {
        hbb_common::json::Object ro{
            {"verifier", bytes_to_json(r.verifier.data(), r.verifier.size())},
            {"info", device_info_to_json(r.info)},
            {"legacy", r.legacy},
        };
        if (r.origin.has_value()) {
            ro.push_back({"origin", bytes_to_json(r.origin->data(), r.origin->size())});
        }
        recs.emplace_back(std::move(ro));
    }
    hbb_common::json::Object root;
    if (scope.has_value()) {
        root.push_back({"scope", bytes_to_json(scope->data(), scope->size())});
    } else {
        root.push_back({"scope", nullptr});
    }
    root.push_back({"generation", bytes_to_json(generation.data(), generation.size())});
    root.push_back({"records", std::move(recs)});
    return hbb_common::json::dump(hbb_common::json::Value(std::move(root)));
}

Grants Grants::from_json(const std::string& text) {
    const auto val = hbb_common::json::parse(text);
    const auto* root = val.as_object();
    if (!root) throw std::runtime_error("Invalid trusted-device grants JSON");
    Grants g;
    if (const auto* s = find_key(*root, "scope"); s && !s->is_null()) g.scope = json_to_digest(*s);
    if (const auto* gen = find_key(*root, "generation")) g.generation = json_to_digest(*gen);
    if (const auto* recs = find_key(*root, "records"); recs && recs->as_array()) {
        for (const auto& item : *recs->as_array()) {
            const auto* ro = item.as_object();
            if (!ro) throw std::runtime_error("Invalid record in trusted-device grants");
            Record r;
            const auto* vf = find_key(*ro, "verifier");
            const auto* inf = find_key(*ro, "info");
            if (!vf || !inf || !inf->as_object()) {
                throw std::runtime_error("Missing fields in trusted-device record");
            }
            r.verifier = json_to_digest(*vf);
            r.info = device_info_from_json(*inf->as_object());
            if (const auto* lg = find_key(*ro, "legacy"); lg && lg->as_bool()) r.legacy = *lg->as_bool();
            if (const auto* orig = find_key(*ro, "origin"); orig && !orig->is_null()) {
                r.origin = json_to_digest(*orig);
            }
            g.records.push_back(std::move(r));
        }
    }
    return g;
}

// --- Policy -----------------------------------------------------------------

namespace policy {

uint32_t days(const std::unordered_map<std::string, std::string>& options) {
    auto it = options.find(base::config::keys::OPTION_TRUSTED_DEVICE_EXPIRATION);
    if (it == options.end() || it->second.empty() || it->second == "90") return kDefaultDays;
    if (it->second == "1") return 1;
    if (it->second == "7") return 7;
    if (it->second == "30") return 30;
    if (it->second == "0") return kNeverExpire;
    return kDefaultDays;
}

int64_t expires_at(int64_t time_ms, uint32_t validity_days) {
    if (validity_days == kNeverExpire) return 0;
    const int64_t delta = static_cast<int64_t>(validity_days) * kDayMillis;
    if (time_ms > std::numeric_limits<int64_t>::max() - delta) {
        return std::numeric_limits<int64_t>::max();
    }
    return time_ms + delta;
}

bool update_expiration(Grants& grants, uint32_t validity_days, int64_t now) {
    bool changed = grants.cleanup(now);
    const int64_t expiry = expires_at(now, validity_days);
    for (auto& record : grants.records) {
        if (!record.info.expires_at.has_value()) continue;
        const int64_t prev = *record.info.expires_at;
        const int64_t next = (expiry == 0 || prev == 0) ? expiry : std::min(prev, expiry);
        if (next != prev) {
            record.info.expires_at = next;
            changed = true;
        }
    }
    return changed;
}

}  // namespace policy

// --- Legacy -----------------------------------------------------------------

namespace legacy {

std::optional<Digest> verifier(const std::vector<uint8_t>& hwid, const DeviceInfo& info) {
    if (hwid.empty()) return std::nullopt;
    hbb_common::json::Array tuple{
        bytes_to_json(hwid.data(), hwid.size()),
        info.id,
        info.name,
        info.platform,
    };
    const std::string payload = hbb_common::json::dump(hbb_common::json::Value(std::move(tuple)));
    return sha256_bytes(reinterpret_cast<const uint8_t*>(payload.data()), payload.size());
}

void import_legacy(Grants& grants,
                   const std::string& encrypted_value,
                   const Digest& current_scope,
                   uint32_t validity_days,
                   bool first_store,
                   int64_t now) {
    if (first_store) {
        grants.revoke(current_scope);
    }
    if (!grants.matches_scope(current_scope)) return;

    const auto [plaintext, decrypted, _] =
        hbb_common::decrypt_str_or_original(encrypted_value, kEncryptionVersion);
    if (!decrypted) throw std::runtime_error("Could not decrypt legacy trusted devices");
    const auto val = hbb_common::json::parse(plaintext);
    const auto* arr = val.as_array();
    if (!arr) throw std::runtime_error("Invalid legacy trusted devices");
    for (const auto& item : *arr) {
        const auto* obj = item.as_object();
        if (!obj) continue;
        const auto* hwid_val = find_key(*obj, "hwid");
        if (!hwid_val) continue;
        const auto hwid = json_to_bytes(*hwid_val);
        DeviceInfo info = device_info_from_json(*obj);
        const auto vf = verifier(hwid, info);
        if (!vf.has_value()) continue;
        if (!info.expires_at.has_value()) {
            info.expires_at = policy::expires_at(info.time, kLegacyDays);
        }
        Record rec{*vf, std::move(info), true, std::nullopt};
        const Digest rid = rec.id();
        const bool dup = std::any_of(grants.records.begin(), grants.records.end(),
                                     [&](const Record& old) { return old.id() == rid; });
        if (rec.current(now) && !dup) {
            grants.records.push_back(std::move(rec));
        }
    }
    policy::update_expiration(grants, validity_days, now);
}

}  // namespace legacy

// --- GrantsStore ------------------------------------------------------------

GrantsStore::GrantsStore(std::function<std::pair<std::string, std::string>()> reader,
                         std::function<void(const std::string&)> writer)
    : reader_(std::move(reader)), writer_(std::move(writer)) {}

std::string GrantsStore::encode_encrypted(const Grants& grants) {
    const std::string plain = grants.to_json();
    std::vector<uint8_t> plain_bytes(plain.begin(), plain.end());
    const auto ct = hbb_common::symmetric_crypt(plain_bytes, true);
    if (!ct.has_value()) throw std::runtime_error("Could not encrypt trusted-device grants");
    return std::string(kEncryptionVersion) + b64_encode(*ct);
}

Grants GrantsStore::decode_encrypted(const std::string& value) {
    if (value.empty()) return Grants{};
    if (!value.starts_with(kEncryptionVersion)) {
        throw std::runtime_error("Invalid encrypted trusted-device grants");
    }
    const auto ct = b64_decode(value.substr(std::strlen(kEncryptionVersion)));
    const auto plain = hbb_common::symmetric_crypt(ct, false);
    if (!plain.has_value()) throw std::runtime_error("Could not decrypt trusted-device grants");
    return Grants::from_json(std::string(plain->begin(), plain->end()));
}

bool GrantsStore::exists() const {
    std::lock_guard<std::mutex> lk(g_grants_lock);
    if (!reader_) return false;
    const auto [v2, leg] = reader_();
    return !v2.empty() || !leg.empty();
}

Grants GrantsStore::read(const std::optional<Digest>& scope_for_legacy,
                         uint32_t validity_days) const {
    std::lock_guard<std::mutex> lk(g_grants_lock);
    if (!reader_) return Grants{};
    const auto [v2, leg] = reader_();
    Grants grants;
    try {
        grants = decode_encrypted(v2);
    } catch (...) {
        if (writer_) writer_("");
        return Grants{};
    }
    if (!leg.empty() && scope_for_legacy.has_value()) {
        legacy::import_legacy(grants, leg, *scope_for_legacy, validity_days, v2.empty(),
                              hbb_common::get_time());
        if (writer_) writer_(encode_encrypted(grants));
    }
    return grants;
}

void GrantsStore::write(const Grants& grants) const {
    std::lock_guard<std::mutex> lk(g_grants_lock);
    if (writer_) writer_(encode_encrypted(grants));
}

// --- Authority & Host -------------------------------------------------------

namespace authority {

SettingsSnapshot SettingsSnapshot::compute(const std::optional<Digest>& h1,
                                           const std::string& salt,
                                           const std::string& totp,
                                           bool enabled,
                                           uint32_t validity_days) {
    hbb_common::json::Array tuple;
    if (h1.has_value()) tuple.emplace_back(bytes_to_json(h1->data(), h1->size()));
    else tuple.emplace_back(nullptr);
    tuple.emplace_back(salt);
    tuple.emplace_back(totp);
    tuple.emplace_back(enabled);
    const std::string encoded = hbb_common::json::dump(hbb_common::json::Value(std::move(tuple)));
    return SettingsSnapshot{
        sha256_bytes(reinterpret_cast<const uint8_t*>(encoded.data()), encoded.size()),
        h1,
        salt,
        totp,
        enabled,
        validity_days,
    };
}

void SettingsSnapshot::verify_password(const std::vector<uint8_t>& proof_password,
                                       const std::string& proof_challenge,
                                       const std::string& proof_salt) const {
    if (!h1.has_value()) {
        throw std::runtime_error("Permanent password is unavailable for trusted devices");
    }
    std::vector<uint8_t> material(h1->begin(), h1->end());
    material.insert(material.end(), proof_challenge.begin(), proof_challenge.end());
    const Digest expected = sha256_bytes(material.data(), material.size());
    if (salt != proof_salt || proof_password.size() != kTokenBytes ||
        sodium_memcmp(expected.data(), proof_password.data(), kTokenBytes) != 0) {
        throw std::runtime_error(
            "Trusted-device password configuration changed; reconnect and authenticate again");
    }
}

namespace {

Grants load_synchronized_grants(GrantsStore& store, const SettingsSnapshot& settings, int64_t now) {
    const bool had_store = store.exists();
    Grants grants = store.read(settings.scope, settings.validity_days);
    if (!had_store) {
        grants.revoke(settings.scope);
        store.write(grants);
    } else if (!grants.matches_scope(settings.scope)) {
        throw UnavailableError("Trusted-device grants are out of sync; restart the host to synchronize");
    }
    if (grants.cleanup(now)) {
        store.write(grants);
    }
    return grants;
}

}  // namespace

std::pair<Ticket, std::optional<Credential>> begin_session(
    GrantsStore& store,
    const SettingsSnapshot& settings,
    const Digest& scope,
    const std::optional<Digest>& verifier,
    const std::optional<Digest>& legacy_verifier,
    int64_t now) {
    if (!settings.enabled || settings.totp.empty()) {
        throw std::runtime_error("Trusted devices require two-factor authentication to be enabled");
    }
    if (!constant_time_eq(scope, settings.scope)) {
        throw std::runtime_error(
            "Trusted-device authentication settings changed; reconnect and authenticate again");
    }
    Grants grants = load_synchronized_grants(store, settings, now);
    const Ticket ticket = grants.begin(scope);
    bool changed = false;
    std::optional<Credential> cred;
    if (grants.verify_digest(ticket, verifier, now)) {
        if (verifier.has_value()) changed = grants.confirm_migration(*verifier);
        cred = Credential{CredentialKind::Token, *verifier};
    } else if (grants.verify_legacy(ticket, legacy_verifier, now)) {
        cred = Credential{CredentialKind::Legacy, *legacy_verifier};
    }
    if (changed) store.write(grants);
    return {ticket, cred};
}

Response handle_request(GrantsStore& store,
                        const SettingsSnapshot& settings,
                        const Request& req,
                        int64_t now) {
    if (req.kind == RequestKind::Clear) {
        if (store.exists()) {
            Grants grants;
            grants.revoke(settings.scope);
            store.write(grants);
        }
        return Response{false, {}};
    }
    if (req.kind == RequestKind::List) {
        if (!store.exists()) return Response{true, R"({"devices":[]})"};
        Grants grants = load_synchronized_grants(store, settings, now);
        std::set<Digest> seen;
        hbb_common::json::Array arr;
        for (const auto& r : grants.records) {
            const Digest rid = r.id();
            if (!r.current(now) || !seen.insert(rid).second) continue;
            auto obj = device_info_to_json(r.info);
            obj.insert(obj.begin(), {"record_id", bytes_to_json(rid.data(), rid.size())});
            arr.emplace_back(std::move(obj));
        }
        hbb_common::json::Object root{{"devices", std::move(arr)}};
        return Response{true, hbb_common::json::dump(hbb_common::json::Value(std::move(root)))};
    }
    if (req.kind == RequestKind::Remove) {
        Grants grants = store.read(settings.scope, settings.validity_days);
        const size_t prev = grants.records.size();
        grants.records.erase(std::remove_if(grants.records.begin(), grants.records.end(),
                                            [&](const Record& r) {
                                                const Digest rid = r.id();
                                                return std::find(req.record_ids.begin(),
                                                                 req.record_ids.end(), rid) !=
                                                       req.record_ids.end();
                                            }),
                             grants.records.end());
        if (grants.records.size() != prev) store.write(grants);
        return Response{false, {}};
    }
    // Renew
    if (req.record_ids.empty()) {
        throw std::runtime_error("Select at least one trusted device");
    }
    if (!settings.enabled || settings.totp.empty()) {
        throw std::runtime_error("Trusted devices require two-factor authentication to be enabled");
    }
    if (settings.validity_days == kNeverExpire) {
        throw std::runtime_error("Trusted devices are configured to never expire");
    }
    Grants grants = load_synchronized_grants(store, settings, now);
    for (const auto& rid : req.record_ids) {
        const bool exists = std::any_of(grants.records.begin(), grants.records.end(),
                                        [&](const Record& r) { return r.id() == rid && r.current(now); });
        if (!exists) {
            throw std::runtime_error("Trusted device expired or was revoked; refresh the list");
        }
    }
    const int64_t new_exp = policy::expires_at(now, settings.validity_days);
    for (auto& r : grants.records) {
        if (std::find(req.record_ids.begin(), req.record_ids.end(), r.id()) != req.record_ids.end()) {
            r.info.expires_at = new_exp;
        }
    }
    store.write(grants);
    return Response{false, {}};
}

}  // namespace authority

namespace host {

LoginProof LoginProof::from_login(hbb::LoginRequest& request, const hbb::Hash& hash) {
    LoginProof p;
    const std::string tok = request.trusted_device_v2_token();
    request.clear_trusted_device_v2_token();
    p.token.assign(tok.begin(), tok.end());
    p.password.assign(request.password().begin(), request.password().end());
    p.challenge = hash.challenge();
    p.salt = hash.salt();
    std::vector<uint8_t> hwid(request.hwid().begin(), request.hwid().end());
    DeviceInfo info;
    info.id = request.my_id();
    info.name = request.my_name();
    info.platform = request.my_platform();
    p.legacy = legacy::verifier(hwid, info);
    p.supports_v2 = request.trusted_device_v2_supported();
    return p;
}

void Attempt::check(GrantsStore& store,
                    const authority::SettingsSnapshot& settings,
                    int64_t now) const {
    if (!settings.enabled || settings.totp.empty()) {
        throw std::runtime_error("Trusted devices require two-factor authentication to be enabled");
    }
    if (!constant_time_eq(ticket_.scope, settings.scope)) {
        throw std::runtime_error(
            "Trusted-device authentication settings changed; reconnect and authenticate again");
    }
    Grants grants = store.read(settings.scope, settings.validity_days);
    bool valid = false;
    if (!credential_.has_value()) {
        valid = grants.verify_digest(ticket_, std::nullopt, now);
    } else if (credential_->kind == authority::CredentialKind::Legacy) {
        valid = grants.migration_source(ticket_, credential_->verifier, now) != nullptr;
    } else {
        valid = grants.verify_digest(ticket_, credential_->verifier, now);
    }
    if (credential_.has_value() && !valid) {
        throw std::runtime_error(
            "Trusted-device credential expired or was revoked; reconnect and authenticate again");
    }
}

std::vector<uint8_t> Attempt::finish(GrantsStore& store,
                                     const authority::SettingsSnapshot& settings,
                                     DeviceInfo info,
                                     int64_t now) const {
    if (!enroll_) return {};
    if (!settings.enabled || settings.totp.empty()) {
        throw std::runtime_error("Trusted devices require two-factor authentication to be enabled");
    }
    if (!constant_time_eq(ticket_.scope, settings.scope)) {
        throw std::runtime_error(
            "Trusted-device authentication settings changed; reconnect and authenticate again");
    }
    Grants grants = store.read(settings.scope, settings.validity_days);
    const Digest tok = random_token();
    const Digest vf = sha256_bytes(tok.data(), tok.size());
    if (credential_.has_value() && credential_->kind == authority::CredentialKind::Legacy) {
        grants.migrate(ticket_, credential_->verifier, vf, now);
    } else {
        info.time = now;
        info.expires_at = policy::expires_at(now, settings.validity_days);
        grants.enroll_digest(ticket_, vf, std::move(info));
    }
    store.write(grants);
    return std::vector<uint8_t>(tok.begin(), tok.end());
}

}  // namespace host

// --- Client Credentials & Session -------------------------------------------

namespace client {

Credentials Credentials::direct_ip(const std::string& peer_id) {
    return Credentials(peer_id, Issuer{"direct-ip:" + peer_id, std::nullopt});
}

Credentials Credentials::create(const std::string& peer_id,
                                const std::string& ns,
                                const std::vector<uint8_t>& public_key) {
    if (public_key.size() != kTokenBytes) {
        throw std::runtime_error("Invalid trusted host public key");
    }
    Digest pk{};
    std::memcpy(pk.data(), public_key.data(), kTokenBytes);
    return Credentials(peer_id, Issuer{ns, pk});
}

std::string Credentials::encode_stored(const std::vector<uint8_t>& token) const {
    if (token.size() != kTokenBytes) {
        throw std::runtime_error("Invalid issued trusted-device credential");
    }
    const auto ct = hbb_common::symmetric_crypt(token, true);
    if (!ct.has_value()) throw std::runtime_error("Could not encrypt trusted-device credential");
    hbb_common::json::Object issuer_obj{{"namespace", issuer_.ns}};
    if (issuer_.public_key.has_value()) {
        issuer_obj.push_back(
            {"public_key", bytes_to_json(issuer_.public_key->data(), issuer_.public_key->size())});
    } else {
        issuer_obj.push_back({"public_key", nullptr});
    }
    hbb_common::json::Object saved{
        {"issuer", std::move(issuer_obj)},
        {"ciphertext", bytes_to_json(ct->data(), ct->size())},
    };
    return hbb_common::json::dump(hbb_common::json::Value(std::move(saved)));
}

std::optional<std::vector<uint8_t>> Credentials::decode_stored(const std::string& value) const {
    if (value.empty()) return std::nullopt;
    const auto val = hbb_common::json::parse(value);
    const auto* root = val.as_object();
    if (!root) throw std::runtime_error("Invalid stored trusted-device credential");
    const auto* iss_val = find_key(*root, "issuer");
    const auto* ct_val = find_key(*root, "ciphertext");
    if (!iss_val || !iss_val->as_object() || !ct_val) {
        throw std::runtime_error("Invalid stored trusted-device credential");
    }
    const auto* iss_obj = iss_val->as_object();
    Issuer stored_issuer;
    if (const auto* ns = find_key(*iss_obj, "namespace"); ns && ns->as_string()) {
        stored_issuer.ns = *ns->as_string();
    }
    if (const auto* pk = find_key(*iss_obj, "public_key"); pk && !pk->is_null()) {
        stored_issuer.public_key = json_to_digest(*pk);
    }
    if (stored_issuer != issuer_) return std::nullopt;

    const auto ct = json_to_bytes(*ct_val);
    const auto plain = hbb_common::symmetric_crypt(ct, false);
    if (!plain.has_value() || plain->size() != kTokenBytes) {
        throw std::runtime_error("Could not decrypt trusted-device credential");
    }
    return *plain;
}

Session::Session(
    std::optional<Credentials> creds,
    std::function<std::string(const std::string&)> load_fn,
    std::function<void(const std::string&, const std::string&, const hbb_common::PeerInfoSerde&)> save_fn)
    : credentials_(std::move(creds)), load_fn_(std::move(load_fn)), save_fn_(std::move(save_fn)) {}

hbb::Message Session::login(hbb::Message message) {
    supported_ = false;
    requested_ = false;
    legacy_ = false;
    if (credentials_.has_value() && message.has_login_request()) {
        auto* req = message.mutable_login_request();
        req->set_trusted_device_v2_supported(true);
        legacy_ = !req->hwid().empty();
        if (!req->password().empty()) {
            req->clear_trusted_device_v2_token();
            try {
                const std::string raw = load_fn_ ? load_fn_(credentials_->peer_id()) : std::string();
                if (auto tok = credentials_->decode_stored(raw)) {
                    req->set_trusted_device_v2_token(tok->data(), tok->size());
                }
            } catch (...) {
                credentials_.reset();
                legacy_ = false;
                req->set_trusted_device_v2_supported(false);
            }
        }
    }
    return message;
}

hbb::Message Session::outgoing(hbb::Message message) {
    if (message.has_auth_2fa()) {
        legacy_ = false;
        auto* auth = message.mutable_auth_2fa();
        const bool allow = auth->trust_this_device() && supported_ && credentials_.has_value();
        auth->set_trust_this_device(allow);
        requested_ = allow;
    }
    return message;
}

bool Session::response(const hbb::LoginResponse& resp) {
    supported_ = resp.trusted_device_v2_supported() && credentials_.has_value();
    if (!credentials_.has_value()) return false;
    if (resp.has_peer_info()) {
        const std::string tok_str = resp.trusted_device_v2_token();
        if (requested_ && tok_str.empty()) {
            throw std::runtime_error("Login succeeded, but the host did not remember this device");
        }
        if (!tok_str.empty()) {
            if (!requested_ && !(legacy_ && resp.trusted_device_v2_supported())) {
                throw std::runtime_error("Host returned an unsolicited trusted-device credential");
            }
            std::vector<uint8_t> tok(tok_str.begin(), tok_str.end());
            const std::string encoded = credentials_->encode_stored(tok);
            hbb_common::PeerInfoSerde info{
                resp.peer_info().username(),
                resp.peer_info().hostname(),
                resp.peer_info().platform(),
            };
            if (save_fn_) save_fn_(credentials_->peer_id(), encoded, info);
        }
    }
    return supported_;
}

}  // namespace client

}  // namespace rustdesk::trusted_devices
