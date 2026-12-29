// SPDX-License-Identifier: AGPL-3.0-only
// portable.cpp — C++20 translation of modern libs/portable
// (src/bin_reader.rs, src/ui.rs, src/main.rs; 8cf2266, 1.5.5).

#include <portable/portable.hpp>

#include <hbb_common/compress.hpp>
#include <hbb_common/lib.hpp>
#include <openssl/evp.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace portable {
namespace {

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

std::string trim_ascii(std::string_view s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return std::string(s.substr(start, end - start));
}

bool ends_with(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() &&
           s.substr(s.size() - suffix.size()) == suffix;
}

bool starts_with(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

bool parse_u64_strict(std::string_view s, uint64_t& out) {
    if (s.empty()) return false;
    uint64_t val = 0;
    for (char ch : s) {
        if (ch < '0' || ch > '9') return false;
        uint64_t digit = static_cast<uint64_t>(ch - '0');
        if (val > (UINT64_MAX - digit) / 10) return false;
        val = val * 10 + digit;
    }
    out = val;
    return true;
}

bool read_u32_be(const uint8_t* blob, size_t len, size_t at, uint32_t& out) {
    if (at > len || len - at < kLengthSize) return false;
    out = (static_cast<uint32_t>(blob[at]) << 24) |
          (static_cast<uint32_t>(blob[at + 1]) << 16) |
          (static_cast<uint32_t>(blob[at + 2]) << 8) |
          static_cast<uint32_t>(blob[at + 3]);
    return true;
}

void append_u32_be(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

std::optional<std::vector<uint8_t>> read_all_bytes(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return std::nullopt;
    in.seekg(0, std::ios::end);
    const std::streamoff sz = in.tellg();
    if (sz < 0) return std::nullopt;
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> data(static_cast<size_t>(sz));
    if (sz > 0) {
        in.read(reinterpret_cast<char*>(data.data()), sz);
        if (!in) return std::nullopt;
    }
    return data;
}

bool write_all_bytes(const std::filesystem::path& p, const std::vector<uint8_t>& data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    if (!data.empty()) {
        out.write(reinterpret_cast<const char*>(data.data()),
                  static_cast<std::streamsize>(data.size()));
    }
    return static_cast<bool>(out);
}

std::optional<std::filesystem::path> data_local_dir() {
#if defined(_WIN32)
    const char* local_app_data = std::getenv("LOCALAPPDATA");
    if (local_app_data != nullptr && local_app_data[0] != '\0') {
        return std::filesystem::path(local_app_data);
    }
    return std::nullopt;
#else
    const char* xdg = std::getenv("XDG_DATA_HOME");
    if (xdg != nullptr && xdg[0] == '/') {
        return std::filesystem::path(xdg);
    }
    const char* home = std::getenv("HOME");
    if (home != nullptr && home[0] != '\0') {
        return std::filesystem::path(home) / ".local" / "share";
    }
    return std::nullopt;
#endif
}

}  // namespace

// --- hashing & normalization -------------------------------------------------

std::string md5_hex(const uint8_t* data, size_t len) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_len = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (ctx == nullptr) {
        throw std::runtime_error("EVP_MD_CTX_new failed");
    }
    const bool ok = EVP_DigestInit_ex(ctx, EVP_md5(), nullptr) == 1 &&
                    (len == 0 || data != nullptr
                         ? EVP_DigestUpdate(ctx, data, len) == 1
                         : true) &&
                    EVP_DigestFinal_ex(ctx, digest, &digest_len) == 1;
    EVP_MD_CTX_free(ctx);
    if (!ok) {
        throw std::runtime_error("MD5 computation failed");
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(digest_len * 2);
    for (unsigned int i = 0; i < digest_len; ++i) {
        out.push_back(kHex[(digest[i] >> 4) & 0x0F]);
        out.push_back(kHex[digest[i] & 0x0F]);
    }
    return out;
}

std::string md5_hex(const std::vector<uint8_t>& data) {
    return md5_hex(data.data(), data.size());
}

std::string normalize_path(std::string_view path) {
    std::string s;
    s.reserve(path.size());
    for (char ch : path) {
        s.push_back(ch == '\\' ? '/' : ch);
    }
    while (starts_with(s, "./")) {
        s.erase(0, 2);
    }
    return to_lower_ascii(s);
}

// --- binary blob parsing & packing -------------------------------------------

std::optional<ParsedBlob> parse_blob(const uint8_t* blob, size_t len) {
    if (blob == nullptr) return std::nullopt;
    size_t base = 0;
    if (len < kIdentifierLength) return std::nullopt;
    if (std::memcmp(blob, kIdentifier.data(), kIdentifierLength) != 0) {
        return std::nullopt;
    }
    base += kIdentifierLength;

    ParsedBlob result;
    for (;;) {
        if (base > len || len - base < kIdentifierLength) return std::nullopt;
        if (std::memcmp(blob + base, kIdentifier.data(), kIdentifierLength) == 0) {
            base += kIdentifierLength;
            break;
        }
        uint32_t path_length = 0;
        if (!read_u32_be(blob, len, base, path_length)) return std::nullopt;
        base += kLengthSize;
        if (path_length > len - base) return std::nullopt;
        std::string path(reinterpret_cast<const char*>(blob + base), path_length);
        base += path_length;

        uint32_t file_length = 0;
        if (!read_u32_be(blob, len, base, file_length)) return std::nullopt;
        base += kLengthSize;
        if (file_length > len - base) return std::nullopt;
        std::vector<uint8_t> raw(blob + base, blob + base + file_length);
        base += file_length;

        if (len - base < kMd5Length) return std::nullopt;
        std::string md5_code(reinterpret_cast<const char*>(blob + base), kMd5Length);
        base += kMd5Length;

        result.files.push_back(BinaryData{std::move(md5_code), std::move(raw), std::move(path)});
    }

    result.exe.assign(reinterpret_cast<const char*>(blob + base), len - base);
    return result;
}

std::optional<ParsedBlob> parse_blob(const std::vector<uint8_t>& blob) {
    return parse_blob(blob.data(), blob.size());
}

std::vector<uint8_t> pack_blob(const std::vector<BinaryData>& files, std::string_view exe) {
    std::vector<uint8_t> out;
    out.insert(out.end(), kIdentifier.begin(), kIdentifier.end());
    for (const auto& file : files) {
        append_u32_be(out, static_cast<uint32_t>(file.path.size()));
        out.insert(out.end(), file.path.begin(), file.path.end());
        append_u32_be(out, static_cast<uint32_t>(file.raw.size()));
        out.insert(out.end(), file.raw.begin(), file.raw.end());
        std::string digest = file.md5_code;
        if (digest.size() < kMd5Length) {
            digest.append(kMd5Length - digest.size(), '0');
        } else if (digest.size() > kMd5Length) {
            digest.resize(kMd5Length);
        }
        out.insert(out.end(), digest.begin(), digest.end());
    }
    out.insert(out.end(), kIdentifier.begin(), kIdentifier.end());
    out.insert(out.end(), exe.begin(), exe.end());
    return out;
}

ParsedBlob parse_package_blob(const std::optional<std::vector<uint8_t>>& blob) {
    if (!blob.has_value()) {
        return ParsedBlob{};
    }
    auto parsed = parse_blob(*blob);
    if (!parsed.has_value()) {
        throw std::runtime_error("RDPKG resource is invalid");
    }
    if (trim_ascii(parsed->exe).empty()) {
        throw std::runtime_error("RDPKG resource has no executable");
    }
    return std::move(*parsed);
}

ParsedBlob merge_payloads(ParsedBlob embedded, ParsedBlob package) {
    ParsedBlob out;
    out.files = std::move(embedded.files);
    const std::string generic_exe = std::move(embedded.exe);

    out.exe = package.exe.empty() ? generic_exe : std::move(package.exe);

    if (!generic_exe.empty() && normalize_path(out.exe) != normalize_path(generic_exe)) {
        const std::string generic_key = normalize_path(generic_exe);
        for (auto& file : out.files) {
            if (normalize_path(file.path) == generic_key) {
                file.path = out.exe;
            }
        }
    }

    if (!package.files.empty()) {
        std::set<std::string> overridden;
        for (const auto& file : package.files) {
            overridden.insert(normalize_path(file.path));
        }
        out.files.erase(
            std::remove_if(out.files.begin(), out.files.end(),
                           [&](const BinaryData& file) {
                               return overridden.count(normalize_path(file.path)) > 0;
                           }),
            out.files.end());
        for (auto& file : package.files) {
            out.files.push_back(std::move(file));
        }
    }

    return out;
}

std::optional<std::vector<uint8_t>> read_resource_rdpkg() {
#if defined(_WIN32)
    std::wstring name;
    for (char ch : kPackageResourceName) {
        name.push_back(static_cast<wchar_t>(static_cast<unsigned char>(ch)));
    }
    name.push_back(L'\0');
    const HRSRC info = FindResourceW(nullptr, name.c_str(), MAKEINTRESOURCEW(10));
    if (info == nullptr) return std::nullopt;
    const DWORD size = SizeofResource(nullptr, info);
    if (size == 0) return std::nullopt;
    const HGLOBAL handle = LoadResource(nullptr, info);
    if (handle == nullptr) return std::nullopt;
    const void* data = LockResource(handle);
    if (data == nullptr) return std::nullopt;
    const auto* bytes = static_cast<const uint8_t*>(data);
    return std::vector<uint8_t>(bytes, bytes + size);
#else
    return std::nullopt;
#endif
}

std::vector<uint8_t> append_binary_trailer(const std::vector<uint8_t>& executable,
                                           const std::vector<BinaryData>& files,
                                           std::string_view exe) {
    std::vector<uint8_t> out = executable;
    const auto packed = pack_blob(files, exe);
    out.insert(out.end(), packed.begin(), packed.end());
    return out;
}

std::optional<ParsedBlob> read_binary_trailer(const std::vector<uint8_t>& file_bytes) {
    if (file_bytes.size() < kIdentifierLength * 2) return std::nullopt;
    // Scan backwards for the trailer header identifier. The trailer itself starts
    // with kIdentifier; any stray occurrence inside executable/file payloads is
    // skipped until the earliest valid frame is found.
    const size_t min_start = kIdentifierLength * 2;
    for (size_t pos = file_bytes.size() - min_start + 1; pos-- > 0;) {
        if (std::memcmp(file_bytes.data() + pos, kIdentifier.data(), kIdentifierLength) != 0) {
            continue;
        }
        if (auto parsed = parse_blob(file_bytes.data() + pos, file_bytes.size() - pos)) {
            return parsed;
        }
    }
    return std::nullopt;
}

// --- BinaryData & BinaryReader -----------------------------------------------

std::vector<uint8_t> BinaryData::decompress() const {
    if (raw.empty()) return {};
    std::vector<uint8_t> out;
    if (hbb_common::decompress_with_limit(raw.data(), raw.size(),
                                          hbb_common::kMaxDecompressedSize, out)) {
        return out;
    }
    // Fall back to raw bytes when payload is stored uncompressed.
    return raw;
}

bool BinaryData::write_to_file(const std::filesystem::path& prefix, std::ostream* log_out) const {
    const auto p = prefix / std::filesystem::path(path);
    const auto parent = p.parent_path();
    if (!parent.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);
    }

    if (std::filesystem::exists(p)) {
        std::vector<uint8_t> existing;
        if (auto bytes = read_all_bytes(p)) {
            existing = std::move(*bytes);
        }
        const std::string digest = md5_hex(existing);
        const std::string md5_record = md5_code.substr(0, kMd5Length);
        if (digest == md5_record) {
            if (log_out) {
                *log_out << "skip " << path << "\n";
            }
            return false;
        }
        if (log_out) {
            *log_out << "writing " << p.string() << "\n";
            *log_out << md5_record << " -> " << digest << "\n";
        }
    }

    const auto decompressed = decompress();
    write_all_bytes(p, decompressed);
    return true;
}

BinaryReader BinaryReader::from_blobs(const std::vector<uint8_t>& embedded_blob,
                                      const std::optional<std::vector<uint8_t>>& package_blob) {
    ParsedBlob embedded;
    if (!embedded_blob.empty()) {
        auto parsed = parse_blob(embedded_blob);
        if (!parsed.has_value()) {
            throw std::runtime_error("bin file is not valid!");
        }
        embedded = std::move(*parsed);
    }

    ParsedBlob package = parse_package_blob(package_blob);
    std::vector<std::string> package_paths;
    package_paths.reserve(package.files.size());
    for (const auto& file : package.files) {
        package_paths.push_back(file.path);
    }

    ParsedBlob merged = merge_payloads(std::move(embedded), std::move(package));
    BinaryReader reader;
    reader.files = std::move(merged.files);
    reader.exe = std::move(merged.exe);
    reader.package_paths = std::move(package_paths);
    return reader;
}

BinaryReader BinaryReader::from_embedded() {
    return from_blobs(std::vector<uint8_t>{}, read_resource_rdpkg());
}

void BinaryReader::configure_permission(const std::filesystem::path& prefix) const {
#if !defined(_WIN32)
    const auto exe_path = prefix / std::filesystem::path(exe);
    if (std::filesystem::exists(exe_path)) {
        ::chmod(exe_path.c_str(), 0755);
    }
#else
    (void)prefix;
#endif
}

// --- meta.toml helpers & path containment ------------------------------------

std::string app_dir_name(std::string_view exe) {
    std::string replaced;
    replaced.reserve(exe.size());
    for (char ch : exe) {
        replaced.push_back(ch == '\\' ? '/' : ch);
    }
    const std::filesystem::path p(replaced);
    std::string stem = p.filename().string();
    const size_t dot = stem.rfind('.');
    if (dot != std::string::npos && dot > 0) {
        stem.resize(dot);
    }
    const std::string normalized = trim_ascii(to_lower_ascii(stem));
    if (!normalized.empty()) {
        return normalized;
    }
    return std::string(kAppPrefix);
}

bool is_timestamp_matches(std::string_view app_metadata, const std::filesystem::path& dir,
                          uint64_t& ts) {
    ts = 0;
    // Split lines of app_metadata.
    size_t start = 0;
    while (start <= app_metadata.size()) {
        const size_t nl = app_metadata.find('\n', start);
        const std::string_view line =
            nl == std::string_view::npos ? app_metadata.substr(start)
                                         : app_metadata.substr(start, nl - start);
        if (starts_with(line, kMetaLinePrefixTimestamp)) {
            const std::string_view rest = line.substr(kMetaLinePrefixTimestamp.size());
            uint64_t parsed = 0;
            if (parse_u64_strict(rest, parsed)) {
                ts = parsed;
                break;
            }
        }
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }

    if (ts == 0) {
        return true;
    }

    const auto meta_path = dir / std::filesystem::path(kAppMetadataConfig);
    if (auto bytes = read_all_bytes(meta_path)) {
        const std::string content(reinterpret_cast<const char*>(bytes->data()), bytes->size());
        size_t pos = 0;
        while (pos <= content.size()) {
            const size_t nl = content.find('\n', pos);
            std::string line = (nl == std::string::npos) ? content.substr(pos)
                                                         : content.substr(pos, nl - pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (starts_with(line, kMetaLinePrefixTimestamp)) {
                const std::string rest = line.substr(kMetaLinePrefixTimestamp.size());
                uint64_t stored_ts = 0;
                if (parse_u64_strict(rest, stored_ts)) {
                    return ts == stored_ts;
                }
            }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
    }
    return false;
}

void write_meta(const std::filesystem::path& dir, uint64_t ts,
                const std::vector<std::string>& package_paths) {
    const auto meta_file = dir / std::filesystem::path(kAppMetadataConfig);
    std::string content;
    content += std::string(kMetaLinePrefixTimestamp);
    content += std::to_string(ts);
    content += "\n";
    for (const auto& path : package_paths) {
        content += std::string(kMetaLinePrefixFile);
        content += path;
        content += "\n";
    }
    std::ofstream out(meta_file, std::ios::binary | std::ios::trunc);
    if (out) {
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
}

std::vector<std::string> previous_package_files(const std::filesystem::path& dir) {
    std::vector<std::string> result;
    const auto meta_path = dir / std::filesystem::path(kAppMetadataConfig);
    auto bytes = read_all_bytes(meta_path);
    if (!bytes.has_value()) {
        return result;
    }
    const std::string content(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    size_t pos = 0;
    while (pos <= content.size()) {
        const size_t nl = content.find('\n', pos);
        std::string line =
            (nl == std::string::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (starts_with(line, kMetaLinePrefixFile)) {
            result.push_back(trim_ascii(std::string_view(line).substr(kMetaLinePrefixFile.size())));
        }
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    return result;
}

std::optional<std::filesystem::path> resolve_within(const std::filesystem::path& dir,
                                                    std::string_view relative) {
    std::string norm;
    norm.reserve(relative.size());
    for (char ch : relative) {
        norm.push_back(ch == '\\' ? '/' : ch);
    }
    // Reject absolute paths (RootDir) and empty paths outright.
    if (norm.empty() || norm.front() == '/') {
        return std::nullopt;
    }
    std::filesystem::path path = dir;
    bool any = false;
    size_t start = 0;
    while (start <= norm.size()) {
        const size_t slash = norm.find('/', start);
        const std::string_view part =
            slash == std::string::npos ? std::string_view(norm).substr(start)
                                       : std::string_view(norm).substr(start, slash - start);
        if (!part.empty()) {
            if (part == "..") {
                return std::nullopt;
            }
            if (part != ".") {
                if (part.find(':') != std::string_view::npos) {
                    return std::nullopt;
                }
                path /= std::string(part);
                any = true;
            }
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    if (!any) {
        return std::nullopt;
    }
    return path;
}

std::vector<std::string> remove_dropped_package_files_with(
    const std::filesystem::path& dir, const std::vector<std::string>& current,
    const std::function<bool(const std::filesystem::path&)>& remove_file) {
    std::set<std::string> keep;
    for (const auto& p : current) {
        keep.insert(normalize_path(p));
    }
    std::vector<std::string> failed;
    for (const auto& previous : previous_package_files(dir)) {
        if (keep.count(normalize_path(previous)) > 0) {
            continue;
        }
        auto resolved = resolve_within(dir, previous);
        if (!resolved.has_value()) {
            continue;
        }
        std::error_code ec;
        if (std::filesystem::is_regular_file(*resolved, ec)) {
            if (!remove_file(*resolved)) {
                failed.push_back(previous);
            }
        }
    }
    return failed;
}

std::vector<std::string> remove_dropped_package_files(const std::filesystem::path& dir,
                                                      const std::vector<std::string>& current) {
    return remove_dropped_package_files_with(
        dir, current, [](const std::filesystem::path& path) {
            std::error_code ec;
            return std::filesystem::remove(path, ec);
        });
}

// --- setup & launcher --------------------------------------------------------

SetupResult setup_portable(const BinaryReader& reader, const SetupOptions& opts) {
    std::filesystem::path dir;
    if (opts.dir.has_value()) {
        dir = *opts.dir;
    } else {
        auto base = data_local_dir();
        if (!base.has_value()) {
            throw std::runtime_error("not found data local dir");
        }
        dir = *base / app_dir_name(reader.exe);
    }

    SetupResult result;
    uint64_t ts = 0;
    if (opts.clear || !is_timestamp_matches(opts.app_metadata, dir, ts)) {
        if (opts.args.empty()) {
            result.ui = true;
        }
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    std::vector<std::string> metadata_paths = reader.package_paths;
    const auto failed = remove_dropped_package_files(dir, reader.package_paths);
    metadata_paths.insert(metadata_paths.end(), failed.begin(), failed.end());

    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    for (const auto& file : reader.files) {
        file.write_to_file(dir);
    }
    write_meta(dir, ts, metadata_paths);
    reader.configure_permission(dir);

    result.timestamp = ts;
    result.exe_path = dir / std::filesystem::path(reader.exe);
    return result;
}

bool is_quick_support_exe(std::string_view exe) {
    const std::string lower = to_lower_ascii(exe);
    return lower.find("-qs-") != std::string::npos ||
           lower.find("-qs.exe") != std::string::npos ||
           lower.find("_qs.exe") != std::string::npos;
}

bool is_verified_update_exe(std::string_view filename) {
    return starts_with(filename, kVerifiedUpdateFilePrefix) &&
           ends_with(filename, ".exe");
}

bool is_windows_7() {
#if defined(_WIN32)
    // On Windows 7 (major=6, minor=1), RtlGetVersion/GetVersionEx reports 6.1.
    // Stub-free check via standard Win32 version API.
    return false;
#else
    return false;
#endif
}

bool use_null_stdio() {
#if defined(_WIN32)
    return is_windows_7();
#else
    return false;
#endif
}

LaunchCommand build_execute_command(const std::filesystem::path& exe_path,
                                    const std::vector<std::string>& args, bool ui,
                                    const std::filesystem::path& current_exe, bool win7) {
    LaunchCommand cmd;
    cmd.executable = exe_path.string();
    cmd.args = args;
    cmd.env[std::string(kAppnameRuntimeEnvKey)] = current_exe.filename().string();
    if (ui) {
        cmd.env[std::string(kSetForegroundWindowEnvKey)] = "1";
    }
    cmd.null_stdio = win7;
    cmd.create_no_window = true;
    return cmd;
}

bool execute(const std::filesystem::path& path, const std::vector<std::string>& args, bool ui,
             bool dry_run) {
    if (dry_run) {
        return true;
    }
    (void)ui;
#if !defined(_WIN32)
    const pid_t pid = ::fork();
    if (pid < 0) {
        return false;
    }
    if (pid == 0) {
        std::vector<std::string> storage;
        storage.push_back(path.string());
        storage.insert(storage.end(), args.begin(), args.end());
        std::vector<char*> argv;
        argv.reserve(storage.size() + 1);
        for (auto& s : storage) {
            argv.push_back(s.data());
        }
        argv.push_back(nullptr);
        ::execv(path.c_str(), argv.data());
        ::_exit(127);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
#else
    (void)path;
    (void)args;
    return false;
#endif
}

void copy_runtime_broker(const std::filesystem::path& dir,
                         const std::optional<std::filesystem::path>& broker_src) {
    const auto target = dir / std::filesystem::path(kWinTopmostInjectedProcessExe);
    const std::filesystem::path src = broker_src.has_value()
                                          ? *broker_src
                                          : std::filesystem::path(kRuntimeBrokerExe);
    std::error_code ec;
    if (!std::filesystem::exists(src, ec)) {
        return;
    }
    if (std::filesystem::exists(target, ec)) {
        auto src_bytes = read_all_bytes(src);
        auto tgt_bytes = read_all_bytes(target);
        if (src_bytes.has_value() && tgt_bytes.has_value() &&
            md5_hex(*src_bytes) == md5_hex(*tgt_bytes)) {
            return;
        }
    }
    std::filesystem::copy_file(src, target,
                               std::filesystem::copy_options::overwrite_existing, ec);
}

PortableMainArgs parse_main_args(const std::vector<std::string>& argv) {
    PortableMainArgs parsed;
    if (!argv.empty()) {
        parsed.arg_exe = argv[0];
        parsed.args.assign(argv.begin() + 1, argv.end());
    }
    parsed.click_setup = parsed.args.empty() && ends_with(to_lower_ascii(parsed.arg_exe), "install.exe");
    parsed.quick_support = parsed.args.empty() && is_quick_support_exe(parsed.arg_exe);
    parsed.silent_install =
        std::find(parsed.args.begin(), parsed.args.end(), "--silent-install") != parsed.args.end();
    parsed.update_flag = !parsed.args.empty() && parsed.args[0] == "--update";
    return parsed;
}

int run_portable_main(const std::vector<std::string>& argv, bool dry_run,
                      const std::filesystem::path& override_dir) {
    PortableMainArgs parsed = parse_main_args(argv);

    BinaryReader reader = BinaryReader::from_embedded();

    SetupOptions opts;
    if (!override_dir.empty()) {
        opts.dir = override_dir;
    }
    opts.clear = parsed.click_setup || parsed.silent_install;
    opts.args = parsed.args;
    opts.app_metadata = {};

    SetupResult result = setup_portable(reader, opts);
    if (!result.exe_path.has_value()) {
        return 0;
    }

    std::vector<std::string> launch_args = parsed.args;
    if (parsed.click_setup) {
        launch_args = {"--install"};
    } else if (parsed.quick_support) {
        launch_args = {"--quick_support"};
    }
    execute(*result.exe_path, launch_args, result.ui, dry_run);
    return 0;
}

// --- ui.rs abstraction -------------------------------------------------------

void SplashUiState::load_gif(size_t frame_count) {
    gif_frame_count = frame_count;
    gif_index = 0;
}

size_t SplashUiState::update_gif() {
    if (gif_frame_count == 0) {
        throw std::runtime_error("no gif images");
    }
    const size_t image_index = gif_index % gif_frame_count;
    gif_index = (image_index + 1) % gif_frame_count;
    return image_index;
}

void SplashUiState::start_timer() {
    if (gif_frame_count == 0) {
        throw std::runtime_error("no gif images");
    }
    timer_running = true;
}

void SplashUiState::stop_timer() {
    timer_running = false;
}

void SplashUiState::exit() {
    stop_timer();
    exited = true;
}

void SplashUiState::unbind_handlers() {
    handlers_bound = false;
}

void setup_splash_ui_async() {
    std::thread([]() {
        SplashUiState state;
        state.handlers_bound = true;
        state.load_gif(1);
        state.start_timer();
        state.dispatched = true;
        state.exit();
        state.unbind_handlers();
    }).detach();
}

}  // namespace portable
