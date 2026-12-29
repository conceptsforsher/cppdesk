// SPDX-License-Identifier: AGPL-3.0-only
// recording_service.cpp — C++20 implementation of server-side automatic WebM
// session recording, retention/storage rotation, and metadata audit tracking.
#include <rustdesk/server/recording_service.hpp>

#include <hbb_common/lib.hpp>

#include <algorithm>
#include <chrono>

namespace rustdesk::server {

struct ServerRecordingService::ActiveRec {
    RecordingEntry entry;
    std::unique_ptr<scrap::WebmRecorder> recorder;
    std::chrono::steady_clock::time_point start_tp;
};

ServerRecordingService::ServerRecordingService(RecordingPolicy policy)
    : policy_(std::move(policy)) {
    if (policy_.output_dir.empty()) {
        policy_.output_dir = std::filesystem::temp_directory_path() / "cppdesk_recordings";
    }
}

ServerRecordingService::~ServerRecordingService() { stop_all(); }

void ServerRecordingService::set_policy(RecordingPolicy policy) {
    std::lock_guard<std::mutex> lk(mu_);
    policy_ = std::move(policy);
    if (policy_.output_dir.empty()) {
        policy_.output_dir = std::filesystem::temp_directory_path() / "cppdesk_recordings";
    }
}

RecordingPolicy ServerRecordingService::policy() const {
    std::lock_guard<std::mutex> lk(mu_);
    return policy_;
}

std::optional<std::filesystem::path> ServerRecordingService::start_recording(
    int32_t conn_id, const std::string& peer_id, uint32_t width, uint32_t height,
    scrap::CodecFormat codec, size_t display_idx) {
    if (width == 0 || height == 0) return std::nullopt;
    std::lock_guard<std::mutex> lk(mu_);
    std::error_code ec;
    std::filesystem::create_directories(policy_.output_dir, ec);

    scrap::RecorderContext rctx;
    rctx.server = true;
    rctx.id = peer_id.empty() ? ("conn_" + std::to_string(conn_id)) : peer_id;
    rctx.dir = policy_.output_dir.string();
    rctx.display_idx = display_idx;
    const auto path = scrap::WebmRecorder::build_recording_path(rctx, codec);

    try {
        auto rec = std::make_unique<ActiveRec>();
        rec->entry.conn_id = conn_id;
        rec->entry.peer_id = peer_id;
        rec->entry.filepath = path;
        rec->entry.codec = codec;
        rec->entry.width = width;
        rec->entry.height = height;
        rec->entry.started_at_ms = hbb_common::get_time();
        rec->entry.active = true;
        rec->start_tp = std::chrono::steady_clock::now();
        rec->recorder = std::make_unique<scrap::WebmRecorder>(path, width, height, codec);
        active_[conn_id] = std::move(rec);
        return path;
    } catch (...) {
        return std::nullopt;
    }
}

bool ServerRecordingService::write_frame(int32_t conn_id, const uint8_t* data, size_t len,
                                         bool keyframe) {
    if (!data || len == 0) return false;
    std::lock_guard<std::mutex> lk(mu_);
    auto it = active_.find(conn_id);
    if (it == active_.end() || !it->second->recorder) return false;
    const auto ts = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - it->second->start_tp)
            .count());
    if (it->second->recorder->write_video_frame(data, len, ts, keyframe)) {
        it->second->entry.frames_written = it->second->recorder->frames_written();
        return true;
    }
    return false;
}

std::optional<RecordingEntry> ServerRecordingService::stop_recording(int32_t conn_id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = active_.find(conn_id);
    if (it == active_.end()) return std::nullopt;
    if (it->second->recorder) {
        it->second->recorder->finalize();
        it->second->entry.frames_written = it->second->recorder->frames_written();
    }
    RecordingEntry done = it->second->entry;
    done.active = false;
    done.ended_at_ms = hbb_common::get_time();
    active_.erase(it);
    completed_.push_back(done);
    return done;
}

void ServerRecordingService::stop_all() {
    std::vector<int32_t> ids;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (const auto& [cid, _] : active_) ids.push_back(cid);
    }
    for (int32_t cid : ids) (void)stop_recording(cid);
}

bool ServerRecordingService::is_recording(int32_t conn_id) const {
    std::lock_guard<std::mutex> lk(mu_);
    return active_.count(conn_id) > 0;
}

std::vector<RecordingEntry> ServerRecordingService::active_recordings() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<RecordingEntry> out;
    out.reserve(active_.size());
    for (const auto& [cid, rec] : active_) out.push_back(rec->entry);
    return out;
}

std::vector<RecordingEntry> ServerRecordingService::completed_recordings() const {
    std::lock_guard<std::mutex> lk(mu_);
    return completed_;
}

size_t ServerRecordingService::enforce_retention() {
    std::lock_guard<std::mutex> lk(mu_);
    std::error_code ec;
    if (!std::filesystem::exists(policy_.output_dir, ec)) return 0;

    struct DiskFile {
        std::filesystem::path path;
        std::filesystem::file_time_type mtime;
        uint64_t size = 0;
    };
    std::vector<DiskFile> files;
    uint64_t total_bytes = 0;
    for (const auto& entry : std::filesystem::directory_iterator(policy_.output_dir, ec)) {
        if (!entry.is_regular_file(ec) || entry.path().extension() != ".webm") continue;
        // Skip currently open recordings.
        bool is_open = false;
        for (const auto& [cid, rec] : active_) {
            if (rec->entry.filepath == entry.path()) {
                is_open = true;
                break;
            }
        }
        if (is_open) continue;
        const uint64_t sz = entry.file_size(ec);
        total_bytes += sz;
        files.push_back(DiskFile{entry.path(), entry.last_write_time(ec), sz});
    }

    // Sort oldest first.
    std::sort(files.begin(), files.end(),
              [](const DiskFile& a, const DiskFile& b) { return a.mtime < b.mtime; });

    size_t deleted = 0;
    size_t remaining = files.size();
    for (const auto& f : files) {
        if (remaining <= policy_.max_files && total_bytes <= policy_.max_storage_bytes) break;
        if (std::filesystem::remove(f.path, ec) && !ec) {
            total_bytes = (total_bytes >= f.size) ? (total_bytes - f.size) : 0;
            --remaining;
            ++deleted;
        }
    }
    return deleted;
}

}  // namespace rustdesk::server
