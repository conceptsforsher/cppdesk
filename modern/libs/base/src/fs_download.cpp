// SPDX-License-Identifier: AGPL-3.0-only
// fs_download.cpp — complete port of modern libs/base/src/fs/download.rs.
#include <base/fs_download.hpp>

#include <hbb_common/compress.hpp>

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace base::fs {
namespace {

constexpr uint64_t kSingleLinkCount = 1;

bool is_ascii_alpha(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

void validate_no_symlink_components(const std::filesystem::path& base, const std::string& name) {
    if (name.empty()) return;
    std::filesystem::path current = base;
    const std::filesystem::path p(name);
    for (const auto& component : p) {
        const std::string part = component.string();
        if (part == ".") continue;
        if (part == ".." || component.has_root_path() || component.has_root_name()) {
            throw std::runtime_error("invalid file name component");
        }
        current /= component;
        std::error_code ec;
        const auto st = std::filesystem::symlink_status(current, ec);
        if (!ec && std::filesystem::is_symlink(st)) {
            throw std::runtime_error("symlink path component is not allowed");
        }
        if (ec && ec != std::errc::no_such_file_or_directory &&
            ec != std::errc::not_a_directory) {
            throw std::runtime_error("failed to validate path component '" + current.string() +
                                     "': " + ec.message());
        }
    }
}

void write_all_fd(int fd, const uint8_t* data, size_t len) {
    size_t offset = 0;
    while (offset < len) {
        const ssize_t n = ::write(fd, data + offset, len - offset);
        if (n < 0) {
            if (errno == EINTR) continue;
            throw std::system_error(errno, std::generic_category(), "write download block");
        }
        offset += static_cast<size_t>(n);
    }
}

std::string target_with_suffix(const std::filesystem::path& target, const char* suffix) {
    return target.string() + suffix;
}

}  // namespace

std::optional<uint32_t> DownloadState::confirmation_offset_for(int32_t file_num) const {
    if (!confirmation.has_value()) return std::nullopt;
    if (confirmation->first != file_num) return std::nullopt;
    return confirmation->second;
}

void validate_download_component(const std::string& name) {
    validate_file_name_no_traversal(name);
    if (name.empty() || name == "." || name.find('/') != std::string::npos) {
        throw std::runtime_error("invalid download file name: " + name);
    }
#if defined(_WIN32)
    if (name.find_first_of("\\:<>\"|?*") != std::string::npos ||
        (!name.empty() && (name.back() == '.' || name.back() == ' '))) {
        throw std::runtime_error("invalid Windows download file name: " + name);
    }
#endif
    (void)is_ascii_alpha;
}

std::filesystem::path validated_target(const std::filesystem::path& base, const std::string& name) {
    const std::filesystem::path parent = base.parent_path();
    if (parent.empty()) {
        throw std::runtime_error("download destination has no parent");
    }
    const std::string leaf = base.filename().string();
    if (leaf.empty()) {
        throw std::runtime_error("invalid download destination");
    }
    validate_download_component(leaf);
#if defined(_WIN32)
    {
        size_t start = 0;
        while (start <= name.size()) {
            size_t end = name.find_first_of("/\\", start);
            const size_t stop = end == std::string::npos ? name.size() : end;
            const std::string part = name.substr(start, stop - start);
            if (!part.empty()) {
                validate_download_component(part);
            }
            if (end == std::string::npos) break;
            start = end + 1;
        }
    }
#endif
    validate_no_symlink_components(parent, leaf);
    std::filesystem::path target;
    if (name.empty()) {
        target = base;
    } else {
        target = join_validated_path(base, name);
    }
    const std::filesystem::path target_parent = target.parent_path();
    const std::string target_leaf = target.filename().string();
    if (target_parent.empty()) {
        throw std::runtime_error("download file has no parent");
    }
    if (target_leaf.empty()) {
        throw std::runtime_error("invalid download file name");
    }
    for (const char* suffix : {".download", ".digest"}) {
        validate_no_symlink_components(target_parent, target_leaf + suffix);
    }
    return target;
}

void validate_resume_file(int fd) {
#if defined(_WIN32)
    HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(fd));
    if (handle == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("download resume staging path is not a regular file");
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info)) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                "GetFileInformationByHandle");
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        throw std::runtime_error("download resume staging path is not a regular file");
    }
    const uint64_t links = static_cast<uint64_t>(info.nNumberOfLinks);
#else
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        throw std::system_error(errno, std::generic_category(), "fstat resume file");
    }
    if (!S_ISREG(st.st_mode)) {
        throw std::runtime_error("download resume staging path is not a regular file");
    }
    const uint64_t links = static_cast<uint64_t>(st.st_nlink);
#endif
    if (links != kSingleLinkCount) {
        throw std::runtime_error("hard-linked download resume staging file is not allowed");
    }
}

int open_resume_file(const std::filesystem::path& staging_path, uint32_t offset) {
#if defined(_WIN32)
    const int fd = ::_wopen(staging_path.c_str(), _O_WRONLY | _O_BINARY);
    if (fd < 0) {
        throw std::system_error(errno, std::generic_category(),
                                "open resume file: " + staging_path.string());
    }
    try {
        validate_resume_file(fd);
        const int64_t len = ::_lseeki64(fd, 0, SEEK_END);
        if (len < 0) {
            throw std::system_error(errno, std::generic_category(), "seek end resume file");
        }
        if (static_cast<uint64_t>(len) != static_cast<uint64_t>(offset)) {
            throw std::runtime_error("download resume offset does not match staging file size");
        }
        if (::_lseeki64(fd, static_cast<int64_t>(offset), SEEK_SET) < 0) {
            throw std::system_error(errno, std::generic_category(), "seek resume file");
        }
    } catch (...) {
        ::_close(fd);
        throw;
    }
    return fd;
#else
    int flags = O_WRONLY;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    const int fd = ::open(staging_path.c_str(), flags);
    if (fd < 0) {
        throw std::system_error(errno, std::generic_category(),
                                "open resume file: " + staging_path.string());
    }
    try {
        struct stat st {};
        if (::fstat(fd, &st) != 0) {
            throw std::system_error(errno, std::generic_category(), "fstat resume file");
        }
        if (!S_ISREG(st.st_mode)) {
            throw std::runtime_error("download resume staging path is not a regular file");
        }
        if (static_cast<uint64_t>(st.st_nlink) != kSingleLinkCount) {
            throw std::runtime_error("hard-linked download resume staging file is not allowed");
        }
        if (static_cast<uint64_t>(st.st_size) != static_cast<uint64_t>(offset)) {
            throw std::runtime_error("download resume offset does not match staging file size");
        }
        if (::lseek(fd, static_cast<off_t>(offset), SEEK_SET) < 0) {
            throw std::system_error(errno, std::generic_category(), "seek resume file");
        }
    } catch (...) {
        ::close(fd);
        throw;
    }
    return fd;
#endif
}

void remove_if_exists(const std::filesystem::path& path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) {
        throw std::system_error(ec, "remove_if_exists: " + path.string());
    }
}

void start_download_staging(const std::filesystem::path& target, const DigestInfo& digest) {
    const std::filesystem::path parent = target.parent_path();
    if (!parent.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);
        if (ec) throw std::system_error(ec, "create parent directory");
    }
    const std::filesystem::path staging(target_with_suffix(target, ".download"));
    const std::filesystem::path digest_path(target_with_suffix(target, ".digest"));
    remove_if_exists(staging);

#if defined(_WIN32)
    const int fd = ::_wopen(staging.c_str(),
                            _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY,
                            _S_IREAD | _S_IWRITE);
    if (fd < 0) {
        throw std::system_error(errno, std::generic_category(),
                                "create staging file: " + staging.string());
    }
    ::_close(fd);
#else
    int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int fd = ::open(staging.c_str(), flags, 0600);
    if (fd < 0) {
        throw std::system_error(errno, std::generic_category(),
                                "create staging file: " + staging.string());
    }
    ::close(fd);
#endif

    remove_if_exists(digest_path);
    const std::string serialized = digest.to_string();

#if defined(_WIN32)
    const int dfd = ::_wopen(digest_path.c_str(),
                             _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY,
                             _S_IREAD | _S_IWRITE);
    if (dfd < 0) {
        throw std::system_error(errno, std::generic_category(),
                                "create digest file: " + digest_path.string());
    }
    try {
        write_all_fd(dfd, reinterpret_cast<const uint8_t*>(serialized.data()), serialized.size());
        ::_commit(dfd);
    } catch (...) {
        ::_close(dfd);
        throw;
    }
    ::_close(dfd);
#else
    const int dfd = ::open(digest_path.c_str(), flags, 0600);
    if (dfd < 0) {
        throw std::system_error(errno, std::generic_category(),
                                "create digest file: " + digest_path.string());
    }
    try {
        write_all_fd(dfd, reinterpret_cast<const uint8_t*>(serialized.data()), serialized.size());
        ::fsync(dfd);
    } catch (...) {
        ::close(dfd);
        throw;
    }
    ::close(dfd);
#endif
}

int resume_download_staging(const std::filesystem::path& target, uint32_t offset) {
    std::error_code ec;
    if (std::filesystem::exists(target, ec) && !ec) {
        throw std::runtime_error("download overwrite requires confirmation");
    }
    const std::filesystem::path digest_path(target_with_suffix(target, ".digest"));
    const auto digest_st = std::filesystem::status(digest_path, ec);
    if (ec) {
        throw std::system_error(ec, "stat digest sidecar: " + digest_path.string());
    }
    if (!std::filesystem::is_regular_file(digest_st)) {
        throw std::runtime_error("download resume metadata is not a regular file");
    }
    const std::filesystem::path staging_path(target_with_suffix(target, ".download"));
    return open_resume_file(staging_path, offset);
}

void write_download_block(int fd, const hbb::FileTransferBlock& block, uint64_t& finished_size,
                          uint64_t& transferred) {
    std::vector<uint8_t> data;
    const uint8_t* ptr = nullptr;
    size_t len = 0;
    if (block.compressed()) {
        data.assign(block.data().begin(), block.data().end());
        data = hbb_common::decompress(data);
        ptr = data.data();
        len = data.size();
    } else {
        ptr = reinterpret_cast<const uint8_t*>(block.data().data());
        len = block.data().size();
    }
    if (len > 0) {
        write_all_fd(fd, ptr, len);
    }
    finished_size += static_cast<uint64_t>(len);
    transferred += static_cast<uint64_t>(block.data().size());
}

void finalize_download(const std::filesystem::path& target, uint64_t modified_time,
                       bool target_exists, std::optional<uint32_t> confirmation_offset) {
    if (target_exists && confirmation_offset != std::optional<uint32_t>{0}) {
        throw std::runtime_error("download overwrite requires confirmation");
    }
    const std::filesystem::path staging(target_with_suffix(target, ".download"));
    const std::filesystem::path digest_path(target_with_suffix(target, ".digest"));
#if defined(_WIN32)
    if (!::MoveFileExW(staging.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                "rename staging to target");
    }
#else
    if (::rename(staging.c_str(), target.c_str()) != 0) {
        throw std::system_error(errno, std::generic_category(), "rename staging to target");
    }
#endif
    remove_if_exists(digest_path);
    struct timespec times[2] {};
    times[0].tv_nsec = UTIME_OMIT;
    times[1].tv_sec = static_cast<time_t>(modified_time);
    ::utimensat(AT_FDCWD, target.c_str(), times, 0);
}

DigestCheckResult check_write_confirmation_with_staging(bool can_resume, bool job_is_resume,
                                                        bool target_exists,
                                                        const std::string& target_path,
                                                        const hbb::FileTransferDigest& digest,
                                                        bool& out_has_staging) {
    out_has_staging = false;
    const bool resume = can_resume && job_is_resume && !target_exists;
    DigestCheckResult result = is_write_need_confirmation_full(resume, target_path, digest);
    if (result.kind == DigestCheckResult::Kind::NoSuchFile) {
        std::error_code ec1;
        std::error_code ec2;
        const bool has_download =
            std::filesystem::exists(target_path + ".download", ec1) && !ec1;
        const bool has_digest = std::filesystem::exists(target_path + ".digest", ec2) && !ec2;
        if (has_download || has_digest) {
            out_has_staging = true;
            hbb::FileTransferDigest confirm;
            confirm.set_id(digest.id());
            confirm.set_file_num(digest.file_num());
            result.kind = DigestCheckResult::Kind::NeedConfirm;
            result.digest = confirm;
        }
    }
    return result;
}

}  // namespace base::fs
