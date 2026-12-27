// fs.hpp — translation of modern libs/base/src/fs.rs (security core).
//
// Ported: job-id counter, untrusted-name validation, symlink-component guard
// and join_validated_path. Directory listing / TransferJob arrive next.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace base::fs {

int32_t get_next_job_id();
void update_next_job_id(int32_t id);

// Throws std::runtime_error with the upstream message on:
// NUL bytes, ".." components, absolute paths.
void validate_file_name_no_traversal(const std::string& name);

// Validates `name`, refuses symlink components under `base`, returns base/name.
std::filesystem::path join_validated_path(const std::filesystem::path& base,
                                          const std::string& name);

}  // namespace base::fs
