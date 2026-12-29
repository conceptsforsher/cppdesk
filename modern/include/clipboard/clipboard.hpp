// SPDX-License-Identifier: AGPL-3.0-only
// clipboard.hpp — C++20 translation of modern libs/clipboard (rustdesk@8cf2266, v1.5.5)
// plus multi-format X11/system clipboard (Text, HTML, RTF, ImageRGBA, ImagePNG,
// Special, URI-list) and MS-RDPECLIP Cliprdr file copy-paste RPC & streaming.
#pragma once

#include <hbb_common/mpsc.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace clipboard {

// MS-RDPECLIP FILEDESCRIPTORW constants (exact parity with libs/clipboard/src/platform/unix/).
inline constexpr size_t kFileDescriptorSize = 592;
inline constexpr size_t kFileNameCodeUnits = 260;
inline constexpr size_t kFileNameFieldSize = kFileNameCodeUnits * 2;  // 520 bytes UTF-16LE
inline constexpr uint64_t kLdapEpochDelta = 116444736000000000ULL;
inline constexpr uint64_t kMaxRangeRead = 16ULL * 1024ULL * 1024ULL;
inline constexpr size_t kMaxRetiredClipFiles = 4;

inline constexpr uint32_t kFlagsFdAttributes = 0x00000004u;
inline constexpr uint32_t kFlagsFdSize = 0x00000040u;
inline constexpr uint32_t kFlagsFdLastWrite = 0x00000020u;
inline constexpr uint32_t kFlagsFdProgressUi = 0x00004000u;
inline constexpr uint32_t kFlagsFdUnixMode = 0x80000000u;

inline constexpr uint32_t kFileContentsFlagSize = 0x00000001u;
inline constexpr uint32_t kFileContentsFlagRange = 0x00000002u;

inline constexpr int32_t kCbResponseOk = 0x0001;
inline constexpr int32_t kCbResponseFail = 0x0002;

inline constexpr uint16_t kPermRead = 0444;
inline constexpr uint16_t kPermRw = 0644;
inline constexpr uint16_t kPermSelfRo = 0400;
inline constexpr uint16_t kPermRwx = 0755;

// --- Error Types -------------------------------------------------------------

enum class CliprdrErrorKind {
    CliprdrName,
    CliprdrInit,
    CliprdrOutOfMemory,
    ClipboardInternalError,
    ClipboardOccupied,
    ConversionFailure,
    OpenClipboard,
    FileError,
    InvalidRequest,
    CommonError,
    Unknown,
};

class CliprdrError : public std::runtime_error {
public:
    CliprdrError(CliprdrErrorKind kind, const std::string& msg, uint32_t code = 0)
        : std::runtime_error(msg), kind_(kind), code_(code) {}

    CliprdrErrorKind kind() const { return kind_; }
    uint32_t code() const { return code_; }

private:
    CliprdrErrorKind kind_;
    uint32_t code_;
};

// --- Multi-Format Clipboard Content ------------------------------------------

enum class ClipboardFormat {
    Text,
    Rtf,
    Html,
    ImageRgba,
    ImagePng,
    Special,
    FileUris,
};

struct ClipboardContent {
    ClipboardFormat format = ClipboardFormat::Text;
    std::string special_name;  // MIME/format name for Special
    std::vector<uint8_t> data;
    uint32_t width = 0;   // for ImageRgba
    uint32_t height = 0;  // for ImageRgba

    static ClipboardContent text(const std::string& s) {
        ClipboardContent c;
        c.format = ClipboardFormat::Text;
        c.data.assign(s.begin(), s.end());
        return c;
    }

    std::string as_string() const { return std::string(data.begin(), data.end()); }
    bool operator==(const ClipboardContent&) const = default;
};

// Parses/formats X11 `text/uri-list` and `x-special/gnome-copied-files`.
std::vector<std::string> parse_uri_list(const std::string& raw);
std::string format_uri_list(const std::vector<std::string>& paths);
std::string format_gnome_copied_files(const std::vector<std::string>& paths, bool cut = false);
std::pair<bool, std::vector<std::string>> parse_gnome_copied_files(const std::string& raw);

// --- Cliprdr RPC Messages (1:1 with ClipboardFile in libs/clipboard/src/lib.rs) -

struct ProgressPercent {
    double percent = 0.0;
    bool is_canceled = false;
    bool is_failed = false;
};

struct ClipboardFileNotifyCallback {
    std::string type;
    std::string title;
    std::string text;
};
struct ClipboardFileMonitorReady {};
struct ClipboardFileFormatList {
    std::vector<std::pair<int32_t, std::string>> format_list;
};
struct ClipboardFileFormatListResponse {
    int32_t msg_flags = kCbResponseOk;
};
struct ClipboardFileFormatDataRequest {
    int32_t requested_format_id = 0;
};
struct ClipboardFileFormatDataResponse {
    int32_t msg_flags = kCbResponseOk;
    std::vector<uint8_t> format_data;
};
struct ClipboardFileContentsRequest {
    int32_t stream_id = 0;
    int32_t list_index = 0;
    int32_t dw_flags = 0;
    int32_t n_position_low = 0;
    int32_t n_position_high = 0;
    int32_t cb_requested = 0;
    bool have_clip_data_id = false;
    int32_t clip_data_id = 0;
};
struct ClipboardFileContentsResponse {
    int32_t msg_flags = kCbResponseOk;
    int32_t stream_id = 0;
    std::vector<uint8_t> requested_data;
};
struct ClipboardFileTryEmpty {};
struct ClipboardFileFiles {
    std::vector<std::pair<std::string, uint64_t>> files;
};

struct ClipboardFile {
    using Variant = std::variant<ClipboardFileNotifyCallback, ClipboardFileMonitorReady,
                                 ClipboardFileFormatList, ClipboardFileFormatListResponse,
                                 ClipboardFileFormatDataRequest, ClipboardFileFormatDataResponse,
                                 ClipboardFileContentsRequest, ClipboardFileContentsResponse,
                                 ClipboardFileTryEmpty, ClipboardFileFiles>;
    Variant payload;

    bool is_stopping_allowed() const;
    bool is_beginning_message() const;
    std::string to_json() const;
    static ClipboardFile from_json(const std::string& json);
};

// --- MS-RDPECLIP FileDescriptor PDU & Validation -----------------------------

enum class FileType {
    File,
    Directory,
    Symlink,
};

struct FileDescription {
    int32_t conn_id = 0;
    std::filesystem::path name;
    FileType kind = FileType::File;
    std::chrono::system_clock::time_point last_modified{};
    uint64_t size = 0;
    uint16_t perm = kPermRw;
    int32_t clip_data_id = 0;
};

// FNV-1a 32-bit hash matching upstream `file_list_id()` / `wf_cliprdr_file_list_id()`.
int32_t file_list_id(const uint8_t* data, size_t len);
int32_t file_list_id(const std::vector<uint8_t>& pdu);

// Validates that a descriptor name is normalized relative without traversal.
void validate_file_name(const std::string& name);

// Builds a 592-byte MS-RDPECLIP FILEDESCRIPTORW record for a file/directory.
std::vector<uint8_t> encode_file_descriptor(const std::filesystem::path& relative_root,
                                            const std::filesystem::path& abs_path);

// Builds the full Packed File List PDU (u32 count + N * 592-byte descriptors + 16-byte nonce).
std::vector<uint8_t> build_file_list_pdu(const std::vector<std::filesystem::path>& top_paths,
                                         std::vector<std::filesystem::path>& out_expanded_paths);

// Parses a Packed File List PDU into FileDescription entries (strict validation).
std::vector<FileDescription> parse_file_list_pdu(const std::vector<uint8_t>& pdu, int32_t conn_id);

// --- Local File Cliprdr Server (serv_files.rs) -------------------------------

class ClipFilesServer {
public:
    // Indexes the selected top-level files/directories and generates a fresh PDU + list ID.
    // Reuses cached list when fingerprints match (detects in-place edits).
    // Retires previously served lists into a ring buffer (up to kMaxRetiredClipFiles) so
    // ongoing remote pastes from earlier copies continue safely.
    void sync_files(const std::vector<std::string>& top_paths);

    // Marks the active list as served to `conn_id` and returns its PDU bytes & list ID.
    std::pair<int32_t, std::vector<uint8_t>> get_file_list_pdu(int32_t conn_id);

    // Serves a FileContentsRequest (Size or Range up to kMaxRangeRead), supporting both
    // the active list and retired lists (by `clip_data_id`) with modification checks!
    ClipboardFile serve_file_contents(int32_t conn_id, const ClipboardFileContentsRequest& req,
                                      std::optional<ClipboardFile>* out_audit_files = nullptr);

    void clear();
    size_t retired_count() const;
    int32_t current_list_id() const;

private:
    struct Entry {
        std::filesystem::path abs_path;
        std::string descriptor_name;
        uint64_t size = 0;
        std::filesystem::file_time_type mtime{};
        bool is_dir = false;
    };
    struct FileSig {
        uint64_t size = 0;
        std::filesystem::file_time_type mtime{};
        bool is_dir = false;
        bool valid = false;
        bool operator==(const FileSig&) const = default;
    };
    struct ClipList {
        std::vector<std::string> top_paths;
        std::vector<FileSig> sigs;
        std::vector<Entry> entries;
        size_t first_file_index = SIZE_MAX;
        std::vector<uint8_t> pdu;
        int32_t id = 0;
        std::vector<int32_t> served_to;
    };

    ClipList* find_list_for_request(const ClipboardFileContentsRequest& req, bool& is_retired);
    static std::vector<FileSig> compute_sigs(const std::vector<std::string>& paths);

    ClipList active_;
    std::vector<ClipList> retired_;
};

// --- CliprdrServiceContext & ContextSend (lib.rs / context_send.rs) ----------

class CliprdrServiceContext {
public:
    virtual ~CliprdrServiceContext() = default;
    virtual void set_is_stopped() = 0;
    virtual bool empty_clipboard(int32_t conn_id) = 0;
    virtual void server_clip_file(int32_t conn_id, const ClipboardFile& msg) = 0;
    virtual std::optional<ProgressPercent> get_progress_percent() const = 0;
    virtual void cancel() = 0;
};

class UnixCliprdrServiceContext : public CliprdrServiceContext {
public:
    UnixCliprdrServiceContext() = default;

    void set_local_files(const std::vector<std::string>& paths);
    void set_is_stopped() override;
    bool empty_clipboard(int32_t conn_id) override;
    void server_clip_file(int32_t conn_id, const ClipboardFile& msg) override;
    std::optional<ProgressPercent> get_progress_percent() const override;
    void cancel() override;

    bool is_stopped() const { return stopped_; }
    const std::vector<FileDescription>& remote_files() const { return remote_files_; }

private:
    bool stopped_ = false;
    bool canceled_ = false;
    ClipFilesServer server_;
    std::vector<FileDescription> remote_files_;
    double progress_percent_ = 0.0;
};

// Per-connection Cliprdr channel registry (parity with lib.rs VEC_MSG_CHANNEL).
std::optional<int32_t> get_client_conn_id(const std::string& peer_id);
std::pair<int32_t, std::shared_ptr<hbb_common::mpsc::UnboundedReceiver<ClipboardFile>>>
get_rx_cliprdr_client(const std::string& peer_id);
std::shared_ptr<hbb_common::mpsc::UnboundedReceiver<ClipboardFile>> get_rx_cliprdr_server(
    int32_t conn_id);
void remove_channel_by_conn_id(int32_t conn_id);
void send_data(int32_t conn_id, const ClipboardFile& data);

// Singleton ContextSend wrapper (parity with context_send.rs).
class ContextSend {
public:
    static bool is_enabled();
    static void enable(bool enabled);
    static void make_sure_enabled();
    static void set_is_stopped();
    static void proc(const std::function<void(CliprdrServiceContext&)>& fn);
};

// --- System Multi-Format Clipboard Backend (X11 on Linux, in-memory fallback) -

class SystemClipboard {
public:
    SystemClipboard();
    ~SystemClipboard();

    // Sets clipboard contents (multiple formats simultaneously, e.g., Text + HTML).
    bool set_contents(const std::vector<ClipboardContent>& items);

    // Reads clipboard contents for the requested formats (empty = auto-detect available).
    std::vector<ClipboardContent> get_contents(
        const std::vector<ClipboardFormat>& wanted = {}) const;

    // Convenience single-format text helpers.
    bool set_text(const std::string& text);
    std::optional<std::string> get_text() const;

    // Clears clipboard contents.
    void clear();

    // True if a live X11 display is reachable.
    bool has_x11_display() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace clipboard
