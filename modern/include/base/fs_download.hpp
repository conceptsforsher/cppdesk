// SPDX-License-Identifier: AGPL-3.0-only
// fs_download.hpp — complete port of modern libs/base/src/fs/download.rs.
//
// Implements safe download target validation, symlink/hardlink-resistant
// resume staging verification (O_NOFOLLOW + regular file + nlink == 1),
// atomic temp-file finalization (.download -> target), .digest sidecar
// lifecycle, resume offset computation, and chunk writing.
#pragma once

#include <base/fs.hpp>
#include <base/fs_jobs.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "message.pb.h"

namespace base::fs {

struct DownloadState {
    std::optional<std::pair<int32_t, uint32_t>> confirmation;

    bool has_confirmation() const { return confirmation.has_value(); }
    std::optional<uint32_t> confirmation_offset_for(int32_t file_num) const;
    void clear() { confirmation.reset(); }
};

// Upstream download::validated_target(base, name):
// validates leaf component, rejects traversal/symlinks in existing path
// components beneath base, and verifies that neither `<target>.download` nor
// `<target>.digest` is a symlink.
std::filesystem::path validated_target(const std::filesystem::path& base, const std::string& name);

// Upstream validate_component(name): validates a single download path component.
void validate_download_component(const std::string& name);

// Upstream validate_resume_file(file):
// verifies the open file descriptor refers to a regular file with nlink == 1.
void validate_resume_file(int fd);

// Upstream open_resume_file(path, expected_size, offset):
// opens the staging file with O_NOFOLLOW, validates regular file + nlink == 1,
// verifies exact file length == offset, and seeks to offset.
// Returns the open file descriptor (owned by caller).
int open_resume_file(const std::filesystem::path& staging_path, uint32_t offset);

// Upstream remove_if_exists(path): removes a regular file or symlink, ignoring
// ENOENT (NotFound).
void remove_if_exists(const std::filesystem::path& path);

// Upstream TransferJob::start_download_file staging initialization:
// creates parent directories, removes existing staging/digest files, creates
// `.download` and `.digest` sidecars with O_CREAT|O_EXCL and writes the digest.
void start_download_staging(const std::filesystem::path& target, const DigestInfo& digest);

// Upstream TransferJob::resume_download:
// rejects if target already exists, verifies `.digest` is a regular file,
// opens `.download` with O_NOFOLLOW and validates single-link + size == offset.
// Returns the open fd positioned at offset.
int resume_download_staging(const std::filesystem::path& target, uint32_t offset);

// Upstream write_download chunk helper: decompresses if compressed, writes data
// to the open fd, updates finished_size and transferred counters.
void write_download_block(int fd, const hbb::FileTransferBlock& block,
                          uint64_t& finished_size, uint64_t& transferred);

// Upstream safe atomic temp download finalization:
// verifies target does not exist (or confirmation offset == 0), atomically
// renames `<target>.download` -> `<target>`, removes `<target>.digest`, and
// applies the entry's modified_time.
void finalize_download(const std::filesystem::path& target, uint64_t modified_time,
                       bool target_exists, std::optional<uint32_t> confirmation_offset);

// Upstream `is_write_need_confirmation` with the download staging/digest check:
// returns DigestCheckResult and sets `out_has_staging` when `.download` or
// `.digest` exists alongside a NoSuchFile result (requiring confirmation).
DigestCheckResult check_write_confirmation_with_staging(bool can_resume, bool job_is_resume,
                                                        bool target_exists,
                                                        const std::string& target_path,
                                                        const hbb::FileTransferDigest& digest,
                                                        bool& out_has_staging);

}  // namespace base::fs
