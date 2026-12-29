// SPDX-License-Identifier: AGPL-3.0-only
// updater.hpp — translation of modern src/updater.rs, updater/artifact.rs, and updater/download.rs.
#pragma once

#include <rustdesk/update_metadata.hpp>

#include <cstdint>
#include <filesystem>
#include <istream>
#include <optional>
#include <string>

namespace rustdesk::updater {

std::string current_update_platform();
std::string current_update_arch();
std::string current_update_format(bool update_msi = false);
update_metadata::UpdateArtifactQuery current_update_artifact_query(bool update_msi = false);

// Strict GitHub release asset URL validator returning `<temp_dir>/<filename>`.
std::optional<std::filesystem::path> get_update_download_file_from_url(const std::string& url);

// Writes and verifies an update artifact atomically via a unique temp file + SHA-256 check.
void write_verified_update_artifact(const std::filesystem::path& final_path,
                                    std::istream& reader,
                                    uint64_t expected_size,
                                    const std::string& expected_sha256);

// Checks cached artifact or downloads over strict HTTPS and verifies size + SHA-256.
void ensure_verified_update_artifact(const std::string& download_url,
                                     const std::filesystem::path& file_path,
                                     uint64_t expected_size,
                                     const std::string& expected_sha256);

void remove_update_file(const std::filesystem::path& file_path);

// Verified artifact session cache (matches VERIFIED_UPDATE_ARTIFACT in updater/artifact.rs).
void store_verified_update_artifact(const update_metadata::VerifiedUpdateArtifact& artifact);
update_metadata::VerifiedUpdateArtifact verified_update_artifact_for_download_url(
    const std::string& download_url);

}  // namespace rustdesk::updater
