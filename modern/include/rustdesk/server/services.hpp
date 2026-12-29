// SPDX-License-Identifier: AGPL-3.0-only
// services.hpp — C++20 translation of modern src/server/{service,video_service,
// audio_service,input_service,display_service,clipboard_service,printer_service}.rs
// (rustdesk@8cf2266, v1.5.5).
#pragma once

#include <clipboard/clipboard.hpp>
#include <enigo/enigo.hpp>
#include <magnum_opus/opus.hpp>
#include <message.pb.h>
#include <remote_printer/remote_printer.hpp>
#include <rustdesk/audio_resampler.hpp>
#include <rustdesk/keyboard.hpp>
#include <rustdesk/platform.hpp>
#include <rustdesk/server/video_qos.hpp>
#include <rustdesk/virtual_display_manager.hpp>
#include <scrap/modern_codecs.hpp>
#include <scrap/scrap.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk::server {

// --- DisplayService (src/server/display_service.rs) --------------------------

struct HostDisplay {
    int32_t index = 0;
    int32_t x = 0;
    int32_t y = 0;
    int32_t width = 1280;
    int32_t height = 720;
    std::string name;
    bool primary = false;
    bool online = true;
    double scale = 1.0;
};

class DisplayService {
public:
    DisplayService();

    // Enumerates live X11/DRM/virtual displays; falls back to synthetic display in headless mode.
    std::vector<HostDisplay> enumerate_displays() const;

    // Populates protobuf PeerInfo with displays, codecs, features, OS metadata.
    hbb::PeerInfo build_peer_info(const std::string& version, int32_t current_display = 0) const;

    // Builds SwitchDisplay protobuf notification for `display_idx`.
    std::optional<hbb::SwitchDisplay> build_switch_display(int32_t display_idx) const;

    void set_override_displays(std::vector<HostDisplay> displays);

private:
    mutable std::mutex mu_;
    std::vector<HostDisplay> override_displays_;
};

// --- VideoService (src/server/video_service.rs) ------------------------------

struct RawBgraFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> bgra;
};

using FrameSourceFn = std::function<std::optional<RawBgraFrame>(int32_t display_idx)>;
using VideoFrameSinkFn = std::function<void(int32_t conn_id, const hbb::Message& msg)>;

class VideoService {
public:
    explicit VideoService(FrameSourceFn custom_source = nullptr);
    ~VideoService();

    VideoService(const VideoService&) = delete;
    VideoService& operator=(const VideoService&) = delete;

    // Adds/removes a subscriber connection receiving VideoFrame & Cursor messages.
    void add_subscriber(int32_t conn_id, int32_t display_idx, scrap::CodecFormat codec,
                        ImageQualityPreset quality, uint32_t fps, VideoFrameSinkFn sink);
    void remove_subscriber(int32_t conn_id);
    void switch_display(int32_t conn_id, int32_t display_idx);
    void request_keyframe(int32_t conn_id);
    void on_delay_sample(int32_t conn_id, uint32_t delay_ms);
    void on_input_activity();

    // Captures & encodes ONE frame immediately for all active subscribers (useful for
    // both background pump and deterministic step-by-step tests).
    size_t pump_once();

    // Starts/stops background capture+encode pump thread.
    void start();
    void stop();
    bool is_running() const;

    // Captures a single BGRA screenshot of `display_idx`.
    std::optional<RawBgraFrame> capture_screenshot(int32_t display_idx) const;

    // Looks up or seeds cached cursor image by XXH3 content ID (for Misc::request_cursor_data).
    std::optional<hbb::CursorData> cached_cursor_data(uint64_t id) const;
    void cache_cursor_data(const hbb::CursorData& cd);

    VideoQoS& qos() { return qos_; }

private:
    struct Impl;
    VideoQoS qos_;
    std::unique_ptr<Impl> impl_;
};

// --- AudioService (src/server/audio_service.rs) ------------------------------

using AudioFrameSinkFn = std::function<void(int32_t conn_id, const hbb::Message& msg)>;

class AudioService {
public:
    explicit AudioService(uint32_t sample_rate = 48000, uint32_t channels = 2);
    ~AudioService();

    AudioService(const AudioService&) = delete;
    AudioService& operator=(const AudioService&) = delete;

    void add_subscriber(int32_t conn_id, AudioFrameSinkFn sink);
    void remove_subscriber(int32_t conn_id);

    // Encodes interleaved float PCM (resampling if `in_rate != sample_rate_`) into
    // 20ms Opus frames and fans out hbb::AudioFrame messages to all subscribers.
    size_t push_pcm_float(const float* samples, size_t frames_per_channel, uint32_t in_rate,
                          uint32_t in_channels);

    hbb::AudioFormat format_proto() const;
    size_t subscriber_count() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// --- InputService (src/server/input_service.rs) ------------------------------

class InputService {
public:
    InputService();
    ~InputService();

    // Enables dry-run mode (records events in memory instead of moving real X11 pointer/keys).
    void set_dry_run(bool dry_run);

    void set_input_blocked(bool blocked);
    bool is_input_blocked() const;

    // Handles incoming protobuf MouseEvent / KeyEvent with per-connection ModifierState tracking.
    bool handle_mouse_event(int32_t conn_id, const hbb::MouseEvent& ev, bool allowed);
    bool handle_key_event(int32_t conn_id, const hbb::KeyEvent& ev, bool allowed);

    // Releases all held keys/modifiers when a connection closes (prevents stuck Shift/Ctrl!).
    void on_connection_closed(int32_t conn_id);

    uint64_t mouse_events_processed() const;
    uint64_t key_events_processed() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// --- ClipboardService (src/server/clipboard_service.rs) ----------------------

class ClipboardService {
public:
    ClipboardService();
    ~ClipboardService();

    // Applies an incoming protobuf Clipboard message to the local SystemClipboard (decompressing
    // if `compress=true`) while preventing echo loops back to the sender.
    bool apply_remote_clipboard(int32_t from_conn_id, const hbb::Clipboard& cb);
    bool apply_remote_multi_clipboard(int32_t from_conn_id, const hbb::MultiClipboards& multi);

    // Reads local SystemClipboard and packs a protobuf Clipboard message (with zstd compression
    // for payloads >= 512 bytes).
    std::optional<hbb::Clipboard> read_local_clipboard(bool compress_large = true) const;

    // Handles incoming Cliprdr JSON / protobuf file copy-paste messages.
    void handle_cliprdr(int32_t conn_id, const clipboard::ClipboardFile& msg);

    clipboard::SystemClipboard& system_clipboard() { return sys_; }
    clipboard::UnixCliprdrServiceContext& file_context() { return file_ctx_; }

private:
    mutable std::mutex mu_;
    clipboard::SystemClipboard sys_;
    clipboard::UnixCliprdrServiceContext file_ctx_;
    std::string last_applied_hash_;
};

// --- PrinterService (src/server/printer_service.rs) --------------------------

class PrinterService {
public:
    explicit PrinterService(const std::filesystem::path& spool_dir =
                                std::filesystem::temp_directory_path() / "cppdesk_spool");

    // Accepts incoming remote print PDF bytes, spools them via remote_printer::PdfSpooler,
    // and optionally submits to CUPS/WinSpool (dry_run=true for safe CI testing).
    std::optional<remote_printer::SpooledJob> handle_print_data(
        const std::string& job_name, const std::string& target_printer,
        const std::vector<uint8_t>& pdf_bytes, bool dry_run = false);

    remote_printer::PdfSpooler& spooler() { return spooler_; }

private:
    remote_printer::PdfSpooler spooler_;
};

}  // namespace rustdesk::server
