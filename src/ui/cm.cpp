// cm.cpp — full implementation of src/ui/cm.rs (connection manager, _cm and _pa IPC).
#include <rustdesk/ui_cm.hpp>

#include <rustdesk/common.hpp>
#include <rustdesk/platform.hpp>

#include <hbb_common/config.hpp>
#include <hbb_common/icon.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <poll.h>
#endif

#if defined(__linux__)
#include <pulse/simple.h>
#endif

namespace rustdesk::ui {

std::shared_ptr<ConnectionManager> ConnectionManager::create(std::shared_ptr<CmView> view) {
    return std::shared_ptr<ConnectionManager>(new ConnectionManager(std::move(view)));
}

ConnectionManager::ConnectionManager(std::shared_ptr<CmView> view) : view_(std::move(view)) {}

ConnectionManager::~ConnectionManager() { stop(); }

void ConnectionManager::set_view(std::shared_ptr<CmView> view) {
    std::unique_lock l(mu_);
    view_ = std::move(view);
}

void ConnectionManager::start_background(const std::string& cm_postfix, bool enable_pa,
                                         const std::string& pa_postfix) {
    stop_.store(false);
    auto self = shared_from_this();
    ipc_thread_ = std::thread([self, cm_postfix]() { self->ipc_loop(cm_postfix); });
#if defined(__linux__)
    if (enable_pa) {
        pa_thread_ = std::thread([self, pa_postfix]() { self->pa_loop(pa_postfix); });
    }
#else
    (void)enable_pa;
    (void)pa_postfix;
#endif
}

void ConnectionManager::stop() {
    stop_.store(true);
    {
        std::unique_lock l(mu_);
        senders_.clear();
    }
    if (ipc_thread_.joinable()) {
        ipc_thread_.join();
    }
#if defined(__linux__)
    if (pa_thread_.joinable()) {
        pa_thread_.join();
    }
#endif
}

std::string ConnectionManager::get_icon() const { return hbb_common::kIcon; }

void ConnectionManager::check_click_time(int32_t id) {
    std::shared_lock l(mu_);
    if (auto it = senders_.find(id); it != senders_.end()) {
        it->second.send(ipc::Data::ClickTime{get_time()});
    }
}

void ConnectionManager::switch_permission(int32_t id, const std::string& name, bool enabled) {
    std::shared_lock l(mu_);
    if (auto it = senders_.find(id); it != senders_.end()) {
        it->second.send(ipc::Data::SwitchPermission{name, enabled});
    }
}

void ConnectionManager::close(int32_t id) {
    std::shared_lock l(mu_);
    if (auto it = senders_.find(id); it != senders_.end()) {
        it->second.send(ipc::Data::Close{});
    }
}

void ConnectionManager::send_msg(int32_t id, const std::string& text) {
    std::shared_lock l(mu_);
    if (auto it = senders_.find(id); it != senders_.end()) {
        it->second.send(ipc::Data::ChatMessage{text});
    }
}

void ConnectionManager::authorize(int32_t id) {
    std::shared_lock l(mu_);
    if (auto it = senders_.find(id); it != senders_.end()) {
        it->second.send(ipc::Data::Authorize{});
    }
}

void ConnectionManager::exit_app() { std::exit(0); }

void ConnectionManager::add_connection(int32_t id, bool is_file_transfer,
                                       const std::string& port_forward, const std::string& peer_id,
                                       const std::string& name, bool authorized, bool keyboard,
                                       bool clipboard, bool audio,
                                       hbb_common::mpsc::UnboundedSender<ipc::Data> tx) {
    std::shared_ptr<CmView> v;
    {
        std::unique_lock l(mu_);
        senders_.insert_or_assign(id, std::move(tx));
        v = view_;
    }
    if (v) {
        v->add_connection(id, is_file_transfer, port_forward, peer_id, name, authorized, keyboard,
                          clipboard, audio);
    }
}

void ConnectionManager::remove_connection(int32_t id) {
    std::shared_ptr<CmView> v;
    {
        std::unique_lock l(mu_);
        senders_.erase(id);
        v = view_;
    }
    if (v) {
        v->remove_connection(id);
    }
}

void ConnectionManager::send_proto(const hbb::Message& msg, ipc::Connection& conn) {
    const std::string bytes = msg.SerializeAsString();
    ipc::Data::RawMessage rm;
    rm.value.assign(bytes.begin(), bytes.end());
    try {
        conn.send(rm);
    } catch (const std::exception&) {
    }
}

void ConnectionManager::read_dir_ipc(const std::string& dir, bool include_hidden,
                                     ipc::Connection& conn) {
    const std::string path =
        dir.empty() ? hbb_common::get_home().string() : hbb_common::make_path(dir);
    try {
        hbb::FileDirectory fd = hbb_common::read_dir(path, include_hidden);
        hbb::Message msg_out;
        *msg_out.mutable_file_response()->mutable_dir() = std::move(fd);
        send_proto(msg_out, conn);
    } catch (const std::exception&) {
    }
}

void ConnectionManager::remove_file_ipc(const std::string& path, int32_t id, int32_t file_num,
                                        ipc::Connection& conn) {
    try {
        hbb_common::remove_file(path);
        send_proto(hbb_common::new_done(id, file_num), conn);
    } catch (const std::exception& e) {
        send_proto(hbb_common::new_error(id, e.what(), file_num), conn);
    }
}

void ConnectionManager::create_dir_ipc(const std::string& path, int32_t id, ipc::Connection& conn) {
    try {
        hbb_common::create_dir(path);
        send_proto(hbb_common::new_done(id, 0), conn);
    } catch (const std::exception& e) {
        send_proto(hbb_common::new_error(id, e.what(), 0), conn);
    }
}

void ConnectionManager::remove_dir_ipc(const std::string& path, int32_t id, bool recursive,
                                       ipc::Connection& conn) {
    const std::string p = hbb_common::make_path(path);
    try {
        if (recursive) {
            hbb_common::remove_all_empty_dir(p);
        } else {
            std::error_code ec;
            if (!std::filesystem::remove(p, ec) && ec) {
                throw std::runtime_error(ec.message());
            }
        }
        send_proto(hbb_common::new_done(id, 0), conn);
    } catch (const std::exception& e) {
        send_proto(hbb_common::new_error(id, e.what(), 0), conn);
    }
}

void ConnectionManager::handle_data(int32_t id, const ipc::Data& data,
                                    std::vector<hbb_common::TransferJob>& write_jobs,
                                    ipc::Connection& conn) {
    if (const auto* chat = data.get_if<ipc::Data::ChatMessage>()) {
        std::shared_ptr<CmView> v;
        {
            std::shared_lock l(mu_);
            v = view_;
        }
        if (v) v->new_message(id, chat->text);
        return;
    }
    if (const auto* click = data.get_if<ipc::Data::ClickTime>()) {
        std::shared_ptr<CmView> v;
        {
            std::shared_lock l(mu_);
            v = view_;
        }
        if (v) v->reset_click_callback(click->value);
        return;
    }
    if (const auto* fs_wrap = data.get_if<ipc::Data::FS>()) {
        const ipc::FS& fsv = fs_wrap->value;
        if (const auto* rd = fsv.get_if<ipc::FS::ReadDir>()) {
            read_dir_ipc(rd->dir, rd->include_hidden, conn);
        } else if (const auto* rmd = fsv.get_if<ipc::FS::RemoveDir>()) {
            remove_dir_ipc(rmd->path, rmd->id, rmd->recursive, conn);
        } else if (const auto* rmf = fsv.get_if<ipc::FS::RemoveFile>()) {
            remove_file_ipc(rmf->path, rmf->id, rmf->file_num, conn);
        } else if (const auto* cd = fsv.get_if<ipc::FS::CreateDir>()) {
            create_dir_ipc(cd->path, cd->id, conn);
        } else if (const auto* nw = fsv.get_if<ipc::FS::NewWrite>()) {
            std::vector<hbb::FileEntry> entries;
            entries.reserve(nw->files.size());
            for (const auto& [name, mtime] : nw->files) {
                hbb::FileEntry e;
                e.set_name(name);
                e.set_modified_time(mtime);
                entries.push_back(std::move(e));
            }
            write_jobs.push_back(
                hbb_common::TransferJob::new_write(nw->id, nw->path, std::move(entries)));
        } else if (const auto* cw = fsv.get_if<ipc::FS::CancelWrite>()) {
            if (auto* job = hbb_common::get_job(cw->id, write_jobs)) {
                job->remove_download_file();
                hbb_common::remove_job(cw->id, write_jobs);
            }
        } else if (const auto* wd = fsv.get_if<ipc::FS::WriteDone>()) {
            if (auto* job = hbb_common::get_job(wd->id, write_jobs)) {
                job->modify_time();
                send_proto(hbb_common::new_done(wd->id, wd->file_num), conn);
                hbb_common::remove_job(wd->id, write_jobs);
            }
        } else if (const auto* wb = fsv.get_if<ipc::FS::WriteBlock>()) {
            if (auto* job = hbb_common::get_job(wb->id, write_jobs)) {
                hbb::FileTransferBlock blk;
                blk.set_id(wb->id);
                blk.set_file_num(wb->file_num);
                blk.set_data(wb->data.data(), wb->data.size());
                blk.set_compressed(wb->compressed);
                try {
                    job->write(blk);
                } catch (const std::exception& e) {
                    send_proto(hbb_common::new_error(wb->id, e.what(), wb->file_num), conn);
                }
            }
        }
    }
}

void ConnectionManager::serve_ipc_client(ipc::Connection stream) {
    int32_t conn_id = 0;
    auto [tx, rx] = hbb_common::mpsc::unbounded_channel<ipc::Data>();
    std::vector<hbb_common::TransferJob> write_jobs;

    try {
        while (!stop_.load()) {
            rx.clear_wake();
            while (auto out = rx.try_recv()) {
                stream.send(*out);
            }
            while (auto in = stream.try_next()) {
                if (!*in) continue;
                if (const auto* login = (*in)->get_if<ipc::Data::Login>()) {
                    conn_id = login->id;
                    add_connection(login->id, login->is_file_transfer, login->port_forward,
                                   login->peer_id, login->name, login->authorized, login->keyboard,
                                   login->clipboard, login->audio, tx);
                } else {
                    handle_data(conn_id, **in, write_jobs, stream);
                }
            }
#if !defined(_WIN32)
            struct pollfd pfds[2] = {};
            pfds[0].fd = stream.fd();
            pfds[0].events = POLLIN;
            pfds[1].fd = rx.wake_fd();
            pfds[1].events = POLLIN;
            ::poll(pfds, 2, 100);
#else
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
#endif
        }
    } catch (const std::exception&) {
        // IPC connection closed by the server.
    }
    if (conn_id != 0) {
        remove_connection(conn_id);
    }
}

void ConnectionManager::ipc_loop(const std::string& postfix) {
    try {
        auto incoming = ipc::new_listener(postfix);
        while (!stop_.load()) {
#if !defined(_WIN32)
            struct pollfd pfd{};
            pfd.fd = incoming.fd();
            pfd.events = POLLIN;
            const int r = ::poll(&pfd, 1, 150);
            if (r <= 0) {
                continue;
            }
#endif
            auto raw = incoming.next();
            auto self = shared_from_this();
            std::thread([self, conn = std::move(raw)]() mutable {
                self->serve_ipc_client(ipc::Connection(std::move(conn)));
            }).detach();
        }
    } catch (const std::exception&) {
        // Failed to start the _cm IPC server.
    }
}

#if defined(__linux__)
void ConnectionManager::pa_loop(const std::string& postfix) {
    try {
        auto incoming = ipc::new_listener(postfix);
        while (!stop_.load()) {
            struct pollfd pfd{};
            pfd.fd = incoming.fd();
            pfd.events = POLLIN;
            if (::poll(&pfd, 1, 150) <= 0) {
                continue;
            }
            ipc::Connection stream(incoming.next());
            std::string device;
            try {
                if (auto first = stream.next_timeout2(1000); first && *first) {
                    if (const auto* cfg = (*first)->get_if<ipc::Data::Config>()) {
                        if (cfg->value) device = *cfg->value;
                    }
                }
            } catch (const std::exception&) {
                continue;
            }
            if (device == "Mute") {
                break;
            }
            if (!device.empty()) {
                device = platform::get_pa_source_name(device);
            }
            if (device.empty()) {
                device = platform::get_pa_monitor();
            }
            if (device.empty()) {
                break;
            }
            pa_sample_spec ss{};
            ss.format = PA_SAMPLE_FLOAT32NE;
            ss.channels = 2;
            ss.rate = platform::kPaSampleRate;
            int err = 0;
            pa_simple* s = pa_simple_new(nullptr, hbb_common::kAppName, PA_STREAM_RECORD,
                                         device.c_str(), hbb_common::kAppName, &ss, nullptr,
                                         nullptr, &err);
            if (!s) {
                continue;
            }
            std::vector<uint8_t> buf(480 * 2 * sizeof(float));
            while (!stop_.load()) {
                try {
                    (void)stream.next_timeout2(1);
                } catch (const std::exception&) {
                    break;
                }
                if (pa_simple_read(s, buf.data(), buf.size(), &err) < 0) {
                    break;
                }
                const bool non_zero =
                    std::any_of(buf.begin(), buf.end(), [](uint8_t b) { return b != 0; });
                if (non_zero) {
                    try {
                        stream.send(ipc::Data::RawMessage{buf});
                    } catch (const std::exception&) {
                        break;
                    }
                }
            }
            pa_simple_free(s);
        }
    } catch (const std::exception&) {
    }
}
#endif

}  // namespace rustdesk::ui
