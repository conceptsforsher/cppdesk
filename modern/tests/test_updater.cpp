// SPDX-License-Identifier: AGPL-3.0-only
// test_updater.cpp — tests for Ed25519 signed update_metadata, manual_update, and updater/download.
#include <rustdesk/update_hash.hpp>
#include <rustdesk/update_metadata.hpp>
#include <rustdesk/updater.hpp>

#include <sodium.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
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

std::string b64_encode(const uint8_t* data, size_t len) {
    const size_t max_len = sodium_base64_ENCODED_LEN(len, sodium_base64_VARIANT_ORIGINAL);
    std::string out(max_len, '\0');
    sodium_bin2base64(out.data(), out.size(), data, len, sodium_base64_VARIANT_ORIGINAL);
    out.resize(std::strlen(out.c_str()));
    return out;
}

void test_signed_metadata_and_offline() {
    using namespace rustdesk::update_metadata;
    REQUIRE(sodium_init() >= 0);

    unsigned char pk[crypto_sign_PUBLICKEYBYTES];
    unsigned char sk[crypto_sign_SECRETKEYBYTES];
    crypto_sign_keypair(pk, sk);

    TrustedUpdateKey key;
    key.key_id = "test-ed25519";
    key.algorithm = "ed25519";
    std::memcpy(key.public_key.data(), pk, 32);

    const std::string sha = "304ca1638c5effa6832e0e15b958a8f74847efe4df9c3f3187216e921c168fed";
    const std::string meta_str =
        R"({"schema_version":1,"app":"rustdesk","package_id":"rustdesk","version":"1.5.5","release_id":"1.5.5","published_at":"2026-12-27T00:00:00Z","signature_key_id":"test-ed25519","artifacts":[{"platform":"macos","arch":"aarch64","format":"dmg","url":"https://github.com/rustdesk/rustdesk/releases/download/1.5.5/rustdesk-1.5.5-aarch64.dmg","file_name":"rustdesk-1.5.5-aarch64.dmg","size":8,"sha256":")" +
        sha + R"("}]})";

    std::vector<uint8_t> meta_bytes(meta_str.begin(), meta_str.end());
    std::vector<uint8_t> to_sign;
    to_sign.insert(to_sign.end(),
                   reinterpret_cast<const uint8_t*>(kUpdateMetadataSignatureContext),
                   reinterpret_cast<const uint8_t*>(kUpdateMetadataSignatureContext) +
                       std::strlen(kUpdateMetadataSignatureContext));
    to_sign.insert(to_sign.end(), meta_bytes.begin(), meta_bytes.end());

    unsigned char sig[crypto_sign_BYTES];
    crypto_sign_detached(sig, nullptr, to_sign.data(), to_sign.size(), sk);

    const std::string sig_str =
        R"({"schema_version":1,"algorithm":"ed25519","key_id":"test-ed25519","signature":")" +
        b64_encode(sig, crypto_sign_BYTES) + R"("})";
    std::vector<uint8_t> sig_bytes(sig_str.begin(), sig_str.end());

    UpdateMetadataRequirements req{
        "1.5.5",
        "1.5.5",
        "https://github.com/rustdesk/rustdesk/releases/download/1.5.5/",
        {"macos", "aarch64", "dmg"},
    };
    ArtifactUrlPolicy policy{ArtifactUrlPolicyKind::ExactPrefix, req.expected_artifact_url_prefix};
    std::array<TrustedUpdateKey, 1> keys{key};

    const auto art = verify_update_metadata_with_keys(meta_bytes, sig_bytes, req, "rustdesk", policy, keys);
    REQUIRE(art.version == "1.5.5");
    REQUIRE(art.file_name == "rustdesk-1.5.5-aarch64.dmg");
    REQUIRE(art.size == 8);
    REQUIRE(art.sha256 == sha);

    // Offline verification
    OfflineUpdateMetadataRequirements off_req{
        "rustdesk-1.5.5-aarch64.dmg", "rustdesk", {"macos", "aarch64", "dmg"}};
    const auto off_art = verify_offline_update_metadata(meta_bytes, sig_bytes, off_req, keys);
    REQUIRE(off_art == art);

    // Tampered metadata fails signature verification!
    auto bad_meta = meta_bytes;
    bad_meta.push_back(' ');
    bool rejected = false;
    try {
        (void)verify_update_metadata_with_keys(bad_meta, sig_bytes, req, "rustdesk", policy, keys);
    } catch (...) {
        rejected = true;
    }
    REQUIRE(rejected);

    // Manual update CLI arg parsing & package identity (manual_update.rs tests)
    REQUIRE(parse_macos_update_args({"--update"}).kind == MacosUpdateArgKind::CurrentApp);
    REQUIRE(parse_macos_update_args({"--update", "update.dmg"}).kind == MacosUpdateArgKind::LegacyDmg);
    auto v = parse_macos_update_args(
        {"--update", "update.dmg", "--metadata", "rustdesk-update.json", "--signature", "rustdesk-update.json.sig"});
    REQUIRE(v.kind == MacosUpdateArgKind::VerifiedDmg);
    REQUIRE(v.dmg_path == "update.dmg");

    REQUIRE(expected_update_package_id(false, "com.carriez.rustdesk") == "rustdesk");
    REQUIRE(expected_update_package_id(true, "com.carriez.rustdesk") == "com.carriez.rustdesk");
    REQUIRE(expected_update_package_id(true, "com.example.custom") == "com.example.custom");
}

void test_updater_urls_and_atomic_write() {
    using namespace rustdesk::updater;
    auto ok = get_update_download_file_from_url(
        "https://github.com/rustdesk/rustdesk/releases/download/1.4.0/rustdesk-1.4.0-x86_64.dmg");
    REQUIRE(ok.has_value() && ok->filename() == "rustdesk-1.4.0-x86_64.dmg");

    for (const char* bad : {
             "http://github.com/rustdesk/rustdesk/releases/download/1/rustdesk.exe",
             "https://example.com/rustdesk.exe",
             "https://github.com/other/project/releases/download/1/rustdesk.exe",
             "https://github.com/rustdesk/rustdesk/releases/download/1/",
             "https://github.com/rustdesk/rustdesk/releases/download/1/nested/rustdesk.exe",
             "https://github.com/rustdesk/rustdesk/releases/download/1/C:rustdesk.exe",
             "https://user@github.com/rustdesk/rustdesk/releases/download/1/rustdesk.exe",
             "https://github.com:443/rustdesk/rustdesk/releases/download/1/rustdesk.exe",
             "https://github.com/rustdesk/rustdesk/releases/download/1/rustdesk.exe?download=1",
             "https://github.com/rustdesk/rustdesk/releases/download/1/rustdesk.exe#download",
             "not a url",
         }) {
        REQUIRE(!get_update_download_file_from_url(bad).has_value());
    }

    // Atomic verified artifact write + mismatch cleanup
    const auto dir = std::filesystem::temp_directory_path() / "cppdesk_updater_test";
    std::filesystem::create_directories(dir);
    const auto dst = dir / "pkg.bin";
    const std::string sha = "304ca1638c5effa6832e0e15b958a8f74847efe4df9c3f3187216e921c168fed";
    std::istringstream good_in("rustdesk");
    write_verified_update_artifact(dst, good_in, 8, sha);
    REQUIRE(std::filesystem::exists(dst));

    // Bad hash must not overwrite or leave temp files
    const auto dst2 = dir / "pkg_bad.bin";
    std::istringstream bad_in("rustdesk");
    bool bad_threw = false;
    try {
        write_verified_update_artifact(dst2, bad_in, 8, std::string(64, '0'));
    } catch (...) {
        bad_threw = true;
    }
    REQUIRE(bad_threw);
    REQUIRE(!std::filesystem::exists(dst2));
    std::filesystem::remove_all(dir);
}

}  // namespace

int main() {
    test_signed_metadata_and_offline();
    test_updater_urls_and_atomic_write();
    if (g_failures != 0) {
        std::cerr << g_failures << " updater test failure(s)\n";
        return 1;
    }
    std::cout << "test_updater_modern: all signed Ed25519 metadata & updater tests passed.\n";
    return 0;
}
