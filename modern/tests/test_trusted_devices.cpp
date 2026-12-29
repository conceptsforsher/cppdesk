// SPDX-License-Identifier: AGPL-3.0-only
// test_trusted_devices.cpp — tests for trusted_devices v2 authority, policy, storage, host, legacy migration, and client session.
#include <rustdesk/trusted_devices.hpp>

#include <hbb_common/password_security.hpp>

#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
void require(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}
#define REQUIRE(cond) require((cond), #cond, __LINE__)

void test_grants_enroll_verify_revoke_and_cap() {
    using namespace rustdesk::trusted_devices;
    const Digest scope = random_token();
    Grants g;
    g.revoke(scope);
    const Ticket t = g.begin(scope);

    const Digest tok = random_token();
    const Digest vf = sha256_bytes(tok.data(), tok.size());
    const int64_t now = 1'700'000'000'000LL;
    DeviceInfo info{now, policy::expires_at(now, 30), "peer-1", "Alice", "Linux"};
    g.enroll_digest(t, vf, info);

    REQUIRE(g.verify_digest(t, vf, now + 1000));
    REQUIRE(!g.verify_digest(t, vf, policy::expires_at(now, 30) + 1));  // expired

    // Cap enforcement: 130 V2 enrollments keep at most kMaxRecords (128).
    for (int i = 0; i < 130; ++i) {
        const Digest k = random_token();
        DeviceInfo d{now + i + 10, policy::expires_at(now + i + 10, 30),
                     "peer-cap-" + std::to_string(i), "Host", "Linux"};
        g.enroll_digest(t, sha256_bytes(k.data(), k.size()), d);
    }
    REQUIRE(g.records.size() == kMaxRecords);

    // Revocation invalidates previous ticket!
    g.revoke(scope);
    bool revoked_threw = false;
    try {
        (void)g.verify_digest(t, vf, now + 1000);
    } catch (...) {
        revoked_threw = true;
    }
    REQUIRE(revoked_threw);
}

void test_authority_host_and_legacy_migration() {
    using namespace rustdesk::trusted_devices;

    // In-memory encrypted backing store simulating Config2 trusted_devices_v2 + legacy store.
    std::string v2_blob;
    const int64_t now = hbb_common::get_time();
    const std::vector<uint8_t> hwid = {1, 2, 3, 4, 5, 6};
    const std::string legacy_plain =
        R"([{"hwid":[1,2,3,4,5,6],"time":)" + std::to_string(now - 1000) +
        R"(,"id":"old-peer","name":"OldBox","platform":"Linux"}])";
    std::string legacy_blob = hbb_common::encrypt_str_or_original(legacy_plain, "00", 1024);

    GrantsStore store(
        [&]() { return std::make_pair(v2_blob, legacy_blob); },
        [&](const std::string& val) {
            v2_blob = val;
            legacy_blob.clear();
        });

    const Digest h1 = random_token();
    const auto settings = authority::SettingsSnapshot::compute(h1, "salt1", "totp-blob", true, 30);

    // Legacy login attempt triggers migration to V2 token!
    DeviceInfo leg_info{0, std::nullopt, "old-peer", "OldBox", "Linux"};
    const auto leg_vf = legacy::verifier(hwid, leg_info);
    REQUIRE(leg_vf.has_value());

    auto [ticket, cred] = authority::begin_session(store, settings, settings.scope, std::nullopt, leg_vf, now);
    REQUIRE(cred.has_value() && cred->kind == authority::CredentialKind::Legacy);

    host::Attempt attempt(ticket, cred, true);
    attempt.check(store, settings, now);
    const auto new_token = attempt.finish(store, settings, leg_info, now);
    REQUIRE(new_token.size() == kTokenBytes);

    // Second login with V2 token confirms migration and removes legacy entry!
    const auto new_vf = token_verifier(new_token);
    auto [ticket2, cred2] = authority::begin_session(store, settings, settings.scope, new_vf, std::nullopt, now + 5000);
    REQUIRE(cred2.has_value() && cred2->kind == authority::CredentialKind::Token);

    // Management: list -> renew -> remove -> clear
    auto list_resp = authority::handle_request(store, settings, {authority::RequestKind::List, {}}, now + 5000);
    REQUIRE(list_resp.is_devices);
    REQUIRE(list_resp.devices_json.find("old-peer") != std::string::npos);

    auto g = store.read(settings.scope, 30);
    REQUIRE(g.records.size() == 1);
    const Digest rid = g.records[0].id();
    (void)authority::handle_request(store, settings, {authority::RequestKind::Renew, {rid}}, now + 10'000);
    (void)authority::handle_request(store, settings, {authority::RequestKind::Remove, {rid}}, now + 10'000);
    auto list_after = authority::handle_request(store, settings, {authority::RequestKind::List, {}}, now + 10'000);
    REQUIRE(list_after.devices_json == R"({"devices":[]})");
}

void test_client_session_and_issuer_binding() {
    using namespace rustdesk::trusted_devices;

    std::string saved_blob;
    std::vector<uint8_t> host_pk(kTokenBytes, 0xAB);
    auto creds = client::Credentials::create("peer-99", R"(["rs-ny.rustdesk.com"])", host_pk);

    client::Session sess(
        creds,
        [&](const std::string&) { return saved_blob; },
        [&](const std::string&, const std::string& v, const hbb_common::PeerInfoSerde&) { saved_blob = v; });

    hbb::Message login_msg;
    login_msg.mutable_login_request()->set_password("hashed");
    login_msg = sess.login(std::move(login_msg));
    REQUIRE(login_msg.login_request().trusted_device_v2_supported());

    // Host advertises v2 support and asks for 2FA
    hbb::LoginResponse challenge_resp;
    challenge_resp.set_trusted_device_v2_supported(true);
    challenge_resp.set_error("2fa");
    REQUIRE(sess.response(challenge_resp));

    // Client sends 2FA with trust_this_device = true
    hbb::Message auth_msg;
    auth_msg.mutable_auth_2fa()->set_trust_this_device(true);
    auth_msg = sess.outgoing(std::move(auth_msg));
    REQUIRE(auth_msg.auth_2fa().trust_this_device());
    REQUIRE(sess.requested());

    // Host succeeds and issues 32-byte token
    const Digest issued = random_token();
    hbb::LoginResponse ok_resp;
    ok_resp.set_trusted_device_v2_supported(true);
    ok_resp.set_trusted_device_v2_token(issued.data(), issued.size());
    ok_resp.mutable_peer_info()->set_hostname("RemoteHost");
    REQUIRE(sess.response(ok_resp));
    REQUIRE(!saved_blob.empty());

    // Verify stored token decrypts only for matching issuer/key
    auto loaded = creds.decode_stored(saved_blob);
    REQUIRE(loaded.has_value() && loaded->size() == kTokenBytes);

    std::vector<uint8_t> other_pk(kTokenBytes, 0xCD);
    auto wrong_creds = client::Credentials::create("peer-99", R"(["rs-ny.rustdesk.com"])", other_pk);
    REQUIRE(!wrong_creds.decode_stored(saved_blob).has_value());

    // Unsolicited token rejection
    client::Session sess2(creds, [&](const std::string&) { return std::string(); }, nullptr);
    hbb::LoginResponse unsolicited;
    unsolicited.set_trusted_device_v2_supported(true);
    unsolicited.set_trusted_device_v2_token(issued.data(), issued.size());
    unsolicited.mutable_peer_info()->set_hostname("Evil");
    bool rejected = false;
    try {
        (void)sess2.response(unsolicited);
    } catch (...) {
        rejected = true;
    }
    REQUIRE(rejected);
}

}  // namespace

int main() {
    test_grants_enroll_verify_revoke_and_cap();
    test_authority_host_and_legacy_migration();
    test_client_session_and_issuer_binding();
    if (g_failures != 0) {
        std::cerr << g_failures << " trusted_devices failure(s)\n";
        return 1;
    }
    std::cout << "test_trusted_devices_modern: all grants, authority, legacy migration & client tests passed.\n";
    return 0;
}
