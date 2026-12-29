// SPDX-License-Identifier: AGPL-3.0-only
// fs_jobs.hpp — remaining transfer protocol and state machine from
// modern libs/base/src/fs.rs (JobType, DataSource, DigestInfo, TransferJobMeta,
// RemoveJobMeta, OverwriteStrategy, serialization, protobuf builders,
// finish_upload_file, handle_read_jobs, transform_windows_path).
#pragma once

#include <base/fs.hpp>
#include <hbb_common/json.hpp>
#include <hbb_common/stream.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "message.pb.h"

namespace base::fs {

// --- Job types & data sources -----------------------------------------------

// Upstream fs.rs defines Generic=0 and Printer=1; Clipboard and AutoUpdate are
// kept in the enum for protocol/state compatibility and map to Generic on the
// wire where the proto has no dedicated value.
enum class JobType : int32_t {
    Generic = 0,
    Printer = 1,
    Clipboard = 2,
    AutoUpdate = 3,
};

JobType job_type_from_i32(int32_t value);
int32_t job_type_to_i32(JobType type);
JobType job_type_from_proto(hbb::FileTransferSendRequest::FileType type);
hbb::FileTransferSendRequest::FileType job_type_to_proto(JobType type);
std::string job_type_to_string(JobType type);

enum class DataSourceKind {
    FilePath,
    MemoryBuffer,
};

struct DataSource {
    DataSourceKind kind = DataSourceKind::FilePath;
    std::filesystem::path path;
    std::vector<uint8_t> buffer;

    static DataSource from_file_path(const std::filesystem::path& p);
    static DataSource from_memory_buffer(std::vector<uint8_t> data);

    bool is_file_path() const { return kind == DataSourceKind::FilePath; }
    bool is_memory_buffer() const { return kind == DataSourceKind::MemoryBuffer; }

    // Upstream DataSource::to_meta(): path string or "" for memory buffers.
    std::string to_meta() const;
    // Upstream Display: "File: <path>" or "Bytes".
    std::string display_string() const;
};

// --- Digest info & .digest sidecar ------------------------------------------

// Upstream FileDigest { size: u64, modified: u64 } serialized with serde_json.
struct DigestInfo {
    uint64_t size = 0;
    uint64_t modified = 0;

    hbb_common::json::Value to_json() const;
    static DigestInfo from_json(const hbb_common::json::Value& value);
    std::string to_string() const;
    static DigestInfo parse(const std::string& text);

    bool operator==(const DigestInfo&) const = default;
};

std::string digest_sidecar_for(const std::filesystem::path& target);
std::string staging_file_for(const std::filesystem::path& target);

void write_digest_sidecar(const std::filesystem::path& target, const DigestInfo& digest);
std::optional<DigestInfo> read_digest_sidecar(const std::filesystem::path& target);
void remove_digest_sidecar(const std::filesystem::path& target);
bool validate_digest_sidecar(const std::filesystem::path& target, const DigestInfo& expected);

// Returns the already-transferred byte count when a valid .digest/.download
// resume pair matches the remote digest, or nullopt otherwise.
std::optional<uint64_t> check_resume_offset(const std::filesystem::path& target,
                                            const hbb::FileTransferDigest& remote_digest);

// Full upstream is_write_need_confirmation(), including the .digest/.download
// resumable-transfer branch.
DigestCheckResult is_write_need_confirmation_full(bool is_resume, const std::string& file_path,
                                                  const hbb::FileTransferDigest& digest);

// --- Job metadata & JSON serialization --------------------------------------

struct TransferJobMeta {
    int32_t id = 0;
    std::string remote;
    std::string to;
    bool show_hidden = false;
    int32_t file_num = 0;
    bool is_remote = false;

    hbb_common::json::Value to_json() const;
    static TransferJobMeta from_json(const hbb_common::json::Value& value);
    std::string to_string() const;
    static TransferJobMeta parse(const std::string& text);

    bool operator==(const TransferJobMeta&) const = default;
};

struct RemoveJobMeta {
    std::string path;
    bool is_remote = false;
    bool no_confirm = false;

    hbb_common::json::Value to_json() const;
    static RemoveJobMeta from_json(const hbb_common::json::Value& value);
    std::string to_string() const;
    static RemoveJobMeta parse(const std::string& text);

    bool operator==(const RemoveJobMeta&) const = default;
};

// --- Overwrite policy & decision state machine ------------------------------

enum class OverwriteStrategy {
    Ask,
    OverrideAll,
    SkipAll,
    OverrideOnce,
    SkipOnce,
};

struct OverwriteDecision {
    bool should_proceed = true;
    bool should_skip = false;
    uint32_t resume_offset = 0;
    bool remember = false;
};

// --- Transfer job record (full upstream TransferJob parity) -----------------

class TransferJobRecord {
public:
    int32_t id = 0;
    JobType type = JobType::Generic;
    std::string remote;
    DataSource data_source;
    bool show_hidden = false;
    bool is_remote = false;
    bool is_last_job = false;
    bool is_resume = false;
    int32_t file_num = 0;
    std::vector<hbb::FileEntry> files;
    int32_t conn_id = 0;
    uint64_t total_size = 0;
    uint64_t finished_size = 0;
    uint64_t transferred = 0;
    bool enable_overwrite_detection = false;
    bool file_confirmed = false;
    bool file_skipped = false;
    bool file_is_waiting = false;
    std::optional<bool> default_overwrite_strategy;
    DigestInfo digest;
    bool skip_unreadable = false;
    OverwriteStrategy overwrite_strategy = OverwriteStrategy::Ask;
    bool download_state_active = false;
    std::optional<std::pair<int32_t, uint32_t>> download_confirmation;

    static TransferJobRecord new_write(int32_t id, JobType type, const std::string& remote,
                                       DataSource data_source, int32_t file_num, bool show_hidden,
                                       bool is_remote, bool enable_overwrite_detection);
    static TransferJobRecord new_read(int32_t id, JobType type, const std::string& remote,
                                      DataSource data_source, int32_t file_num, bool show_hidden,
                                      bool is_remote, bool enable_overwrite_detection);

    // Serialization (camelCase, matching #[serde(rename_all = "camelCase")]).
    hbb_common::json::Value to_json() const;
    static TransferJobRecord from_json(const hbb_common::json::Value& value);
    std::string serialize_log(bool done, bool cancel, const std::string& error) const;

    TransferJobMeta gen_meta() const;

    bool is_download() const;
    void set_files(std::vector<hbb::FileEntry> new_files);
    void set_digest(uint64_t size, uint64_t modified);
    void set_finished_size_on_resume();

    void set_overwrite_strategy(std::optional<bool> strategy);
    std::optional<bool> get_overwrite_strategy() const { return default_overwrite_strategy; }
    OverwriteStrategy get_overwrite_strategy_enum() const { return overwrite_strategy; }
    void set_overwrite_strategy_enum(OverwriteStrategy strategy) { overwrite_strategy = strategy; }

    void set_file_confirmed(bool confirmed);
    void set_file_is_waiting(bool waiting) { file_is_waiting = waiting; }
    bool is_file_confirmed() const { return file_confirmed; }
    bool is_file_waiting() const { return file_is_waiting; }
    bool is_file_skipped() const { return file_skipped; }
    bool job_skipped() const;
    bool job_completed() const;
    std::optional<std::string> job_error() const;
    bool set_file_skipped();

    // Evaluates how to handle an incoming FileTransferDigest given a strategy.
    OverwriteDecision evaluate_overwrite(OverwriteStrategy strategy,
                                         const hbb::FileTransferDigest& digest) const;
    // Applies a decision to the job's confirmation flags and strategies.
    void apply_overwrite_decision(const OverwriteDecision& decision);
    // Processes a FileTransferSendConfirmRequest directly (upstream confirm()).
    bool confirm(const hbb::FileTransferSendConfirmRequest& request);
    // Upstream download_digest / write_download / finish_download / download_target.
    std::filesystem::path download_target(int32_t target_file_num) const;
    DigestCheckResult download_digest(bool can_resume, const hbb::FileTransferDigest& digest);
    // Writes one download block (starts or resumes staging as needed) and
    // returns true if the job is still active. Throws on validation error.
    bool submit_download_block(const hbb::FileTransferBlock& block);
    std::optional<uint32_t> confirmation_offset_for(int32_t target_file_num) const;
    void finish_download();

    // Transfer stream & block helpers (public for handle_read_jobs and session callers).
    bool write_download(const hbb::FileTransferBlock& block);
    void start_download_file(int32_t target_file_num);
    void resume_download(int32_t target_file_num, uint32_t offset);

    // Upload/read-side stream helpers used by handle_read_jobs().
    std::vector<std::pair<int32_t, std::string>> skip_unreadable_files();
    void init_data_stream(hbb_common::Stream& stream);
    std::optional<hbb::FileTransferBlock> read_block();
    bool write_block(const hbb::FileTransferBlock& block);
    void modify_time();
    void finish_upload_file();
    void remove_download_file();
    std::optional<std::pair<uint64_t, uint64_t>> current_digest() const;
    std::string upload_path_for_file(int32_t index) const;

private:
    struct ScopedFd {
        int fd = -1;
        ScopedFd() = default;
        explicit ScopedFd(int f) : fd(f) {}
        ~ScopedFd();
        ScopedFd(const ScopedFd&) = delete;
        ScopedFd& operator=(const ScopedFd&) = delete;
        ScopedFd(ScopedFd&& other) noexcept : fd(other.fd) { other.fd = -1; }
        ScopedFd& operator=(ScopedFd&& other) noexcept;
        void reset();
        bool valid() const { return fd >= 0; }
    };

    void reset_read_stream();
    void close_read_stream();
    void close_download_fd();

    std::ifstream read_file_;
    bool read_stream_open_ = false;
    bool read_memory_done_ = false;
    size_t read_memory_offset_ = 0;
    std::ofstream write_file_;
    bool write_stream_open_ = false;
    int32_t write_file_num_ = -1;
    ScopedFd download_fd_;
};

// Serialize/deserialize a list of TransferJobRecord matching upstream
// serialize_transfer_jobs() and the inverse JSON decoding.
std::string serialize_transfer_jobs(const std::vector<TransferJobRecord>& jobs);
std::vector<TransferJobRecord> deserialize_transfer_jobs(const std::string& json);
std::string serialize_transfer_job(const TransferJobRecord& job, bool done, bool cancel,
                                   const std::string& error);

// --- Protobuf message builders ----------------------------------------------

hbb::Message new_error(int32_t id, const std::string& err, int32_t file_num);
hbb::Message new_skip_error(int32_t id, const std::string& err, int32_t file_num);
hbb::Message new_dir(int32_t id, const std::string& path,
                     const std::vector<hbb::FileEntry>& files);
hbb::Message new_block(const hbb::FileTransferBlock& block);
hbb::Message new_send_confirm(const hbb::FileTransferSendConfirmRequest& r);
hbb::Message new_receive(int32_t id, const std::string& path, int32_t file_num,
                         const std::vector<hbb::FileEntry>& files, uint64_t total_size);
hbb::Message new_send(int32_t id, JobType type, const std::string& path, int32_t file_num,
                      bool include_hidden);
hbb::Message new_done(int32_t id, int32_t file_num);

// --- Job list helpers & read-job pump ---------------------------------------

std::optional<TransferJobRecord> remove_job(int32_t id, std::vector<TransferJobRecord>& jobs);
TransferJobRecord* get_job(int32_t id, std::vector<TransferJobRecord>& jobs);
const TransferJobRecord* get_job_immutable(int32_t id,
                                           const std::vector<TransferJobRecord>& jobs);

// Upstream handle_read_jobs(): initializes streams, sends one block/done/error
// per invocation, removes finished jobs, returns job log JSON.
std::string handle_read_jobs(std::vector<TransferJobRecord>& jobs, hbb_common::Stream& stream);

// Upstream transform_windows_path(): replaces '\\' with '/' in all entry names.
void transform_windows_path(std::vector<hbb::FileEntry>& entries);

}  // namespace base::fs
