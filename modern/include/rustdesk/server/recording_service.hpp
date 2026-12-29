// SPDX-License-Identifier: AGPL-3.0-only
// recording_service.hpp — C++20 translation of modern server-side automatic
// session recording, retention/rotation policy, and audit log tracking
// (rustdesk@8cf2266, v1.5.5).
#pragma once

#include <scrap/modern_codecs.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk::server {

struct RecordingPolicy {
    bool auto_record_incoming = false;
    bool notify_peer_on_record = true;
    std::filesystem::path output_dir;
    uint64_t max_storage_bytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;  // 2 GiB
    size_t max_files = 200;
};

struct RecordingEntry {
    int32_t conn_id = 0;
    std::string peer_id;
    std::filesystem::path filepath;
    scrap::CodecFormat codec = scrap::CodecFormat::VP9;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t frames_written = 0;
    int64_t started_at_ms = 0;
    int64_t ended_at_ms = 0;
    bool active = false;
};

class ServerRecordingService {
public:
    explicit ServerRecordingService(RecordingPolicy policy = {});
    ~ServerRecordingService();

    ServerRecordingService(const ServerRecordingService&) = delete;
    ServerRecordingService& operator=(const ServerRecordingService&) = delete;

    void set_policy(RecordingPolicy policy);
    RecordingPolicy policy() const;

    // Starts a WebM recording for `conn_id` and returns the created output path.
    std::optional<std::filesystem::path> start_recording(int32_t conn_id,
                                                         const std::string& peer_id,
                                                         uint32_t width, uint32_t height,
                                                         scrap::CodecFormat codec,
                                                         size_t display_idx = 0);

    // Writes an encoded video frame for `conn_id` (no-op if not recording).
    bool write_frame(int32_t conn_id, const uint8_t* data, size_t len, bool keyframe);

    // Finalizes and closes the recording for `conn_id`.
    std::optional<RecordingEntry> stop_recording(int32_t conn_id);
    void stop_all();

    bool is_recording(int32_t conn_id) const;
    std::vector<RecordingEntry> active_recordings() const;
    std::vector<RecordingEntry> completed_recordings() const;

    // Enforces max_files and max_storage_bytes by deleting oldest *.webm files first.
    size_t enforce_retention();

private:
    struct ActiveRec;
    mutable std::mutex mu_;
    RecordingPolicy policy_;
    std::unordered_map<int32_t, std::unique_ptr<ActiveRec>> active_;
    std::vector<RecordingEntry> completed_;
};

}  // namespace rustdesk::server
