// SPDX-License-Identifier: AGPL-3.0-only
#include <base/fs.hpp>

#include <atomic>
#include <stdexcept>
#include <system_error>

namespace base::fs {
namespace {

std::atomic<int32_t> g_next_job_id{1};

bool is_absolute_name(const std::string& name) {
#if defined(_WIN32)
    if (name.size() >= 2) {
        const unsigned char c = static_cast<unsigned char>(name[0]);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
            if (name[1] == ':') return true;
        }
    }
    return !name.empty() && (name.front() == '/' || name.front() == '\\');
#else
    return !name.empty() && name.front() == '/';
#endif
}

}  // namespace

int32_t get_next_job_id() { return g_next_job_id.fetch_add(1); }

void update_next_job_id(int32_t id) { g_next_job_id.store(id); }

void validate_file_name_no_traversal(const std::string& name) {
    if (name.find('\0') != std::string::npos) {
        throw std::runtime_error("file name contains null bytes");
    }
    size_t start = 0;
    while (start <= name.size()) {
        size_t end = name.find('/', start);
#if defined(_WIN32)
        const size_t bs = name.find('\\', start);
        if (end == std::string::npos || (bs != std::string::npos && bs < end)) end = bs;
#endif
        const size_t stop = end == std::string::npos ? name.size() : end;
        const std::string part = name.substr(start, stop - start);
        if (!part.empty() && part == "..") {
            throw std::runtime_error("path traversal detected in file name");
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if (is_absolute_name(name)) {
        throw std::runtime_error("absolute path detected in file name");
    }
}

std::filesystem::path join_validated_path(const std::filesystem::path& base,
                                          const std::string& name) {
    validate_file_name_no_traversal(name);
    if (!name.empty()) {
        std::filesystem::path current = base;
        for (const auto& component : std::filesystem::path(name)) {
            if (component == ".") continue;
            if (component == "..") {
                throw std::runtime_error("invalid file name component");
            }
            if (component.has_root_path() || component.has_root_name()) {
                throw std::runtime_error("invalid file name component");
            }
            current /= component;
            std::error_code ec;
            const auto st = std::filesystem::symlink_status(current, ec);
            if (!ec && std::filesystem::is_symlink(st)) {
                throw std::runtime_error("symlink path component is not allowed");
            }
            if (ec && ec != std::errc::no_such_file_or_directory) {
                throw std::runtime_error("failed to validate path component '" +
                                         current.string() + "': " + ec.message());
            }
        }
    }
    return base / name;
}

}  // namespace base::fs

// --- directory listing and transfer helpers (M06b) ---------------------------
#include <hbb_common/config.hpp>
#include <hbb_common/lib.hpp>

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <fstream>

namespace base::fs {
namespace {

int64_t mtime_secs(const std::filesystem::path& p) {
    struct stat st {};
    if (::stat(p.c_str(), &st) != 0) return 0;
    return static_cast<int64_t>(st.st_mtime);
}

void append_dir_entries(const std::filesystem::path& dir, bool include_hidden,
                        hbb::FileDirectory& out) {
    std::error_code ec;
    std::filesystem::directory_iterator it(dir, ec);
    if (ec) throw std::runtime_error("read_dir: " + ec.message());
    for (const auto& entry : it) {
        const std::string name = entry.path().filename().string();
        const bool hidden = !name.empty() && name.front() == '.';
        if (hidden && !include_hidden) continue;
        std::error_code sec;
        const auto st = entry.symlink_status(sec);
        if (sec) continue;
        hbb::FileEntry e;
        e.set_name(name);
        e.set_is_hidden(hidden);
        e.set_modified_time(mtime_secs(entry.path()));
        if (std::filesystem::is_symlink(st)) {
            e.set_entry_type(std::filesystem::is_directory(entry.path(), sec) ? hbb::DirLink
                                                                              : hbb::FileLink);
            e.set_size(0);
        } else if (std::filesystem::is_directory(st)) {
            e.set_entry_type(hbb::Dir);
            e.set_size(0);
        } else if (std::filesystem::is_regular_file(st)) {
            e.set_entry_type(hbb::File);
            std::error_code fec;
            e.set_size(static_cast<uint64_t>(std::filesystem::file_size(entry.path(), fec)));
        } else {
            continue;
        }
        *out.add_entries() = std::move(e);
    }
}

std::vector<hbb::FileEntry> read_dir_recursive(const std::filesystem::path& path,
                                               const std::filesystem::path& prefix,
                                               bool include_hidden) {
    std::vector<hbb::FileEntry> files;
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec) && !ec) {
        const hbb::FileDirectory fd = read_dir(path, include_hidden);
        for (const auto& entry : fd.entries()) {
            if (entry.entry_type() == hbb::File) {
                hbb::FileEntry prefixed = entry;
                prefixed.set_name((prefix / entry.name()).string());
                files.push_back(prefixed);
            } else if (entry.entry_type() == hbb::Dir) {
                auto sub = read_dir_recursive(path / entry.name(), prefix / entry.name(),
                                              include_hidden);
                files.insert(files.end(), sub.begin(), sub.end());
            }
        }
        return files;
    }
    if (std::filesystem::is_regular_file(path, ec) && !ec) {
        hbb::FileEntry e;
        e.set_entry_type(hbb::File);
        e.set_size(static_cast<uint64_t>(std::filesystem::file_size(path, ec)));
        e.set_modified_time(mtime_secs(path));
        files.push_back(e);
        return files;
    }
    throw std::runtime_error("Not exists");
}

std::vector<hbb::FileDirectory> read_empty_dirs_recursive(const std::filesystem::path& path,
                                                          bool include_hidden) {
    std::vector<hbb::FileDirectory> dirs;
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec) && !ec) {
        hbb::FileDirectory fd = read_dir(path, include_hidden);
        bool all_links = true;
        for (const auto& entry : fd.entries()) {
            if (entry.entry_type() != hbb::FileLink && entry.entry_type() != hbb::DirLink) {
                all_links = false;
                break;
            }
        }
        if (all_links) {
            fd.clear_entries();
            dirs.push_back(std::move(fd));
        } else {
            for (const auto& entry : fd.entries()) {
                if (entry.entry_type() == hbb::Dir) {
                    auto sub = read_empty_dirs_recursive(path / entry.name(), include_hidden);
                    for (auto& d : sub) dirs.push_back(std::move(d));
                }
            }
        }
    } else if (std::filesystem::is_regular_file(path, ec) && !ec) {
        return dirs;
    } else {
        throw std::runtime_error("Not exists");
    }
    return dirs;
}

}  // namespace

hbb::FileDirectory read_dir(const std::filesystem::path& path, bool include_hidden) {
    hbb::FileDirectory dir;
    dir.set_path(get_string(path));
    append_dir_entries(path, include_hidden, dir);
    return dir;
}

std::string get_file_name(const std::filesystem::path& p) { return p.filename().string(); }

std::string get_string(const std::filesystem::path& p) { return p.string(); }

std::filesystem::path get_path(const std::string& path) { return std::filesystem::path(path); }

std::string get_home_as_string() { return hbb_common::Config::get_home().string(); }

std::vector<hbb::FileEntry> get_recursive_files(const std::string& path, bool include_hidden) {
    return read_dir_recursive(get_path(path), get_path(""), include_hidden);
}

std::vector<hbb::FileDirectory> get_empty_dirs_recursive(const std::string& path,
                                                         bool include_hidden) {
    return read_empty_dirs_recursive(get_path(path), include_hidden);
}

bool is_file_exists(const std::string& file_path) {
    std::error_code ec;
    return std::filesystem::exists(file_path, ec) && !ec;
}

bool can_enable_overwrite_detection(int64_t version) {
    return version >= hbb_common::get_version_number("1.1.10");
}

void remove_all_empty_dir(const std::string& path) {
    const auto fd = read_dir(path, true);
    for (const auto& entry : fd.entries()) {
        if (entry.entry_type() == hbb::Dir) {
            remove_all_empty_dir((std::filesystem::path(path) / entry.name()).string());
        } else if (entry.entry_type() == hbb::DirLink || entry.entry_type() == hbb::FileLink) {
            std::error_code ec;
            std::filesystem::remove(std::filesystem::path(path) / entry.name(), ec);
        }
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

void remove_file(const std::string& file) {
    std::error_code ec;
    if (!std::filesystem::remove(file, ec) || ec) {
        throw std::runtime_error("remove_file: " + (ec ? ec.message() : "not found"));
    }
}

void create_dir(const std::string& dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) throw std::runtime_error("create_dir: " + ec.message());
}

void rename_file(const std::string& path, const std::string& new_name) {
    validate_file_name_no_traversal(new_name);
    const std::filesystem::path src(path);
    const auto dst = src.parent_path() / new_name;
    std::error_code ec;
    std::filesystem::rename(src, dst, ec);
    if (ec) throw std::runtime_error("rename_file: " + ec.message());
}

void validate_listing(const std::vector<hbb::FileEntry>& entries, bool peer_windows) {
    for (const auto& entry : entries) {
        const std::string& name = entry.name();
        if (entry.entry_type() == hbb::DirDrive && name.size() == 2 && name[1] == ':' &&
            std::isalpha(static_cast<unsigned char>(name[0]))) {
            continue;
        }
        bool bad = name.empty() || name == "." || name == ".." ||
                   name.find('\0') != std::string::npos || name.find('/') != std::string::npos;
        if (!bad && peer_windows) {
            bad = name.find('\\') != std::string::npos;
            if (!bad && name.size() >= 2 && name[1] == ':' &&
                std::isalpha(static_cast<unsigned char>(name[0]))) {
                bad = true;
            }
        }
        if (bad) throw std::runtime_error("invalid file name in remote directory listing: " + name);
    }
}

void validate_download_name(const std::string& path, bool peer_windows) {
    const auto is_sep = [peer_windows](char c) { return c == '/' || (peer_windows && c == '\\'); };
    size_t end = path.size();
    while (end > 0 && is_sep(path[end - 1])) --end;
    size_t begin = end;
    while (begin > 0 && !is_sep(path[begin - 1])) --begin;
    const std::string name = path.substr(begin, end - begin);
    validate_file_name_no_traversal(name);
    if (name.empty() || name == "." || name.find('/') != std::string::npos) {
        throw std::runtime_error("invalid download file name: " + name);
    }
#if defined(_WIN32)
    if (name.find_first_of("\\:<>\"|?*") != std::string::npos || name.back() == '.' ||
        name.back() == ' ') {
        throw std::runtime_error("invalid Windows download file name: " + name);
    }
#endif
}

}  // namespace base::fs


// --- TransferJob core (M06c) -------------------------------------------------
#include <hbb_common/compress.hpp>

#include <fcntl.h>
#include <sys/stat.h>

namespace base::fs {
namespace {

constexpr size_t kReadBufSize = 128 * 1024;

void set_file_mtime(const std::filesystem::path& p, uint64_t secs) {
    struct timespec times[2] {};
    times[0].tv_nsec = UTIME_OMIT;
    times[1].tv_sec = static_cast<time_t>(secs);
    ::utimensat(AT_FDCWD, p.c_str(), times, 0);
}

bool is_compressed_file(const std::string& name) {
    const auto dot = name.rfind('.');
    if (dot == std::string::npos) return false;
    std::string ext = name.substr(dot + 1);
    for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const char* e : {"xz", "gz", "zip", "7z", "rar", "bz2", "tgz", "png", "jpg"}) {
        if (ext == e) return true;
    }
    return false;
}

}  // namespace

TransferJob TransferJob::new_write(int32_t id, const std::string& path,
                                   std::vector<hbb::FileEntry> files) {
    TransferJob job;
    uint64_t total = 0;
    for (const auto& f : files) total += f.size();
    job.id_ = id;
    job.path_ = path;
    job.files_ = std::move(files);
    job.total_size_ = total;
    // `file_num` is the current index (constructor parameter upstream), not the
    // number of files.
    job.file_num_ = 0;
    return job;
}

TransferJob TransferJob::new_read(int32_t id, const std::string& path, bool include_hidden) {
    return new_write(id, path, get_recursive_files(path, include_hidden));
}

void TransferJob::set_digest(const hbb::FileTransferDigest& digest) { digest_ = digest; }
void TransferJob::set_file_num(int32_t n) { file_num_ = n; }

std::string TransferJob::join(const std::string& name) const {
    if (name.empty()) return path_;
    return (std::filesystem::path(path_) / name).string();
}

void TransferJob::modify_time() const {
    const size_t idx = static_cast<size_t>(file_num_);
    if (idx >= files_.size()) return;
    if (file_) {
        file_->flush();
        file_->close();
        file_.reset();
    }
    const std::string target = path_ + ".download";
    std::error_code ec;
    // A read job has no staging file: modify_time() is a no-op there (upstream
    // rename fails silently, leaving the source untouched).
    if (!std::filesystem::exists(target, ec) || ec) return;
    // POSIX rename replaces an existing destination; remove explicitly so the
    // error (if any) is not hidden behind platform differences.
    std::filesystem::remove(path_, ec);
    ec.clear();
    std::filesystem::rename(target, path_, ec);
    if (ec) {
        throw std::system_error(ec, "rename download file");
    }
    set_file_mtime(std::filesystem::path(path_), files_[idx].modified_time());
}

bool TransferJob::write(const hbb::FileTransferBlock& block) {
    if (!file_) {
        file_.emplace(path_ + ".download",
                      std::ios::binary | std::ios::out | std::ios::in | std::ios::trunc);
        if (!file_->is_open()) return false;
    }
    std::vector<uint8_t> data(block.data().begin(), block.data().end());
    if (block.compressed()) data = hbb_common::decompress(data);
    if (!data.empty()) {
        file_->write(reinterpret_cast<const char*>(data.data()),
                     static_cast<std::streamsize>(data.size()));
        if (!*file_) return false;
    }
    finished_size_ = block.file_num();
    transfered_ += block.data().size();
    return true;
}

void TransferJob::remove_download_file() {
    std::error_code ec;
    std::filesystem::remove(path_ + ".download", ec);
}

std::optional<hbb::FileTransferBlock> TransferJob::read() {
    const size_t idx = static_cast<size_t>(file_num_);
    if (idx >= files_.size()) return std::nullopt;
    if (!file_) {
        file_.emplace(path_, std::ios::binary | std::ios::in);
        if (!file_->is_open()) return std::nullopt;
    }
    file_->seekg(static_cast<std::streamoff>(finished_size_), std::ios::beg);
    std::vector<uint8_t> buf(kReadBufSize);
    file_->read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    const auto n = static_cast<size_t>(file_->gcount());
    buf.resize(n);
    if (n == 0) {
        modify_time();
        file_.reset();
        return std::nullopt;
    }
    hbb::FileTransferBlock block;
    block.set_id(id_);
    block.set_file_num(static_cast<int32_t>(finished_size_));
    bool compressed = false;
    if (!is_compressed_file(path_)) {
        const auto tmp = hbb_common::compress(buf.data(), buf.size());
        if (tmp.size() < buf.size()) {
            buf = tmp;
            compressed = true;
        }
    }
    block.set_data(buf.data(), buf.size());
    block.set_compressed(compressed);
    finished_size_ += n;
    transfered_ += n;
    return block;
}

bool TransferJob::is_download() const { return download_; }

DigestCheckResult is_write_need_confirmation(bool is_resume, const std::string& file_path,
                                             const hbb::FileTransferDigest& digest) {
    (void)is_resume;  // resume/.digest JSON cache ported with download resume
    std::error_code ec;
    const std::filesystem::path path(file_path);
    if (std::filesystem::exists(path, ec) && !ec && std::filesystem::is_regular_file(path, ec)) {
        const auto size = static_cast<uint64_t>(std::filesystem::file_size(path, ec));
        if (ec) return {DigestCheckResult::Kind::NoSuchFile, {}};
        struct stat st {};
        const uint64_t mtime =
            ::stat(file_path.c_str(), &st) == 0 ? static_cast<uint64_t>(st.st_mtime) : 0;
        hbb::FileTransferDigest local;
        local.set_id(digest.id());
        local.set_file_num(digest.file_num());
        local.set_last_modified(mtime);
        local.set_file_size(size);
        local.set_is_identical(mtime != 0 && mtime == digest.last_modified() &&
                               size == digest.file_size());
        return {DigestCheckResult::Kind::NeedConfirm, local};
    }
    return {DigestCheckResult::Kind::NoSuchFile, {}};
}

}  // namespace base::fs
