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
