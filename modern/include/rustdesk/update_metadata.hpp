// SPDX-License-Identifier: AGPL-3.0-only
// update_metadata.hpp — translation of modern src/update_metadata.rs, artifact.rs, offline.rs, and manual_update.rs (commit 8cf2266).
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace rustdesk::update_metadata {

inline constexpr const char* kUpdateMetadataSignatureContext = "RustDesk update metadata v1\n";
inline constexpr const char* kUpdateApp = "rustdesk";
inline constexpr const char* kPublicUpdatePackageId = "rustdesk";
inline constexpr uint32_t kMetadataSchemaVersion = 1;
inline constexpr uint32_t kSignatureSchemaVersion = 1;
inline constexpr const char* kSignatureAlgorithm = "ed25519";
inline constexpr size_t kUpdateSidecarMaxBytes = 1024 * 1024;
inline constexpr const char* kPublicMacosBundleId = "com.carriez.rustdesk";

struct TrustedUpdateKey {
    std::string key_id;
    std::string algorithm;
    std::array<uint8_t, 32> public_key{};
};

std::span<const TrustedUpdateKey> default_trusted_update_keys();

struct UpdateArtifactQuery {
    std::string platform;
    std::string arch;
    std::string format;
};

struct UpdateMetadataRequirements {
    std::string expected_version;
    std::string expected_release_id;
    std::string expected_artifact_url_prefix;
    UpdateArtifactQuery artifact;
};

struct OfflineUpdateMetadataRequirements {
    std::string local_file_name;
    std::string expected_package_id;
    UpdateArtifactQuery artifact;
};

struct VerifiedUpdateArtifact {
    std::string version;
    std::string url;
    std::string file_name;
    uint64_t size = 0;
    std::string sha256;

    bool operator==(const VerifiedUpdateArtifact&) const = default;
};

enum class ArtifactUrlPolicyKind {
    ExactPrefix,
    SignedHttps,
};

struct ArtifactUrlPolicy {
    ArtifactUrlPolicyKind kind = ArtifactUrlPolicyKind::ExactPrefix;
    std::string exact_prefix;
};

// Validates release artifact file name (ASCII alnum / '.' / '_' / '-', rejecting "." and "..").
void validate_artifact_file_name(const std::string& file_name);

// Parses release_id from GitHub release page URL and converts release_id -> display version.
std::string release_id_from_update_url(const std::string& update_url);
std::string display_version_from_release_id(const std::string& release_id);

// Verifies Ed25519 signed update metadata with custom or default trusted keys.
VerifiedUpdateArtifact verify_update_metadata(const std::vector<uint8_t>& metadata_bytes,
                                              const std::vector<uint8_t>& signature_bytes,
                                              const UpdateMetadataRequirements& requirements);

VerifiedUpdateArtifact verify_update_metadata_with_keys(
    const std::vector<uint8_t>& metadata_bytes,
    const std::vector<uint8_t>& signature_bytes,
    const UpdateMetadataRequirements& requirements,
    const std::string& expected_package_id,
    const ArtifactUrlPolicy& url_policy,
    std::span<const TrustedUpdateKey> trusted_keys);

VerifiedUpdateArtifact verify_offline_update_metadata(
    const std::vector<uint8_t>& metadata_bytes,
    const std::vector<uint8_t>& signature_bytes,
    const OfflineUpdateMetadataRequirements& requirements,
    std::span<const TrustedUpdateKey> trusted_keys = {});

// Manual update CLI parsing & package identity (manual_update.rs parity).
enum class MacosUpdateArgKind {
    CurrentApp,
    LegacyDmg,
    VerifiedDmg,
};

struct MacosUpdateArguments {
    MacosUpdateArgKind kind = MacosUpdateArgKind::CurrentApp;
    std::string dmg_path;
    std::string metadata_path;
    std::string signature_path;

    bool operator==(const MacosUpdateArguments&) const = default;
};

MacosUpdateArguments parse_macos_update_args(const std::vector<std::string>& args);
std::string expected_update_package_id(bool is_custom_client,
                                       const std::optional<std::string>& bundle_id);
std::vector<uint8_t> read_update_sidecar(const std::filesystem::path& path);

}  // namespace rustdesk::update_metadata
