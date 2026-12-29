// SPDX-License-Identifier: AGPL-3.0-only
// fs.hpp — translation of modern libs/base/src/fs.rs (security core).
//
// Ported: job-id counter, untrusted-name validation, symlink-component guard
// and join_validated_path. Directory listing / TransferJob arrive next.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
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

// One side of a file transfer (TransferJob core; overwrite/digest policy and
// download-resume state arrive with the next milestone).
class TransferJob {
public:
    static TransferJob new_write(int32_t id, const std::string& path,
                                 std::vector<hbb::FileEntry> files);
    static TransferJob new_read(int32_t id, const std::string& path, bool include_hidden);

    TransferJob(const TransferJob&) = delete;
    TransferJob& operator=(const TransferJob&) = delete;
    TransferJob(TransferJob&&) = default;
    TransferJob& operator=(TransferJob&&) = default;

    const std::vector<hbb::FileEntry>& files() const { return files_; }
    void set_files(std::vector<hbb::FileEntry> files) { files_ = std::move(files); }
    int32_t id() const { return id_; }
    uint64_t total_size() const { return total_size_; }
    uint64_t finished_size() const { return finished_size_; }
    uint64_t transferred() const { return transfered_; }
    int32_t file_num() const { return file_num_; }
    std::string path() const { return path_; }
    void set_digest(const hbb::FileTransferDigest& digest);
    void set_file_num(int32_t n);

    void modify_time() const;
    void remove_download_file();
    bool write(const hbb::FileTransferBlock& block);
    std::optional<hbb::FileTransferBlock> read();
    bool is_download() const;

private:
    TransferJob() = default;
    std::string join(const std::string& name) const;

    int32_t id_ = 0;
    std::string path_;
    std::vector<hbb::FileEntry> files_;
    int32_t file_num_ = 0;
    mutable std::optional<std::fstream> file_;
    uint64_t total_size_ = 0;
    uint64_t finished_size_ = 0;
    uint64_t transfered_ = 0;
    std::optional<hbb::FileTransferDigest> digest_;
    bool download_ = false;
};

// fs/download.rs validation.
void validate_listing(const std::vector<hbb::FileEntry>& entries, bool peer_windows);
void validate_download_name(const std::string& path, bool peer_windows);

// Overwrite decision (upstream DigestCheckResult; the resume/.digest branch
// needs the JSON digest cache and is deferred with download resume).
struct DigestCheckResult {
    enum class Kind { IsSame, NeedConfirm, NoSuchFile };
    Kind kind = Kind::NoSuchFile;
    hbb::FileTransferDigest digest;
};

DigestCheckResult is_write_need_confirmation(bool is_resume, const std::string& file_path,
                                             const hbb::FileTransferDigest& digest);

// Throws std::runtime_error with the upstream message on:
// NUL bytes, ".." components, absolute paths.
void validate_file_name_no_traversal(const std::string& name);

// Validates `name`, refuses symlink components under `base`, returns base/name.
std::filesystem::path join_validated_path(const std::filesystem::path& base,
                                          const std::string& name);

}  // namespace base::fs
