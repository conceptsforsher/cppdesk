// SPDX-License-Identifier: AGPL-3.0-only
// portable.hpp — C++20 translation of modern libs/portable
// (src/bin_reader.rs, src/ui.rs, src/main.rs; 8cf2266, 1.5.5).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace portable {

// --- bin_reader.rs constants -------------------------------------------------
inline constexpr size_t kLengthSize = 4;
inline constexpr std::string_view kIdentifier = "rustdesk";
inline constexpr size_t kIdentifierLength = 8;
inline constexpr size_t kMd5Length = 32;
inline constexpr size_t kBufSize = 4096;
inline constexpr std::string_view kPackageResourceName = "RDPKG";

// --- main.rs constants -------------------------------------------------------
inline constexpr std::string_view kAppMetadataConfig = "meta.toml";
inline constexpr std::string_view kMetaLinePrefixTimestamp = "timestamp = ";
inline constexpr std::string_view kMetaLinePrefixFile = "file = ";
inline constexpr std::string_view kAppPrefix = "rustdesk";
inline constexpr std::string_view kVerifiedUpdateFilePrefix = "rustdesk-verified-";
inline constexpr std::string_view kAppnameRuntimeEnvKey = "RUSTDESK_APPNAME";
inline constexpr std::string_view kSetForegroundWindowEnvKey = "SET_FOREGROUND_WINDOW";
inline constexpr std::string_view kRuntimeBrokerExe =
    "C:\\Windows\\System32\\RuntimeBroker.exe";
inline constexpr std::string_view kWinTopmostInjectedProcessExe =
    "RuntimeBroker_rustdesk.exe";

// --- ui.rs constants ---------------------------------------------------------
inline constexpr int32_t kGifSize = 32;
inline constexpr std::array<uint8_t, 3> kBgColor = {90, 90, 120};
inline constexpr std::array<uint8_t, 3> kBorderColor = {40, 40, 40};
inline constexpr uint64_t kGifDelayMs = 30;
inline constexpr int32_t kGridCols = 7;
inline constexpr int32_t kGridRows = 3;
inline constexpr int32_t kBorderWidth = 1;

// --- bin_reader ---
struct BinaryData {
    std::string md5_code;  // 32 bytes (lowercase hex string or raw 32-byte digest)
    std::vector<uint8_t> raw;
    std::string path;

    // Matches BinaryData::decompress in bin_reader.rs. Supports zstd-compressed
    // payloads (using hbb_common::decompress_with_limit) and raw payloads.
    std::vector<uint8_t> decompress() const;

    // Matches BinaryData::write_to_file. Returns true if written, false if skipped
    // because the existing file's MD5 matched md5_code.
    bool write_to_file(const std::filesystem::path& prefix,
                       std::ostream* log_out = nullptr) const;
};

struct ParsedBlob {
    std::vector<BinaryData> files;
    std::string exe;
};

struct BinaryReader {
    std::vector<BinaryData> files;
    std::string exe;
    std::vector<std::string> package_paths;

    static BinaryReader from_blobs(const std::vector<uint8_t>& embedded_blob,
                                   const std::optional<std::vector<uint8_t>>& package_blob);

    static BinaryReader from_embedded();

    // Sets 0755 permissions on (<prefix>/<exe>) on POSIX platforms.
    void configure_permission(const std::filesystem::path& prefix) const;
};

// Replaces '\' with '/', strips leading "./", and lowercases ASCII characters.
std::string normalize_path(std::string_view path);

// Computes lowercase 32-char hex MD5 digest.
std::string md5_hex(const uint8_t* data, size_t len);
std::string md5_hex(const std::vector<uint8_t>& data);

// Parses the binary blob format written by generate.py / pack_blob.
std::optional<ParsedBlob> parse_blob(const uint8_t* blob, size_t len);
std::optional<ParsedBlob> parse_blob(const std::vector<uint8_t>& blob);

// Packs files and executable name into the binary blob format.
std::vector<uint8_t> pack_blob(const std::vector<BinaryData>& files, std::string_view exe);

// Distinguishes an absent package (nullopt) from a malformed package.
ParsedBlob parse_package_blob(const std::optional<std::vector<uint8_t>>& blob);

// Folds a per-customer package into the generic payload.
ParsedBlob merge_payloads(ParsedBlob embedded, ParsedBlob package);

// Appends/reads a binary package trailer to/from a portable executable image.
std::vector<uint8_t> append_binary_trailer(const std::vector<uint8_t>& executable,
                                           const std::vector<BinaryData>& files,
                                           std::string_view exe);
std::optional<ParsedBlob> read_binary_trailer(const std::vector<uint8_t>& file_bytes);

// Reads RCDATA "RDPKG" resource from running Windows image; nullopt elsewhere.
std::optional<std::vector<uint8_t>> read_resource_rdpkg();

// --- main.rs helpers ---
std::string app_dir_name(std::string_view exe);

bool is_timestamp_matches(std::string_view app_metadata, const std::filesystem::path& dir,
                          uint64_t& ts);

void write_meta(const std::filesystem::path& dir, uint64_t ts,
                const std::vector<std::string>& package_paths);

std::vector<std::string> previous_package_files(const std::filesystem::path& dir);

// Rebuilds relative path from plain components, rejecting escaping paths,
// drive-relative names containing ':', and empty paths.
std::optional<std::filesystem::path> resolve_within(const std::filesystem::path& dir,
                                                    std::string_view relative);

std::vector<std::string> remove_dropped_package_files_with(
    const std::filesystem::path& dir, const std::vector<std::string>& current,
    const std::function<bool(const std::filesystem::path&)>& remove_file);

std::vector<std::string> remove_dropped_package_files(const std::filesystem::path& dir,
                                                      const std::vector<std::string>& current);

struct SetupOptions {
    std::optional<std::filesystem::path> dir;
    bool clear = false;
    std::vector<std::string> args;
    bool ui = false;
    std::string app_metadata;
};

struct SetupResult {
    std::optional<std::filesystem::path> exe_path;
    bool ui = false;
    uint64_t timestamp = 0;
};

SetupResult setup_portable(const BinaryReader& reader, const SetupOptions& opts);

bool is_quick_support_exe(std::string_view exe);
bool is_verified_update_exe(std::string_view filename);
bool is_windows_7();
bool use_null_stdio();

struct LaunchCommand {
    std::string executable;
    std::vector<std::string> args;
    std::map<std::string, std::string> env;
    bool null_stdio = false;
    bool create_no_window = false;
};

LaunchCommand build_execute_command(const std::filesystem::path& exe_path,
                                    const std::vector<std::string>& args, bool ui,
                                    const std::filesystem::path& current_exe,
                                    bool win7 = false);

bool execute(const std::filesystem::path& path, const std::vector<std::string>& args,
             bool ui, bool dry_run = false);

void copy_runtime_broker(const std::filesystem::path& dir,
                         const std::optional<std::filesystem::path>& broker_src = std::nullopt);

struct PortableMainArgs {
    std::string arg_exe;
    std::vector<std::string> args;
    bool click_setup = false;
    bool quick_support = false;
    bool silent_install = false;
    bool update_flag = false;
};

PortableMainArgs parse_main_args(const std::vector<std::string>& argv);

int run_portable_main(const std::vector<std::string>& argv, bool dry_run = false,
                      const std::filesystem::path& override_dir = {});

// --- ui.rs abstraction ---
struct SplashUiState {
    static constexpr int32_t window_width = kGifSize * kGridCols + 2 * kBorderWidth;
    static constexpr int32_t window_height = kGifSize * kGridRows + 2 * kBorderWidth;

    size_t gif_frame_count = 0;
    size_t gif_index = 0;
    bool timer_running = false;
    bool handlers_bound = false;
    bool dispatched = false;
    bool exited = false;

    void load_gif(size_t frame_count);
    size_t update_gif();
    void start_timer();
    void stop_timer();
    void exit();
    void unbind_handlers();
};

void setup_splash_ui_async();

}  // namespace portable
