// SPDX-License-Identifier: AGPL-3.0-only
// client_engines.cpp — C++20 implementation of ConnectionRacer, CursorStore,
// FileTransferManager, and InputTranslator (modern RustDesk v1.5.5).
#include <rustdesk/client/client_engines.hpp>

#include <hbb_common/lib.hpp>
#include <hbb_common/transport_ext.hpp>

#include <algorithm>
#include <condition_variable>
#include <thread>

namespace rustdesk::client {

// --- 1. ConnectionRacer (Happy Eyeballs parallel multi-transport dialer) -----

RaceOutcome ConnectionRacer::race(const std::vector<TransportCandidate>& candidates,
                                  uint64_t overall_timeout_ms) {
    RaceOutcome out;
    if (candidates.empty()) {
        out.errors.push_back("No transport candidates provided");
        return out;
    }

    const auto t0 = std::chrono::steady_clock::now();
    struct Shared {
        std::mutex mu;
        std::condition_variable cv;
        std::atomic<bool> done{false};
        bool won = false;
        TransportKind win_kind = TransportKind::DirectTcp;
        std::string win_endpoint;
        std::optional<hbb_common::Stream> win_stream;
        std::vector<std::string> errors;
        size_t finished = 0;
        size_t total = 0;
    };
    auto sh = std::make_shared<Shared>();
    sh->total = candidates.size();

    std::vector<std::thread> workers;
    workers.reserve(candidates.size());

    for (const auto& cand : candidates) {
        workers.emplace_back([sh, cand, overall_timeout_ms]() {
            // Honor Happy Eyeballs stagger delay unless another transport already won.
            if (cand.stagger_delay_ms > 0) {
                const auto wake_at = std::chrono::steady_clock::now() +
                                     std::chrono::milliseconds(cand.stagger_delay_ms);
                std::unique_lock<std::mutex> lk(sh->mu);
                sh->cv.wait_until(lk, wake_at, [&]() { return sh->done.load(); });
                if (sh->done.load()) {
                    ++sh->finished;
                    sh->cv.notify_all();
                    return;
                }
            }

            std::optional<hbb_common::Stream> s;
            std::string err;
            try {
                if (cand.custom_dialer) {
                    s = cand.custom_dialer();
                } else if (cand.kind == TransportKind::DirectTcp ||
                           cand.kind == TransportKind::RelayTcp) {
                    auto tcp = hbb_common::connect_tcp_target(cand.endpoint, overall_timeout_ms);
                    s.emplace(hbb_common::Stream::from(std::move(tcp)));
                } else if (cand.kind == TransportKind::WebSocket) {
                    auto ws = hbb_common::connect_ws_target(cand.endpoint, overall_timeout_ms);
                    s.emplace(hbb_common::Stream::from_ws(std::move(ws)));
                } else {
                    err = "WebRTC candidate requires custom_dialer";
                }
            } catch (const std::exception& e) {
                err = cand.endpoint + ": " + e.what();
            }

            std::lock_guard<std::mutex> lk(sh->mu);
            ++sh->finished;
            if (s.has_value() && !sh->won && !sh->done.load()) {
                sh->won = true;
                sh->win_kind = cand.kind;
                sh->win_endpoint = cand.endpoint;
                sh->win_stream = std::move(s);
                sh->done.store(true, std::memory_order_release);
            } else if (!err.empty()) {
                sh->errors.push_back(std::move(err));
            }
            sh->cv.notify_all();
        });
    }

    {
        std::unique_lock<std::mutex> lk(sh->mu);
        sh->cv.wait_for(lk, std::chrono::milliseconds(overall_timeout_ms),
                        [&]() { return sh->won || sh->finished >= sh->total; });
        sh->done.store(true, std::memory_order_release);
        sh->cv.notify_all();
    }

    for (auto& t : workers) {
        if (t.joinable()) t.join();
    }

    out.elapsed_ms = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0)
            .count());
    if (sh->won && sh->win_stream.has_value()) {
        out.connected = true;
        out.winning_kind = sh->win_kind;
        out.winning_endpoint = sh->win_endpoint;
        out.stream = std::move(sh->win_stream);
    }
    out.errors = std::move(sh->errors);
    return out;
}

// --- 2. Bounded LRU CursorStore ----------------------------------------------

CursorStore::CursorStore(size_t max_entries)
    : max_entries_(std::max<size_t>(1, max_entries)) {}

void CursorStore::put(const hbb::CursorData& data) {
    if (data.id() == 0) return;
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(data.id());
    if (it != map_.end()) {
        it->second.first = data;
        lru_.splice(lru_.begin(), lru_, it->second.second);
        current_id_ = data.id();
        return;
    }
    if (map_.size() >= max_entries_ && !lru_.empty()) {
        const uint64_t victim = lru_.back();
        lru_.pop_back();
        map_.erase(victim);
    }
    lru_.push_front(data.id());
    map_.emplace(data.id(), std::make_pair(data, lru_.begin()));
    current_id_ = data.id();
}

std::optional<hbb::CursorData> CursorStore::get(uint64_t id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(id);
    if (it == map_.end()) {
        ++misses_;
        return std::nullopt;
    }
    ++hits_;
    lru_.splice(lru_.begin(), lru_, it->second.second);
    return it->second.first;
}

bool CursorStore::select_cursor(uint64_t id, hbb::Message& out_request) {
    std::lock_guard<std::mutex> lk(mu_);
    current_id_ = id;
    auto it = map_.find(id);
    if (it != map_.end()) {
        ++hits_;
        lru_.splice(lru_.begin(), lru_, it->second.second);
        return true;
    }
    ++misses_;
    out_request.Clear();
    out_request.mutable_misc()->set_request_cursor_data(id);
    return false;
}

std::optional<hbb::CursorData> CursorStore::current_cursor() const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = map_.find(current_id_);
    if (it == map_.end()) return std::nullopt;
    return it->second.first;
}

size_t CursorStore::size() const {
    std::lock_guard<std::mutex> lk(mu_);
    return map_.size();
}

void CursorStore::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    lru_.clear();
    map_.clear();
    current_id_ = 0;
}

// --- 3. FileTransferManager --------------------------------------------------

FileTransferManager::FileTransferManager(RustDeskClient* client) : client_(client) {}
FileTransferManager::~FileTransferManager() = default;

void FileTransferManager::set_client(RustDeskClient* client) {
    std::lock_guard<std::mutex> lk(mu_);
    client_ = client;
}

void FileTransferManager::set_confirm_callback(ConfirmCallback cb) {
    std::lock_guard<std::mutex> lk(mu_);
    confirm_cb_ = std::move(cb);
}

int32_t FileTransferManager::enqueue_download(const std::string& remote_path,
                                              const std::filesystem::path& local_dest_file) {
    const int32_t jid = next_id_.fetch_add(1, std::memory_order_acq_rel);
    ManagedTransferJob j;
    j.job_id = jid;
    j.direction = JobDirection::Download;
    j.remote_path = remote_path;
    j.local_path = local_dest_file;
    j.state = JobState::Queued;
    std::lock_guard<std::mutex> lk(mu_);
    jobs_[jid] = std::move(j);
    return jid;
}

int32_t FileTransferManager::enqueue_upload(const std::filesystem::path& local_file,
                                            const std::string& remote_dest_dir) {
    const int32_t jid = next_id_.fetch_add(1, std::memory_order_acq_rel);
    ManagedTransferJob j;
    j.job_id = jid;
    j.direction = JobDirection::Upload;
    j.local_path = local_file;
    j.remote_path = remote_dest_dir;
    std::error_code ec;
    j.total_bytes = std::filesystem::is_regular_file(local_file, ec)
                        ? std::filesystem::file_size(local_file, ec)
                        : 0;
    j.state = JobState::Queued;
    std::lock_guard<std::mutex> lk(mu_);
    jobs_[jid] = std::move(j);
    return jid;
}

bool FileTransferManager::run_job_sync(int32_t job_id, uint64_t timeout_ms) {
    ManagedTransferJob copy;
    RustDeskClient* cli = nullptr;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = jobs_.find(job_id);
        if (it == jobs_.end() || !client_) return false;
        if (it->second.state == JobState::Cancelled) return false;
        it->second.state = JobState::Running;
        it->second.started_at_ms = hbb_common::get_time();
        copy = it->second;
        cli = client_;
    }

    const auto t0 = std::chrono::steady_clock::now();
    bool ok = false;
    if (copy.direction == JobDirection::Download) {
        ok = cli->download_remote_file(job_id, copy.remote_path, copy.local_path, timeout_ms);
    } else {
        ok = cli->upload_local_file(job_id, copy.local_path, copy.remote_path, timeout_ms);
    }
    const double secs = std::max(
        0.001, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());

    std::lock_guard<std::mutex> lk(mu_);
    auto it = jobs_.find(job_id);
    if (it != jobs_.end()) {
        std::error_code ec;
        const uint64_t bytes =
            (copy.direction == JobDirection::Download &&
             std::filesystem::is_regular_file(copy.local_path, ec))
                ? std::filesystem::file_size(copy.local_path, ec)
                : copy.total_bytes;
        it->second.transferred_bytes = ok ? bytes : 0;
        it->second.total_bytes = std::max(it->second.total_bytes, bytes);
        it->second.speed_bytes_per_sec = static_cast<double>(it->second.transferred_bytes) / secs;
        it->second.finished_at_ms = hbb_common::get_time();
        if (it->second.state != JobState::Cancelled) {
            it->second.state = ok ? JobState::Completed : JobState::Failed;
            if (!ok) it->second.error = "Transfer failed or timed out";
        }
    }
    return ok;
}

bool FileTransferManager::pause_job(int32_t job_id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = jobs_.find(job_id);
    if (it == jobs_.end()) return false;
    if (it->second.state == JobState::Queued || it->second.state == JobState::Running) {
        it->second.state = JobState::Paused;
        return true;
    }
    return false;
}

bool FileTransferManager::resume_job(int32_t job_id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = jobs_.find(job_id);
    if (it == jobs_.end() || it->second.state != JobState::Paused) return false;
    it->second.state = JobState::Queued;
    return true;
}

bool FileTransferManager::cancel_job(int32_t job_id) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = jobs_.find(job_id);
    if (it == jobs_.end()) return false;
    it->second.state = JobState::Cancelled;
    return true;
}

OverwriteDecision FileTransferManager::evaluate_overwrite(
    int32_t job_id, const std::filesystem::path& local_file,
    const hbb::FileTransferDigest& remote_digest) {
    const auto check = base::fs::is_write_need_confirmation(
        remote_digest.is_resume(), local_file.string(), remote_digest);
    if (check.kind == base::fs::DigestCheckResult::Kind::NoSuchFile) {
        return OverwriteDecision::Overwrite;
    }
    if (check.kind == base::fs::DigestCheckResult::Kind::IsSame ||
        check.digest.is_identical()) {
        return OverwriteDecision::Skip;
    }

    ConfirmCallback cb;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (sticky_decision_.has_value()) {
            return (*sticky_decision_ == OverwriteDecision::OverwriteAll)
                       ? OverwriteDecision::Overwrite
                       : OverwriteDecision::Skip;
        }
        cb = confirm_cb_;
    }

    if (!cb) return OverwriteDecision::Overwrite;
    const auto dec = cb(job_id, local_file.filename().string(), check.digest);
    if (dec == OverwriteDecision::OverwriteAll || dec == OverwriteDecision::SkipAll) {
        std::lock_guard<std::mutex> lk(mu_);
        sticky_decision_ = dec;
        return (dec == OverwriteDecision::OverwriteAll) ? OverwriteDecision::Overwrite
                                                        : OverwriteDecision::Skip;
    }
    return dec;
}

std::optional<ManagedTransferJob> FileTransferManager::job(int32_t job_id) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = jobs_.find(job_id);
    if (it == jobs_.end()) return std::nullopt;
    return it->second;
}

std::vector<ManagedTransferJob> FileTransferManager::all_jobs() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<ManagedTransferJob> out;
    out.reserve(jobs_.size());
    for (const auto& [id, j] : jobs_) out.push_back(j);
    return out;
}

// --- 4. InputTranslator ------------------------------------------------------

InputTranslator::InputTranslator(keyboard::KeyboardMode mode) : mode_(mode) {}

void InputTranslator::set_mode(keyboard::KeyboardMode mode) { mode_ = mode; }

namespace {

hbb::KeyboardMode to_proto_kb_mode(keyboard::KeyboardMode m) {
    switch (m) {
        case keyboard::KeyboardMode::Legacy: return hbb::KeyboardMode::Legacy;
        case keyboard::KeyboardMode::Map: return hbb::KeyboardMode::Map;
        case keyboard::KeyboardMode::Translate: return hbb::KeyboardMode::Translate;
        case keyboard::KeyboardMode::Auto: return hbb::KeyboardMode::Auto;
    }
    return hbb::KeyboardMode::Map;
}

}  // namespace

hbb::KeyEvent InputTranslator::translate_char(
    uint32_t codepoint, bool down, bool press,
    const std::vector<hbb::ControlKey>& active_mods) const {
    hbb::KeyEvent ev;
    ev.set_down(down);
    ev.set_press(press);
    ev.set_mode(to_proto_kb_mode(mode_));
    if (mode_ == keyboard::KeyboardMode::Translate || codepoint >= 128) {
        ev.set_unicode(codepoint);
    } else {
        ev.set_chr(codepoint);
    }
    for (auto m : active_mods) {
        if (swap_cmd_ctrl_) {
            if (m == hbb::ControlKey::Control) m = hbb::ControlKey::Meta;
            else if (m == hbb::ControlKey::Meta) m = hbb::ControlKey::Control;
        }
        ev.add_modifiers(m);
    }
    return ev;
}

hbb::KeyEvent InputTranslator::translate_control(
    hbb::ControlKey key, bool down, bool press,
    const std::vector<hbb::ControlKey>& active_mods) const {
    if (swap_cmd_ctrl_) {
        if (key == hbb::ControlKey::Control) key = hbb::ControlKey::Meta;
        else if (key == hbb::ControlKey::Meta) key = hbb::ControlKey::Control;
    }
    hbb::KeyEvent ev;
    ev.set_down(down);
    ev.set_press(press);
    ev.set_mode(to_proto_kb_mode(mode_));
    ev.set_control_key(key);
    for (auto m : active_mods) {
        if (swap_cmd_ctrl_) {
            if (m == hbb::ControlKey::Control) m = hbb::ControlKey::Meta;
            else if (m == hbb::ControlKey::Meta) m = hbb::ControlKey::Control;
        }
        ev.add_modifiers(m);
    }
    return ev;
}

hbb::PointerDeviceEvent InputTranslator::make_touch_scale(int32_t delta_milli_scale) {
    hbb::PointerDeviceEvent ev;
    ev.mutable_touch_event()->mutable_scale_update()->set_scale(delta_milli_scale);
    return ev;
}

hbb::PointerDeviceEvent InputTranslator::make_touch_pan_start(int32_t x, int32_t y) {
    hbb::PointerDeviceEvent ev;
    auto* p = ev.mutable_touch_event()->mutable_pan_start();
    p->set_x(x);
    p->set_y(y);
    return ev;
}

hbb::PointerDeviceEvent InputTranslator::make_touch_pan_update(int32_t dx, int32_t dy) {
    hbb::PointerDeviceEvent ev;
    auto* p = ev.mutable_touch_event()->mutable_pan_update();
    p->set_x(dx);
    p->set_y(dy);
    return ev;
}

hbb::PointerDeviceEvent InputTranslator::make_touch_pan_end(int32_t x, int32_t y) {
    hbb::PointerDeviceEvent ev;
    auto* p = ev.mutable_touch_event()->mutable_pan_end();
    p->set_x(x);
    p->set_y(y);
    return ev;
}

}  // namespace rustdesk::client
