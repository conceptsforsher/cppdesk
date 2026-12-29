// SPDX-License-Identifier: AGPL-3.0-only
// client_engines.hpp — Advanced modern RustDesk v1.5.5 client engines:
//   1. ConnectionRacer (Happy Eyeballs parallel TCP/WS/WebRTC/Relay racing)
//   2. CursorStore (RustDesk 1.5.0+ bounded LRU cursor cache + miss recovery)
//   3. FileTransferManager (multi-job async queue, overwrite/digest policy,
//      pause/resume/cancel, speed/ETA telemetry)
//   4. InputTranslator (Legacy/Map/Translate/Auto keyboard modes + TouchEvent)
#pragma once

#include <base/fs.hpp>
#include <hbb_common/stream.hpp>
#include <message.pb.h>
#include <rustdesk/client/client.hpp>
#include <rustdesk/keyboard.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk::client {

// --- 1. Multi-Transport Connection Racer -------------------------------------

enum class TransportKind {
    DirectTcp,
    WebSocket,
    WebRTC,
    RelayTcp,
};

struct TransportCandidate {
    TransportKind kind = TransportKind::DirectTcp;
    std::string endpoint;  // "host:port" or "ws://..." or custom label
    uint64_t stagger_delay_ms = 0;  // Happy Eyeballs stagger before launching
    std::function<std::optional<hbb_common::Stream>()> custom_dialer;
};

struct RaceOutcome {
    bool connected = false;
    TransportKind winning_kind = TransportKind::DirectTcp;
    std::string winning_endpoint;
    uint64_t elapsed_ms = 0;
    std::optional<hbb_common::Stream> stream;
    std::vector<std::string> errors;
};

class ConnectionRacer {
public:
    // Races all `candidates` concurrently (honoring per-candidate stagger delays)
    // and returns the FIRST transport that connects within `overall_timeout_ms`.
    static RaceOutcome race(const std::vector<TransportCandidate>& candidates,
                            uint64_t overall_timeout_ms = 8000);
};

// --- 2. Bounded LRU Cursor Shape Cache (RustDesk 1.5.0+ cursor_id protocol) --

class CursorStore {
public:
    explicit CursorStore(size_t max_entries = 64);

    // Inserts or updates a cursor shape by its XXH3 64-bit id.
    void put(const hbb::CursorData& data);

    // Looks up a cached cursor shape, promoting it to MRU. Returns nullopt on cache miss
    // (caller should send Misc::request_cursor_data(id) to the peer!).
    std::optional<hbb::CursorData> get(uint64_t id);

    // Selects current cursor by id; returns true if already cached, false if miss
    // (and populates `out_request` with Misc::request_cursor_data(id)).
    bool select_cursor(uint64_t id, hbb::Message& out_request);

    std::optional<hbb::CursorData> current_cursor() const;
    size_t size() const;
    size_t capacity() const { return max_entries_; }
    uint64_t hits() const { return hits_; }
    uint64_t misses() const { return misses_; }
    void clear();

private:
    size_t max_entries_ = 64;
    mutable std::mutex mu_;
    std::list<uint64_t> lru_;
    std::unordered_map<uint64_t, std::pair<hbb::CursorData, std::list<uint64_t>::iterator>> map_;
    uint64_t current_id_ = 0;
    uint64_t hits_ = 0;
    uint64_t misses_ = 0;
};

// --- 3. Async File Transfer Job Queue & Resume/Overwrite Manager -------------

enum class JobDirection {
    Upload,
    Download,
};

enum class JobState {
    Queued,
    Running,
    Paused,
    WaitingConfirm,
    Completed,
    Cancelled,
    Failed,
};

enum class OverwriteDecision {
    Overwrite,
    Skip,
    Resume,
    OverwriteAll,
    SkipAll,
};

struct ManagedTransferJob {
    int32_t job_id = 0;
    JobDirection direction = JobDirection::Download;
    std::filesystem::path local_path;
    std::string remote_path;
    JobState state = JobState::Queued;
    uint64_t total_bytes = 0;
    uint64_t transferred_bytes = 0;
    double speed_bytes_per_sec = 0.0;
    std::string error;
    int64_t started_at_ms = 0;
    int64_t finished_at_ms = 0;
};

class FileTransferManager {
public:
    using ConfirmCallback = std::function<OverwriteDecision(
        int32_t job_id, const std::string& filename, const hbb::FileTransferDigest& remote_digest)>;

    explicit FileTransferManager(RustDeskClient* client = nullptr);
    ~FileTransferManager();

    void set_client(RustDeskClient* client);
    void set_confirm_callback(ConfirmCallback cb);

    // Enqueues & executes download / upload jobs with overwrite-policy checks & telemetry.
    int32_t enqueue_download(const std::string& remote_path,
                             const std::filesystem::path& local_dest_file);
    int32_t enqueue_upload(const std::filesystem::path& local_file,
                           const std::string& remote_dest_dir);

    bool run_job_sync(int32_t job_id, uint64_t timeout_ms = 15'000);
    bool pause_job(int32_t job_id);
    bool resume_job(int32_t job_id);
    bool cancel_job(int32_t job_id);

    // Evaluates local vs remote file digest using base::fs::is_write_need_confirmation.
    OverwriteDecision evaluate_overwrite(int32_t job_id, const std::filesystem::path& local_file,
                                         const hbb::FileTransferDigest& remote_digest);

    std::optional<ManagedTransferJob> job(int32_t job_id) const;
    std::vector<ManagedTransferJob> all_jobs() const;

private:
    mutable std::mutex mu_;
    RustDeskClient* client_ = nullptr;
    ConfirmCallback confirm_cb_;
    std::atomic<int32_t> next_id_{1000};
    std::optional<OverwriteDecision> sticky_decision_;
    std::unordered_map<int32_t, ManagedTransferJob> jobs_;
};

// --- 4. Cross-Platform Keyboard & Touch Input Translator ---------------------

class InputTranslator {
public:
    explicit InputTranslator(keyboard::KeyboardMode mode = keyboard::KeyboardMode::Map);

    void set_mode(keyboard::KeyboardMode mode);
    keyboard::KeyboardMode mode() const { return mode_; }
    void set_swap_cmd_ctrl(bool swap) { swap_cmd_ctrl_ = swap; }
    bool swap_cmd_ctrl() const { return swap_cmd_ctrl_; }

    // Translates local key input into a wire hbb::KeyEvent obeying KeyboardMode & Cmd/Ctrl swap.
    hbb::KeyEvent translate_char(uint32_t codepoint, bool down, bool press,
                                 const std::vector<hbb::ControlKey>& active_mods = {}) const;
    hbb::KeyEvent translate_control(hbb::ControlKey key, bool down, bool press,
                                    const std::vector<hbb::ControlKey>& active_mods = {}) const;

    // Builds PointerDeviceEvent messages for touch pinch-zoom & two-finger pan gestures.
    static hbb::PointerDeviceEvent make_touch_scale(int32_t delta_milli_scale);
    static hbb::PointerDeviceEvent make_touch_pan_start(int32_t x, int32_t y);
    static hbb::PointerDeviceEvent make_touch_pan_update(int32_t dx, int32_t dy);
    static hbb::PointerDeviceEvent make_touch_pan_end(int32_t x, int32_t y);

private:
    keyboard::KeyboardMode mode_ = keyboard::KeyboardMode::Map;
    bool swap_cmd_ctrl_ = false;
};

}  // namespace rustdesk::client
