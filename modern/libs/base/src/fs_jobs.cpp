// SPDX-License-Identifier: AGPL-3.0-only
// fs_jobs.cpp — remaining transfer protocol and state machine from
// modern libs/base/src/fs.rs.
#include <base/fs_download.hpp>
#include <base/fs_jobs.hpp>

#include <hbb_common/compress.hpp>
#include <hbb_common/json.hpp>

#include <fcntl.h>
#include <sys/stat.h>
#include <utime.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace base::fs {
namespace {

constexpr size_t kReadBlockBufSize = 128 * 1024;

const hbb_common::json::Value* find_member(const hbb_common::json::Object& obj,
                                           const std::string& key) {
    for (const auto& m : obj) {
        if (m.key == key) return &m.value;
    }
    return nullptr;
}

std::string json_string_or(const hbb_common::json::Object& obj, const std::string& key,
                           const std::string& def = "") {
    const auto* v = find_member(obj, key);
    if (v != nullptr && v->is_string()) return *v->as_string();
    return def;
}

int64_t json_i64_or(const hbb_common::json::Object& obj, const std::string& key, int64_t def = 0) {
    const auto* v = find_member(obj, key);
    if (v == nullptr) return def;
    if (const auto i = v->as_i64()) return *i;
    return def;
}

uint64_t json_u64_or(const hbb_common::json::Object& obj, const std::string& key,
                     uint64_t def = 0) {
    const auto* v = find_member(obj, key);
    if (v == nullptr) return def;
    if (const auto u = v->as_u64()) return *u;
    if (const auto i = v->as_i64(); i && *i >= 0) return static_cast<uint64_t>(*i);
    return def;
}

bool json_bool_or(const hbb_common::json::Object& obj, const std::string& key, bool def = false) {
    const auto* v = find_member(obj, key);
    if (v != nullptr && v->is_bool()) return *v->as_bool();
    return def;
}

bool is_compressed_file_name(const std::string& name) {
    const auto dot = name.rfind('.');
    if (dot == std::string::npos) return false;
    std::string ext = name.substr(dot + 1);
    for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const char* e : {"xz", "gz", "zip", "7z", "rar", "bz2", "tgz", "png", "jpg"}) {
        if (ext == e) return true;
    }
    return false;
}

void set_mtime_secs(const std::filesystem::path& p, uint64_t secs) {
    struct timespec times[2] {};
    times[0].tv_nsec = UTIME_OMIT;
    times[1].tv_sec = static_cast<time_t>(secs);
    ::utimensat(AT_FDCWD, p.c_str(), times, 0);
}

uint64_t file_mtime_secs(const std::filesystem::path& p) {
    struct stat st {};
    if (::stat(p.c_str(), &st) != 0) return 0;
    return static_cast<uint64_t>(st.st_mtime);
}

std::filesystem::path join_path(const std::filesystem::path& base, const std::string& name) {
    if (name.empty()) return base;
    return base / name;
}

void remove_ignore_error(const std::filesystem::path& p) {
    std::error_code ec;
    std::filesystem::remove(p, ec);
}

}  // namespace

// --- JobType & DataSource ---------------------------------------------------

JobType job_type_from_i32(int32_t value) {
    switch (value) {
        case 0: return JobType::Generic;
        case 1: return JobType::Printer;
        case 2: return JobType::Clipboard;
        case 3: return JobType::AutoUpdate;
        default: return JobType::Generic;
    }
}

int32_t job_type_to_i32(JobType type) { return static_cast<int32_t>(type); }

JobType job_type_from_proto(hbb::FileTransferSendRequest::FileType type) {
    if (type == hbb::FileTransferSendRequest::Printer) return JobType::Printer;
    return JobType::Generic;
}

hbb::FileTransferSendRequest::FileType job_type_to_proto(JobType type) {
    if (type == JobType::Printer) return hbb::FileTransferSendRequest::Printer;
    return hbb::FileTransferSendRequest::Generic;
}

std::string job_type_to_string(JobType type) {
    switch (type) {
        case JobType::Generic: return "Generic";
        case JobType::Printer: return "Printer";
        case JobType::Clipboard: return "Clipboard";
        case JobType::AutoUpdate: return "AutoUpdate";
    }
    return "Generic";
}

DataSource DataSource::from_file_path(const std::filesystem::path& p) {
    DataSource ds;
    ds.kind = DataSourceKind::FilePath;
    ds.path = p;
    return ds;
}

DataSource DataSource::from_memory_buffer(std::vector<uint8_t> data) {
    DataSource ds;
    ds.kind = DataSourceKind::MemoryBuffer;
    ds.buffer = std::move(data);
    return ds;
}

std::string DataSource::to_meta() const {
    if (kind == DataSourceKind::FilePath) return path.string();
    return "";
}

std::string DataSource::display_string() const {
    if (kind == DataSourceKind::FilePath) return "File: " + path.string();
    return "Bytes";
}

// --- DigestInfo & sidecar helpers -------------------------------------------

hbb_common::json::Value DigestInfo::to_json() const {
    hbb_common::json::Object obj;
    obj.push_back({"size", hbb_common::json::Value(size)});
    obj.push_back({"modified", hbb_common::json::Value(modified)});
    return hbb_common::json::Value(std::move(obj));
}

DigestInfo DigestInfo::from_json(const hbb_common::json::Value& value) {
    if (!value.is_object()) {
        throw std::runtime_error("digest JSON is not an object");
    }
    const auto& obj = *value.as_object();
    DigestInfo info;
    info.size = json_u64_or(obj, "size", 0);
    info.modified = json_u64_or(obj, "modified", 0);
    return info;
}

std::string DigestInfo::to_string() const { return hbb_common::json::dump(to_json()); }

DigestInfo DigestInfo::parse(const std::string& text) {
    return from_json(hbb_common::json::parse(text));
}

std::string digest_sidecar_for(const std::filesystem::path& target) {
    return target.string() + ".digest";
}

std::string staging_file_for(const std::filesystem::path& target) {
    return target.string() + ".download";
}

void write_digest_sidecar(const std::filesystem::path& target, const DigestInfo& digest) {
    const std::string path = digest_sidecar_for(target);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        throw std::runtime_error("failed to open digest sidecar for write: " + path);
    }
    const std::string data = digest.to_string();
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    out.flush();
    if (!out) {
        throw std::runtime_error("failed to write digest sidecar: " + path);
    }
}

std::optional<DigestInfo> read_digest_sidecar(const std::filesystem::path& target) {
    const std::string path = digest_sidecar_for(target);
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::ostringstream ss;
    ss << in.rdbuf();
    try {
        return DigestInfo::parse(ss.str());
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

void remove_digest_sidecar(const std::filesystem::path& target) {
    remove_ignore_error(std::filesystem::path(digest_sidecar_for(target)));
}

bool validate_digest_sidecar(const std::filesystem::path& target, const DigestInfo& expected) {
    const auto actual = read_digest_sidecar(target);
    if (!actual.has_value()) return false;
    return actual->modified == expected.modified && actual->size == expected.size;
}

std::optional<uint64_t> check_resume_offset(const std::filesystem::path& target,
                                            const hbb::FileTransferDigest& remote_digest) {
    const std::filesystem::path digest_path(digest_sidecar_for(target));
    const std::filesystem::path download_path(staging_file_for(target));
    std::error_code ec;
    if (!std::filesystem::exists(digest_path, ec) || ec) return std::nullopt;
    ec.clear();
    if (!std::filesystem::exists(download_path, ec) || ec) return std::nullopt;
    const auto local = read_digest_sidecar(target);
    if (!local.has_value()) return std::nullopt;
    const bool is_identical = local->modified == remote_digest.last_modified() &&
                              local->size == remote_digest.file_size();
    if (!is_identical) return std::nullopt;
    const auto st = std::filesystem::status(download_path, ec);
    if (ec || !std::filesystem::is_regular_file(st)) return std::nullopt;
    const uint64_t transferred_size = static_cast<uint64_t>(std::filesystem::file_size(download_path, ec));
    if (ec || transferred_size == 0) return std::nullopt;
    return transferred_size;
}

DigestCheckResult is_write_need_confirmation_full(bool is_resume, const std::string& file_path,
                                                  const hbb::FileTransferDigest& digest) {
    const std::filesystem::path path(file_path);
    if (is_resume) {
        if (const auto offset = check_resume_offset(path, digest)) {
            hbb::FileTransferDigest confirm;
            confirm.set_id(digest.id());
            confirm.set_file_num(digest.file_num());
            confirm.set_last_modified(digest.last_modified());
            confirm.set_file_size(digest.file_size());
            confirm.set_is_identical(true);
            confirm.set_transferred_size(*offset);
            confirm.set_is_resume(digest.is_resume());
            confirm.set_is_upload(digest.is_upload());
            DigestCheckResult res;
            res.kind = DigestCheckResult::Kind::NeedConfirm;
            res.digest = confirm;
            return res;
        }
    }
    return is_write_need_confirmation(false, file_path, digest);
}

// --- TransferJobMeta & RemoveJobMeta ----------------------------------------

hbb_common::json::Value TransferJobMeta::to_json() const {
    hbb_common::json::Object obj;
    obj.push_back({"id", hbb_common::json::Value(id)});
    obj.push_back({"remote", hbb_common::json::Value(remote)});
    obj.push_back({"to", hbb_common::json::Value(to)});
    obj.push_back({"show_hidden", hbb_common::json::Value(show_hidden)});
    obj.push_back({"file_num", hbb_common::json::Value(file_num)});
    obj.push_back({"is_remote", hbb_common::json::Value(is_remote)});
    return hbb_common::json::Value(std::move(obj));
}

TransferJobMeta TransferJobMeta::from_json(const hbb_common::json::Value& value) {
    if (!value.is_object()) {
        throw std::runtime_error("TransferJobMeta JSON is not an object");
    }
    const auto& obj = *value.as_object();
    TransferJobMeta meta;
    meta.id = static_cast<int32_t>(json_i64_or(obj, "id", 0));
    meta.remote = json_string_or(obj, "remote");
    meta.to = json_string_or(obj, "to");
    meta.show_hidden = json_bool_or(obj, "show_hidden", false);
    meta.file_num = static_cast<int32_t>(json_i64_or(obj, "file_num", 0));
    meta.is_remote = json_bool_or(obj, "is_remote", false);
    return meta;
}

std::string TransferJobMeta::to_string() const { return hbb_common::json::dump(to_json()); }

TransferJobMeta TransferJobMeta::parse(const std::string& text) {
    return from_json(hbb_common::json::parse(text));
}

hbb_common::json::Value RemoveJobMeta::to_json() const {
    hbb_common::json::Object obj;
    obj.push_back({"path", hbb_common::json::Value(path)});
    obj.push_back({"is_remote", hbb_common::json::Value(is_remote)});
    obj.push_back({"no_confirm", hbb_common::json::Value(no_confirm)});
    return hbb_common::json::Value(std::move(obj));
}

RemoveJobMeta RemoveJobMeta::from_json(const hbb_common::json::Value& value) {
    if (!value.is_object()) {
        throw std::runtime_error("RemoveJobMeta JSON is not an object");
    }
    const auto& obj = *value.as_object();
    RemoveJobMeta meta;
    meta.path = json_string_or(obj, "path");
    meta.is_remote = json_bool_or(obj, "is_remote", false);
    meta.no_confirm = json_bool_or(obj, "no_confirm", false);
    return meta;
}

std::string RemoveJobMeta::to_string() const { return hbb_common::json::dump(to_json()); }

RemoveJobMeta RemoveJobMeta::parse(const std::string& text) {
    return from_json(hbb_common::json::parse(text));
}

// --- TransferJobRecord ------------------------------------------------------

TransferJobRecord TransferJobRecord::new_write(int32_t id, JobType type, const std::string& remote,
                                              DataSource data_source, int32_t file_num,
                                              bool show_hidden, bool is_remote,
                                              bool enable_overwrite_detection) {
    TransferJobRecord job;
    job.id = id;
    job.type = type;
    job.remote = remote;
    job.data_source = std::move(data_source);
    job.file_num = file_num;
    job.show_hidden = show_hidden;
    job.is_remote = is_remote;
    job.enable_overwrite_detection = enable_overwrite_detection;
    job.download_state_active =
        is_remote && type == JobType::Generic && job.data_source.is_file_path();
    return job;
}

TransferJobRecord TransferJobRecord::new_read(int32_t id, JobType type, const std::string& remote,
                                             DataSource data_source, int32_t file_num,
                                             bool show_hidden, bool is_remote,
                                             bool enable_overwrite_detection) {
    TransferJobRecord job;
    job.id = id;
    job.type = type;
    job.remote = remote;
    job.data_source = std::move(data_source);
    job.file_num = file_num;
    job.show_hidden = show_hidden;
    job.is_remote = is_remote;
    job.enable_overwrite_detection = enable_overwrite_detection;
    if (job.data_source.is_file_path()) {
        job.files = get_recursive_files(job.data_source.path.string(), show_hidden);
        for (const auto& f : job.files) job.total_size += f.size();
    } else {
        job.total_size = static_cast<uint64_t>(job.data_source.buffer.size());
    }
    return job;
}

bool TransferJobRecord::is_download() const {
    return is_remote && type == JobType::Generic && data_source.is_file_path();
}

void TransferJobRecord::set_files(std::vector<hbb::FileEntry> new_files) {
    if (is_download() && !files.empty()) {
        throw std::runtime_error("cannot replace an accepted download file list");
    }
    if (new_files.size() == 1 && new_files.front().name().empty()) {
        // Allowed: single-file transfer uses empty relative name.
    } else {
        for (const auto& f : new_files) {
            if (f.name().empty()) {
                throw std::runtime_error("empty file name in multi-file transfer");
            }
            validate_file_name_no_traversal(f.name());
        }
    }
    if (data_source.is_file_path()) {
        for (const auto& f : new_files) {
            if (!f.name().empty()) {
                (void)join_validated_path(data_source.path, f.name());
            }
        }
    }
    uint64_t total = 0;
    for (const auto& f : new_files) total += f.size();
    total_size = total;
    files = std::move(new_files);
}

void TransferJobRecord::set_digest(uint64_t size, uint64_t modified) {
    digest.size = size;
    digest.modified = modified;
}

void TransferJobRecord::set_finished_size_on_resume() {
    if (is_resume && file_num > 0) {
        uint64_t sum = 0;
        const size_t limit = std::min(static_cast<size_t>(file_num), files.size());
        for (size_t i = 0; i < limit; ++i) sum += files[i].size();
        finished_size = sum;
    }
}

void TransferJobRecord::set_overwrite_strategy(std::optional<bool> strategy) {
    default_overwrite_strategy = strategy;
    if (strategy.has_value()) {
        overwrite_strategy = *strategy ? OverwriteStrategy::OverrideAll : OverwriteStrategy::SkipAll;
    } else {
        overwrite_strategy = OverwriteStrategy::Ask;
    }
}

void TransferJobRecord::set_file_confirmed(bool confirmed) {
    file_confirmed = confirmed;
    file_skipped = false;
}

bool TransferJobRecord::job_skipped() const { return file_skipped && files.size() == 1; }

bool TransferJobRecord::job_completed() const {
    return !enable_overwrite_detection || (!file_confirmed && !file_is_waiting);
}

std::optional<std::string> TransferJobRecord::job_error() const {
    if (job_skipped()) return std::string("skipped");
    return std::nullopt;
}

bool TransferJobRecord::set_file_skipped() {
    close_read_stream();
    set_file_confirmed(false);
    set_file_is_waiting(false);
    file_num += 1;
    file_skipped = true;
    return true;
}

namespace {

OverwriteDecision evaluate_with_enum(OverwriteStrategy strategy, bool has_default,
                                     bool default_overwrite, bool is_resume,
                                     const hbb::FileTransferDigest& digest) {
    OverwriteDecision decision;
    if (digest.is_identical() && is_resume && digest.transferred_size() > 0) {
        decision.should_proceed = true;
        decision.should_skip = false;
        decision.resume_offset = static_cast<uint32_t>(digest.transferred_size());
        decision.remember = false;
        return decision;
    }
    switch (strategy) {
        case OverwriteStrategy::Ask:
            if (has_default) {
                decision.should_proceed = default_overwrite;
                decision.should_skip = !default_overwrite;
            } else {
                decision.should_proceed = true;
                decision.should_skip = false;
            }
            decision.remember = false;
            break;
        case OverwriteStrategy::OverrideAll:
            decision.should_proceed = true;
            decision.should_skip = false;
            decision.remember = true;
            break;
        case OverwriteStrategy::SkipAll:
            decision.should_proceed = false;
            decision.should_skip = true;
            decision.remember = true;
            break;
        case OverwriteStrategy::OverrideOnce:
            decision.should_proceed = true;
            decision.should_skip = false;
            decision.remember = false;
            break;
        case OverwriteStrategy::SkipOnce:
            decision.should_proceed = false;
            decision.should_skip = true;
            decision.remember = false;
            break;
    }
    decision.resume_offset = 0;
    return decision;
}

}  // namespace

OverwriteDecision TransferJobRecord::evaluate_overwrite(OverwriteStrategy strategy,
                                                        const hbb::FileTransferDigest& digest) const {
    return evaluate_with_enum(strategy, default_overwrite_strategy.has_value(),
                              default_overwrite_strategy.value_or(false), is_resume, digest);
}

void TransferJobRecord::apply_overwrite_decision(const OverwriteDecision& decision) {
    if (decision.remember) {
        default_overwrite_strategy = decision.should_proceed ? std::optional<bool>{true}
                                                             : std::optional<bool>{false};
        overwrite_strategy = decision.should_proceed ? OverwriteStrategy::OverrideAll
                                                     : OverwriteStrategy::SkipAll;
    }
    if (decision.should_skip) {
        set_file_skipped();
    } else if (decision.should_proceed) {
        set_file_confirmed(true);
    }
}

TransferJobRecord::ScopedFd::~ScopedFd() { reset(); }

TransferJobRecord::ScopedFd& TransferJobRecord::ScopedFd::operator=(ScopedFd&& other) noexcept {
    if (this != &other) {
        reset();
        fd = other.fd;
        other.fd = -1;
    }
    return *this;
}

void TransferJobRecord::ScopedFd::reset() {
    if (fd >= 0) {
#if defined(_WIN32)
        ::_close(fd);
#else
        ::close(fd);
#endif
        fd = -1;
    }
}

void TransferJobRecord::close_download_fd() { download_fd_.reset(); }

std::optional<uint32_t> TransferJobRecord::confirmation_offset_for(int32_t target_file_num) const {
    if (!download_confirmation.has_value()) return std::nullopt;
    if (download_confirmation->first != target_file_num) return std::nullopt;
    return download_confirmation->second;
}

std::filesystem::path TransferJobRecord::download_target(int32_t target_file_num) const {
    if (target_file_num < 0 || static_cast<size_t>(target_file_num) >= files.size()) {
        throw std::runtime_error("Wrong file number");
    }
    if (!data_source.is_file_path()) {
        throw std::runtime_error("download destination is not a file path");
    }
    return validated_target(data_source.path, files[static_cast<size_t>(target_file_num)].name());
}

DigestCheckResult TransferJobRecord::download_digest(bool can_resume,
                                                     const hbb::FileTransferDigest& digest) {
    if (file_num != digest.file_num() && download_fd_.valid()) {
        try {
            finish_download();
        } catch (...) {
            close_download_fd();
            throw;
        }
        close_download_fd();
    }
    const std::filesystem::path target = download_target(digest.file_num());
    std::error_code ec;
    const bool target_exists = std::filesystem::exists(target, ec) && !ec;
    bool has_staging = false;
    const DigestCheckResult result = check_write_confirmation_with_staging(
        can_resume, is_resume, target_exists, target.string(), digest, has_staging);
    return result;
}

void TransferJobRecord::start_download_file(int32_t target_file_num) {
    try {
        finish_download();
    } catch (...) {
        close_download_fd();
        throw;
    }
    close_download_fd();
    const std::filesystem::path target = download_target(target_file_num);
    const std::filesystem::path staging(staging_file_for(target));
    const std::filesystem::path digest_path(digest_sidecar_for(target));
    const auto confirmation = confirmation_offset_for(target_file_num);
    std::error_code ec1, ec2, ec3;
    const bool any_exists = (std::filesystem::exists(target, ec1) && !ec1) ||
                            (std::filesystem::exists(staging, ec2) && !ec2) ||
                            (std::filesystem::exists(digest_path, ec3) && !ec3);
    if (any_exists && !confirmation.has_value()) {
        throw std::runtime_error("download overwrite requires confirmation");
    }
    if (confirmation.has_value() && *confirmation > 0) {
        resume_download(target_file_num, *confirmation);
        return;
    }
    const DigestInfo entry_digest{digest.size, digest.modified};
    start_download_staging(target, entry_digest);
    file_num = target_file_num;
    const int fd = open_resume_file(staging, 0);
    download_fd_ = ScopedFd(fd);
}

void TransferJobRecord::resume_download(int32_t target_file_num, uint32_t offset) {
    const std::filesystem::path target = download_target(target_file_num);
    const int fd = resume_download_staging(target, offset);
    download_fd_ = ScopedFd(fd);
    file_num = target_file_num;
    transferred += static_cast<uint64_t>(offset);
    finished_size += static_cast<uint64_t>(offset);
}

bool TransferJobRecord::write_download(const hbb::FileTransferBlock& block) {
    if (block.id() != id) {
        throw std::runtime_error("Wrong id");
    }
    if (block.file_num() < 0 || static_cast<size_t>(block.file_num()) >= files.size()) {
        throw std::runtime_error("Wrong file number");
    }
    if (block.file_num() != file_num || !download_fd_.valid()) {
        start_download_file(block.file_num());
    }
    write_download_block(download_fd_.fd, block, finished_size, transferred);
    return true;
}

bool TransferJobRecord::submit_download_block(const hbb::FileTransferBlock& block) {
    return write_download(block);
}

void TransferJobRecord::finish_download() {
    if (!is_download()) {
        modify_time();
        return;
    }
    if (!download_fd_.valid()) return;
    const std::filesystem::path target = download_target(file_num);
    std::error_code ec;
    const bool target_exists = std::filesystem::exists(target, ec) && !ec;
    const auto confirm = confirmation_offset_for(file_num);
    finalize_download(target, files[static_cast<size_t>(file_num)].modified_time(), target_exists,
                      confirm);
    close_download_fd();
}

bool TransferJobRecord::confirm(const hbb::FileTransferSendConfirmRequest& request) {
    if (request.id() != id) return false;
    if (is_download()) {
        if (request.file_num() >= 0 && static_cast<size_t>(request.file_num()) < files.size()) {
            if (request.union_case() == hbb::FileTransferSendConfirmRequest::kOffsetBlk) {
                download_confirmation = std::make_pair(request.file_num(), request.offset_blk());
            } else if (request.union_case() == hbb::FileTransferSendConfirmRequest::kSkip &&
                       !request.skip()) {
                download_confirmation = std::make_pair(request.file_num(), 0u);
            }
        }
        if (request.union_case() == hbb::FileTransferSendConfirmRequest::kOffsetBlk &&
            request.offset_blk() > 0) {
            return true;
        }
    }
    if (file_num == request.file_num()) {
        if (request.union_case() == hbb::FileTransferSendConfirmRequest::kSkip) {
            if (request.skip()) {
                set_file_skipped();
            } else {
                set_file_confirmed(true);
            }
        } else if (request.union_case() == hbb::FileTransferSendConfirmRequest::kOffsetBlk) {
            set_file_confirmed(true);
        }
    }
    return true;
}

std::string TransferJobRecord::upload_path_for_file(int32_t index) const {
    if (index < 0 || static_cast<size_t>(index) >= files.size()) {
        throw std::runtime_error("Wrong file number");
    }
    const std::string& name = files[static_cast<size_t>(index)].name();
    if (!data_source.is_file_path()) return "";
    if (type != JobType::Generic) {
        return join_path(data_source.path, name).string();
    }
    return join_validated_path(data_source.path, name).string();
}

std::vector<std::pair<int32_t, std::string>> TransferJobRecord::skip_unreadable_files() {
    std::vector<std::pair<int32_t, std::string>> skipped;
    if (!data_source.is_file_path()) return skipped;
    if (read_stream_open_ || (files.size() == 1 && files.front().name().empty())) {
        return skipped;
    }
    while (static_cast<size_t>(file_num) < files.size()) {
        const std::string p = upload_path_for_file(file_num);
        std::ifstream f(p, std::ios::binary);
        if (f.is_open()) {
            read_file_ = std::move(f);
            read_stream_open_ = true;
            file_confirmed = false;
            file_is_waiting = false;
            break;
        }
        skipped.emplace_back(file_num, "failed to open file: " + p);
        file_num += 1;
    }
    return skipped;
}

std::optional<std::pair<uint64_t, uint64_t>> TransferJobRecord::current_digest() const {
    if (data_source.is_memory_buffer()) {
        throw std::runtime_error("No digest for buf stream");
    }
    if (!read_stream_open_) {
        throw std::runtime_error("file is None");
    }
    const std::string p = upload_path_for_file(file_num);
    std::error_code ec;
    const uint64_t size = static_cast<uint64_t>(std::filesystem::file_size(p, ec));
    if (ec) return std::nullopt;
    return std::make_pair(file_mtime_secs(p), size);
}

void TransferJobRecord::init_data_stream(hbb_common::Stream& stream) {
    if (static_cast<size_t>(file_num) >= files.size() && !data_source.is_memory_buffer()) {
        close_read_stream();
        return;
    }
    if (!read_stream_open_ && !read_memory_done_) {
        if (data_source.is_file_path()) {
            const std::string p = upload_path_for_file(file_num);
            std::ifstream f(p, std::ios::binary);
            if (!f.is_open()) {
                file_num += 1;
                file_confirmed = false;
                file_is_waiting = false;
                throw std::runtime_error("failed to open file: " + p);
            }
            read_file_ = std::move(f);
            read_stream_open_ = true;
            file_confirmed = false;
            file_is_waiting = false;
        }
    }
    if (type == JobType::Generic && enable_overwrite_detection && !file_confirmed &&
        !file_is_waiting) {
        const auto dig = current_digest();
        if (dig.has_value()) {
            hbb::FileTransferDigest d;
            d.set_id(id);
            d.set_file_num(file_num);
            d.set_last_modified(dig->first);
            d.set_file_size(dig->second);
            d.set_is_resume(is_resume);
            hbb::FileResponse resp;
            *resp.mutable_digest() = d;
            hbb::Message msg;
            *msg.mutable_file_response() = resp;
            if (!stream.send(msg)) {
                throw std::runtime_error("send digest failed");
            }
        }
        file_is_waiting = true;
    }
}

std::optional<hbb::FileTransferBlock> TransferJobRecord::read_block() {
    if (type == JobType::Generic && enable_overwrite_detection && !file_confirmed) {
        return std::nullopt;
    }
    if (data_source.is_memory_buffer()) {
        if (read_memory_done_ || read_memory_offset_ >= data_source.buffer.size()) {
            read_memory_done_ = true;
            return std::nullopt;
        }
        const size_t avail = data_source.buffer.size() - read_memory_offset_;
        const size_t n = std::min(avail, kReadBlockBufSize);
        std::vector<uint8_t> chunk(data_source.buffer.begin() + read_memory_offset_,
                                   data_source.buffer.begin() + read_memory_offset_ + n);
        read_memory_offset_ += n;
        if (read_memory_offset_ >= data_source.buffer.size()) {
            read_memory_done_ = true;
        }
        hbb::FileTransferBlock block;
        block.set_id(id);
        block.set_file_num(file_num);
        block.set_data(chunk.data(), chunk.size());
        block.set_compressed(false);
        finished_size += static_cast<uint64_t>(chunk.size());
        transferred += static_cast<uint64_t>(chunk.size());
        return block;
    }
    if (static_cast<size_t>(file_num) >= files.size()) {
        close_read_stream();
        return std::nullopt;
    }
    if (!read_stream_open_) {
        const std::string p = upload_path_for_file(file_num);
        std::ifstream f(p, std::ios::binary);
        if (!f.is_open()) {
            file_num += 1;
            return std::nullopt;
        }
        read_file_ = std::move(f);
        read_stream_open_ = true;
    }
    std::vector<uint8_t> buf(kReadBlockBufSize);
    read_file_.read(reinterpret_cast<char*>(buf.data()),
                    static_cast<std::streamsize>(buf.size()));
    const auto n = static_cast<size_t>(read_file_.gcount());
    buf.resize(n);
    if (n == 0) {
        file_num += 1;
        close_read_stream();
        file_confirmed = false;
        file_is_waiting = false;
        if (static_cast<size_t>(file_num) >= files.size()) {
            return std::nullopt;
        }
        return read_block();
    }
    const std::string& entry_name = files[static_cast<size_t>(file_num)].name();
    bool compressed = false;
    if (data_source.is_file_path() && !is_compressed_file_name(entry_name)) {
        const auto tmp = hbb_common::compress(buf.data(), buf.size());
        if (tmp.size() < buf.size()) {
            buf = tmp;
            compressed = true;
        }
    }
    hbb::FileTransferBlock block;
    block.set_id(id);
    block.set_file_num(file_num);
    block.set_data(buf.data(), buf.size());
    block.set_compressed(compressed);
    finished_size += static_cast<uint64_t>(n);
    transferred += static_cast<uint64_t>(buf.size());
    return block;
}

bool TransferJobRecord::write_block(const hbb::FileTransferBlock& block) {
    if (is_download()) {
        return write_download(block);
    }
    if (block.id() != id) {
        throw std::runtime_error("Wrong id");
    }
    if (block.file_num() < 0 || static_cast<size_t>(block.file_num()) >= files.size()) {
        throw std::runtime_error("Wrong file number");
    }
    if (type == JobType::Printer) {
        if (!write_stream_open_ || write_file_num_ != block.file_num()) {
            write_file_.close();
            write_file_.open(data_source.path.string(),
                             std::ios::binary | std::ios::out | std::ios::trunc);
            if (!write_file_.is_open()) {
                throw std::runtime_error("failed to open printer output");
            }
            write_stream_open_ = true;
            write_file_num_ = block.file_num();
            file_num = block.file_num();
        }
    } else {
        const std::filesystem::path target = is_download()
                                                 ? validated_target(data_source.path,
                                                                    files[block.file_num()].name())
                                                 : join_validated_path(data_source.path,
                                                                       files[block.file_num()].name());
        const std::filesystem::path staging(staging_file_for(target));
        if (!write_stream_open_ || write_file_num_ != block.file_num()) {
            if (write_stream_open_) write_file_.close();
            const auto parent = target.parent_path();
            if (!parent.empty()) {
                std::error_code ec;
                std::filesystem::create_directories(parent, ec);
            }
            remove_ignore_error(staging);
            write_file_.open(staging.string(),
                             std::ios::binary | std::ios::out | std::ios::trunc);
            if (!write_file_.is_open()) {
                throw std::runtime_error("failed to open staging file: " + staging.string());
            }
            write_stream_open_ = true;
            write_file_num_ = block.file_num();
            file_num = block.file_num();
            write_digest_sidecar(target, digest);
        }
    }
    std::vector<uint8_t> data(block.data().begin(), block.data().end());
    if (block.compressed()) {
        data = hbb_common::decompress(data);
    }
    if (!data.empty()) {
        if (type == JobType::Printer) {
            write_file_.write(reinterpret_cast<const char*>(data.data()),
                              static_cast<std::streamsize>(data.size()));
            write_file_.flush();
        } else {
            write_file_.write(reinterpret_cast<const char*>(data.data()),
                              static_cast<std::streamsize>(data.size()));
            write_file_.flush();
        }
        if (!write_file_) {
            throw std::runtime_error("write block failed");
        }
    }
    finished_size += static_cast<uint64_t>(data.size());
    transferred += static_cast<uint64_t>(block.data().size());
    return true;
}

void TransferJobRecord::modify_time() {
    if (is_download()) {
        try {
            finish_download();
        } catch (const std::exception&) {
        }
        return;
    }
    if (type == JobType::Printer) return;
    if (!write_stream_open_) return;
    write_file_.flush();
    write_file_.close();
    write_stream_open_ = false;
    if (static_cast<size_t>(write_file_num_) >= files.size()) return;
    const auto& entry = files[static_cast<size_t>(write_file_num_)];
    std::filesystem::path target;
    try {
        target = is_download() ? validated_target(data_source.path, entry.name())
                               : join_validated_path(data_source.path, entry.name());
    } catch (const std::exception&) {
        return;
    }
    const std::filesystem::path staging(staging_file_for(target));
    remove_digest_sidecar(target);
    std::error_code ec;
    std::filesystem::rename(staging, target, ec);
    if (!ec) {
        set_mtime_secs(target, entry.modified_time());
    }
}

void TransferJobRecord::finish_upload_file() {
    if (is_download() || type == JobType::Printer || !write_stream_open_) {
        modify_time();
        return;
    }
    write_file_.flush();
    write_file_.close();
    write_stream_open_ = false;
    if (static_cast<size_t>(write_file_num_) >= files.size()) return;
    const auto& entry = files[static_cast<size_t>(write_file_num_)];
    const auto target = join_validated_path(data_source.path, entry.name());
    const std::filesystem::path staging(staging_file_for(target));
    remove_digest_sidecar(target);
    std::error_code ec;
    std::filesystem::rename(staging, target, ec);
    if (ec) {
        throw std::runtime_error("Failed to save " + target.string() + ": " + ec.message());
    }
    set_mtime_secs(target, entry.modified_time());
}

void TransferJobRecord::remove_download_file() {
    if (type == JobType::Printer) return;
    if (is_download()) {
        if (!download_fd_.valid()) return;
        const int32_t idx = file_num;
        if (idx < 0 || static_cast<size_t>(idx) >= files.size()) return;
        try {
            const auto target = validated_target(data_source.path, files[idx].name());
            remove_ignore_error(std::filesystem::path(staging_file_for(target)));
            remove_digest_sidecar(target);
        } catch (const std::exception&) {
        }
        close_download_fd();
        return;
    }
    if (!write_stream_open_ && !read_stream_open_) return;
    const int32_t idx = write_stream_open_ ? write_file_num_ : file_num;
    if (idx < 0 || static_cast<size_t>(idx) >= files.size()) return;
    try {
        const auto target = is_download() ? validated_target(data_source.path, files[idx].name())
                                          : join_validated_path(data_source.path, files[idx].name());
        remove_ignore_error(std::filesystem::path(staging_file_for(target)));
        remove_digest_sidecar(target);
    } catch (const std::exception&) {
    }
}

void TransferJobRecord::close_read_stream() {
    if (read_stream_open_) {
        read_file_.close();
        read_stream_open_ = false;
    }
}

void TransferJobRecord::reset_read_stream() {
    close_read_stream();
    read_memory_done_ = false;
    read_memory_offset_ = 0;
}

// --- JSON serialization -----------------------------------------------------

hbb_common::json::Value TransferJobRecord::to_json() const {
    hbb_common::json::Object obj;
    obj.push_back({"id", hbb_common::json::Value(id)});
    obj.push_back({"type", hbb_common::json::Value(job_type_to_i32(type))});
    obj.push_back({"remote", hbb_common::json::Value(remote)});
    obj.push_back({"dataSource", hbb_common::json::Value(data_source.to_meta())});
    obj.push_back({"showHidden", hbb_common::json::Value(show_hidden)});
    obj.push_back({"isRemote", hbb_common::json::Value(is_remote)});
    obj.push_back({"isLastJob", hbb_common::json::Value(is_last_job)});
    obj.push_back({"isResume", hbb_common::json::Value(is_resume)});
    obj.push_back({"fileNum", hbb_common::json::Value(file_num)});
    obj.push_back({"connId", hbb_common::json::Value(conn_id)});
    obj.push_back({"totalSize", hbb_common::json::Value(total_size)});
    obj.push_back({"finishedSize", hbb_common::json::Value(finished_size)});
    obj.push_back({"transferred", hbb_common::json::Value(transferred)});
    obj.push_back({"enableOverwriteDetection",
                   hbb_common::json::Value(enable_overwrite_detection)});
    obj.push_back({"fileConfirmed", hbb_common::json::Value(file_confirmed)});
    obj.push_back({"fileSkipped", hbb_common::json::Value(file_skipped)});
    obj.push_back({"fileIsWaiting", hbb_common::json::Value(file_is_waiting)});
    if (default_overwrite_strategy.has_value()) {
        obj.push_back(
            {"defaultOverwriteStrategy", hbb_common::json::Value(*default_overwrite_strategy)});
    } else {
        obj.push_back({"defaultOverwriteStrategy", hbb_common::json::Value(nullptr)});
    }
    return hbb_common::json::Value(std::move(obj));
}

TransferJobRecord TransferJobRecord::from_json(const hbb_common::json::Value& value) {
    if (!value.is_object()) {
        throw std::runtime_error("TransferJob JSON is not an object");
    }
    const auto& obj = *value.as_object();
    TransferJobRecord job;
    job.id = static_cast<int32_t>(json_i64_or(obj, "id", 0));
    job.type = job_type_from_i32(static_cast<int32_t>(json_i64_or(obj, "type", 0)));
    job.remote = json_string_or(obj, "remote");
    const std::string ds = json_string_or(obj, "dataSource");
    if (ds.empty()) {
        job.data_source = DataSource::from_memory_buffer({});
    } else {
        job.data_source = DataSource::from_file_path(ds);
    }
    job.show_hidden = json_bool_or(obj, "showHidden", false);
    job.is_remote = json_bool_or(obj, "isRemote", false);
    job.is_last_job = json_bool_or(obj, "isLastJob", false);
    job.is_resume = json_bool_or(obj, "isResume", false);
    job.file_num = static_cast<int32_t>(json_i64_or(obj, "fileNum", 0));
    job.conn_id = static_cast<int32_t>(json_i64_or(obj, "connId", 0));
    job.total_size = json_u64_or(obj, "totalSize", 0);
    job.finished_size = json_u64_or(obj, "finishedSize", 0);
    job.transferred = json_u64_or(obj, "transferred", 0);
    job.enable_overwrite_detection = json_bool_or(obj, "enableOverwriteDetection", false);
    job.file_confirmed = json_bool_or(obj, "fileConfirmed", false);
    job.file_skipped = json_bool_or(obj, "fileSkipped", false);
    job.file_is_waiting = json_bool_or(obj, "fileIsWaiting", false);
    if (const auto* dos = find_member(obj, "defaultOverwriteStrategy")) {
        if (dos != nullptr && dos->is_bool()) {
            job.default_overwrite_strategy = *dos->as_bool();
        }
    }
    job.download_state_active =
        job.is_remote && job.type == JobType::Generic && job.data_source.is_file_path();
    return job;
}

std::string TransferJobRecord::serialize_log(bool done, bool cancel,
                                             const std::string& error) const {
    hbb_common::json::Value v = to_json();
    auto& obj = std::get<hbb_common::json::Object>(v.data);
    obj.push_back({"done", hbb_common::json::Value(done)});
    obj.push_back({"cancel", hbb_common::json::Value(cancel)});
    obj.push_back({"error", hbb_common::json::Value(error)});
    return hbb_common::json::dump(v);
}

TransferJobMeta TransferJobRecord::gen_meta() const {
    TransferJobMeta meta;
    meta.id = id;
    meta.remote = remote;
    meta.to = data_source.to_meta();
    meta.file_num = file_num;
    meta.show_hidden = show_hidden;
    meta.is_remote = is_remote;
    return meta;
}

std::string serialize_transfer_jobs(const std::vector<TransferJobRecord>& jobs) {
    hbb_common::json::Array arr;
    arr.reserve(jobs.size());
    for (const auto& job : jobs) {
        arr.push_back(job.to_json());
    }
    return hbb_common::json::dump(hbb_common::json::Value(std::move(arr)));
}

std::vector<TransferJobRecord> deserialize_transfer_jobs(const std::string& json) {
    const auto parsed = hbb_common::json::parse(json);
    if (!parsed.is_array()) {
        throw std::runtime_error("transfer jobs JSON is not an array");
    }
    std::vector<TransferJobRecord> out;
    const auto& arr = *parsed.as_array();
    out.reserve(arr.size());
    for (const auto& item : arr) {
        out.push_back(TransferJobRecord::from_json(item));
    }
    return out;
}

std::string serialize_transfer_job(const TransferJobRecord& job, bool done, bool cancel,
                                   const std::string& error) {
    return job.serialize_log(done, cancel, error);
}

// --- Protobuf message builders ----------------------------------------------

hbb::Message new_error(int32_t id, const std::string& err, int32_t file_num) {
    hbb::FileTransferError e;
    e.set_id(id);
    e.set_error(err);
    e.set_file_num(file_num);
    hbb::FileResponse resp;
    *resp.mutable_error() = std::move(e);
    hbb::Message msg;
    *msg.mutable_file_response() = std::move(resp);
    return msg;
}

hbb::Message new_skip_error(int32_t id, const std::string& err, int32_t file_num) {
    hbb::FileTransferError e;
    e.set_id(id);
    e.set_error(err);
    e.set_file_num(file_num);
    e.set_skipped(true);
    hbb::FileResponse resp;
    *resp.mutable_error() = std::move(e);
    hbb::Message msg;
    *msg.mutable_file_response() = std::move(resp);
    return msg;
}

hbb::Message new_dir(int32_t id, const std::string& path,
                     const std::vector<hbb::FileEntry>& files) {
    hbb::FileDirectory dir;
    dir.set_id(id);
    dir.set_path(path);
    for (const auto& f : files) {
        *dir.add_entries() = f;
    }
    hbb::FileResponse resp;
    *resp.mutable_dir() = std::move(dir);
    hbb::Message msg;
    *msg.mutable_file_response() = std::move(resp);
    return msg;
}

hbb::Message new_block(const hbb::FileTransferBlock& block) {
    hbb::FileResponse resp;
    *resp.mutable_block() = block;
    hbb::Message msg;
    *msg.mutable_file_response() = std::move(resp);
    return msg;
}

hbb::Message new_send_confirm(const hbb::FileTransferSendConfirmRequest& r) {
    hbb::FileAction action;
    *action.mutable_send_confirm() = r;
    hbb::Message msg;
    *msg.mutable_file_action() = std::move(action);
    return msg;
}

hbb::Message new_receive(int32_t id, const std::string& path, int32_t file_num,
                         const std::vector<hbb::FileEntry>& files, uint64_t total_size) {
    hbb::FileTransferReceiveRequest req;
    req.set_id(id);
    req.set_path(path);
    for (const auto& f : files) {
        *req.add_files() = f;
    }
    req.set_file_num(file_num);
    req.set_total_size(total_size);
    hbb::FileAction action;
    *action.mutable_receive() = std::move(req);
    hbb::Message msg;
    *msg.mutable_file_action() = std::move(action);
    return msg;
}

hbb::Message new_send(int32_t id, JobType type, const std::string& path, int32_t file_num,
                      bool include_hidden) {
    hbb::FileTransferSendRequest req;
    req.set_id(id);
    req.set_path(path);
    req.set_include_hidden(include_hidden);
    req.set_file_num(file_num);
    req.set_file_type(job_type_to_proto(type));
    hbb::FileAction action;
    *action.mutable_send() = std::move(req);
    hbb::Message msg;
    *msg.mutable_file_action() = std::move(action);
    return msg;
}

hbb::Message new_done(int32_t id, int32_t file_num) {
    hbb::FileTransferDone done;
    done.set_id(id);
    done.set_file_num(file_num);
    hbb::FileResponse resp;
    *resp.mutable_done() = std::move(done);
    hbb::Message msg;
    *msg.mutable_file_response() = std::move(resp);
    return msg;
}

// --- Job list helpers & read-job pump ---------------------------------------

std::optional<TransferJobRecord> remove_job(int32_t id, std::vector<TransferJobRecord>& jobs) {
    for (auto it = jobs.begin(); it != jobs.end(); ++it) {
        if (it->id == id) {
            TransferJobRecord job = std::move(*it);
            jobs.erase(it);
            return job;
        }
    }
    return std::nullopt;
}

TransferJobRecord* get_job(int32_t id, std::vector<TransferJobRecord>& jobs) {
    for (auto& job : jobs) {
        if (job.id == id) return &job;
    }
    return nullptr;
}

const TransferJobRecord* get_job_immutable(int32_t id,
                                           const std::vector<TransferJobRecord>& jobs) {
    for (const auto& job : jobs) {
        if (job.id == id) return &job;
    }
    return nullptr;
}

std::string handle_read_jobs(std::vector<TransferJobRecord>& jobs, hbb_common::Stream& stream) {
    // init_jobs pass
    std::vector<int32_t> failed;
    for (auto& job : jobs) {
        if (job.is_last_job) continue;
        if (job.skip_unreadable) {
            const auto skipped = job.skip_unreadable_files();
            for (const auto& [file_num, err] : skipped) {
                if (!stream.send(new_skip_error(job.id, err, file_num))) {
                    throw std::runtime_error("send skip error failed");
                }
            }
        }
        try {
            job.init_data_stream(stream);
        } catch (const std::exception& e) {
            failed.push_back(job.id);
            if (!stream.send(new_error(job.id, e.what(), job.file_num))) {
                throw std::runtime_error("send init error failed");
            }
        }
    }
    for (int32_t id : failed) {
        (void)remove_job(id, jobs);
    }

    std::string job_log;
    std::vector<int32_t> finished;
    for (auto& job : jobs) {
        if (job.is_last_job) continue;
        try {
            const auto block = job.read_block();
            if (block.has_value()) {
                if (!stream.send(new_block(*block))) {
                    throw std::runtime_error("send block failed");
                }
            } else if (job.job_completed()) {
                job_log = serialize_transfer_job(job, true, false, "");
                finished.push_back(job.id);
                if (const auto err = job.job_error()) {
                    job_log = serialize_transfer_job(job, false, false, *err);
                    if (!stream.send(new_error(job.id, *err, job.file_num))) {
                        throw std::runtime_error("send job error failed");
                    }
                } else {
                    if (!stream.send(new_done(job.id, job.file_num))) {
                        throw std::runtime_error("send done failed");
                    }
                }
            }
        } catch (const std::exception& e) {
            finished.push_back(job.id);
            if (!stream.send(new_error(job.id, e.what(), job.file_num))) {
                throw std::runtime_error("send read error failed");
            }
        }
        break;
    }
    for (int32_t id : finished) {
        (void)remove_job(id, jobs);
    }
    return job_log;
}

void transform_windows_path(std::vector<hbb::FileEntry>& entries) {
    for (auto& entry : entries) {
        std::string name = entry.name();
        std::replace(name.begin(), name.end(), '\\', '/');
        entry.set_name(std::move(name));
    }
}

}  // namespace base::fs
