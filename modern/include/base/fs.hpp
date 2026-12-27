// fs.hpp — translation of modern libs/base/src/fs.rs (security core).
//
// Ported: job-id counter, untrusted-name validation, symlink-component guard
// and join_validated_path. Directory listing / TransferJob arrive next.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "message.pb.h"

namespace base::fs {

int32_t get_next_job_id();
void update_next_job_id(int32_t id);

// Directory listing (FileDirectory.path set to the input path).
hbb::FileDirectory read_dir(const std::filesystem::path& path, bool include_hidden);

std::string get_file_name(const std::filesystem::path& p);
std::string get_string(const std::filesystem::path& p);
std::filesystem::path get_path(const std::string& path);
std::string get_home_as_string();
std::vector<hbb::FileEntry> get_recursive_files(const std::string& path, bool include_hidden);
std::vector<hbb::FileDirectory> get_empty_dirs_recursive(const std::string& path,
                                                         bool include_hidden);
bool is_file_exists(const std::string& file_path);
bool can_enable_overwrite_detection(int64_t version);

void remove_all_empty_dir(const std::string& path);
void remove_file(const std::string& file);
void create_dir(const std::string& dir);
void rename_file(const std::string& path, const std::string& new_name);

// fs/download.rs validation.
void validate_listing(const std::vector<hbb::FileEntry>& entries, bool peer_windows);
void validate_download_name(const std::string& path, bool peer_windows);

// Throws std::runtime_error with the upstream message on:
// NUL bytes, ".." components, absolute paths.
void validate_file_name_no_traversal(const std::string& name);

// Validates `name`, refuses symlink components under `base`, returns base/name.
std::filesystem::path join_validated_path(const std::filesystem::path& base,
                                          const std::string& name);

}  // namespace base::fs
