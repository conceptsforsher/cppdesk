// ui_remote.hpp — перевод src/ui/remote.rs (контроллер удалённого рабочего стола,
// передачи файлов и проброса портов, step 22).
#pragma once

#include <rustdesk/client.hpp>
#include <rustdesk/clipboard.hpp>

#include <hbb_common/config.hpp>
#include <hbb_common/fs.hpp>
#include <hbb_common/mpsc.hpp>
#include <hbb_common/tcp.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "message.pb.h"

namespace rustdesk::ui {

struct CursorImage {
    uint64_t id = 0;
    int32_t hotx = 0;
    int32_t hoty = 0;
    int32_t width = 0;
    int32_t height = 0;
    std::vector<uint8_t> rgba;  // Распакованные RGBA-пиксели (4 байта/пиксель)
};

// Абстрактный интерфейс отображения удалённой сессии (GTK3+Cairo или тестовый mock).
class RemoteView {
public:
    virtual ~RemoteView() = default;
    virtual void set_connection_type(bool secured, bool direct) = 0;
    virtual void msgbox(const std::string& msgtype, const std::string& title,
                        const std::string& text) = 0;
    virtual void close_success() = 0;
    virtual void adapt_size() = 0;
    virtual void update_pi(const hbb::PeerInfo& pi, const std::string& username) = 0;
    virtual void set_display(int32_t x, int32_t y, int32_t w, int32_t h) = 0;
    virtual void switch_display(int32_t display) = 0;
    virtual void render_frame(const uint8_t* bgra, size_t width, size_t height) = 0;
    virtual void set_cursor_data(const CursorImage& cursor) = 0;
    virtual void set_cursor_id(uint64_t id) = 0;
    virtual void set_cursor_position(int32_t x, int32_t y) = 0;
    virtual void new_message(const std::string& text) = 0;
    virtual void set_permission(const std::string& name, bool enabled) = 0;
    virtual void update_folder_files(int32_t id, const std::string& path,
                                     const std::vector<hbb::FileEntry>& entries,
                                     uint64_t total_size, bool only_count) = 0;
    virtual void job_progress(int32_t id, int32_t file_num, double speed,
                              uint64_t finished_size) = 0;
    virtual void job_done(int32_t id, int32_t file_num) = 0;
    virtual void job_error(int32_t id, const std::string& err, int32_t file_num) = 0;
    virtual void confirm_delete_files(int32_t id, int32_t file_num, const std::string& name) = 0;
};

// Контроллер удалённой сессии (src/ui/remote.rs::Handler parity).
class RemoteHandler : public Interface, public std::enable_shared_from_this<RemoteHandler> {
public:
    static std::shared_ptr<RemoteHandler> create(std::string cmd, std::string id,
                                                 std::vector<std::string> args = {},
                                                 std::shared_ptr<RemoteView> view = nullptr);

    ~RemoteHandler() override;

    void set_view(std::shared_ptr<RemoteView> view);
    std::shared_ptr<RemoteView> view() const;

    // Управление циклом соединения.
    void reconnect();
    void disconnect();

    // Прямой запуск io_loop поверх уже открытого TcpFramedStream (удобно для e2e-тестов).
    void run_with_stream(hbb_common::TcpFramedStream stream, bool direct,
                         bool enable_clipboard = true);

    // client::Interface
    void msgbox(const std::string& msgtype, const std::string& title,
                const std::string& text) override;
    bool handle_login_error(const std::string& err) override;
    void handle_peer_info(const hbb::PeerInfo& pi) override;
    void handle_hash(const hbb::Hash& hash, hbb_common::TcpFramedStream& peer) override;
    void handle_login_from_ui(const std::string& password, bool remember,
                              hbb_common::TcpFramedStream& peer) override;
    void handle_test_delay(const hbb::TestDelay& t, hbb_common::TcpFramedStream& peer) override;

    // Методы UI (src/ui/remote.rs dispatch_script_call parity).
    const std::string& get_id() const { return id_; }
    const std::vector<std::string>& get_args() const { return args_; }
    hbb_common::PeerInfoSerde get_default_pi() const;
    std::string get_option(const std::string& k) const;
    void save_close_state(const std::string& k, const std::string& v);
    bool is_file_transfer() const;
    bool is_port_forward() const;
    bool is_rdp() const;

    void login(const std::string& password, bool remember);
    void new_rdp();
    void send_mouse(int32_t mask, int32_t x, int32_t y, bool alt, bool ctrl, bool shift,
                    bool command);
    void key_down_or_up(int32_t down_or_up, const std::string& name, int32_t code, bool alt,
                        bool ctrl, bool shift, bool command, bool extended);
    std::optional<hbb::KeyEvent> get_key_event(int32_t down_or_up, const std::string& name,
                                               int32_t code) const;
    std::string get_char(const std::string& name, int32_t code) const;
    void ctrl_alt_del();
    void lock_screen();
    void transfer_file();
    void tunnel();

    std::string get_icon() const;
    std::string get_home_dir() const;
    std::optional<hbb::FileDirectory> read_dir(const std::string& path, bool include_hidden) const;
    void read_remote_dir(const std::string& path, bool include_hidden);
    void send_chat(const std::string& text);
    void switch_display(int32_t display);
    void remove_file(int32_t id, const std::string& path, int32_t file_num, bool is_remote);
    void remove_dir(int32_t id, const std::string& path, bool is_remote);
    void remove_dir_all(int32_t id, const std::string& path, bool is_remote);
    void confirm_delete_files(int32_t id, int32_t file_num);
    void set_no_confirm(int32_t id);
    void create_dir(int32_t id, const std::string& path, bool is_remote);
    void cancel_job(int32_t id);
    void send_files(int32_t id, const std::string& path, const std::string& to,
                    bool include_hidden, bool is_remote);

    std::string get_platform(bool is_remote) const;
    std::string get_path_sep(bool is_remote) const;
    std::string get_icon_path(int32_t file_type, const std::string& ext) const;

    hbb_common::Size get_size() const;
    void save_size(int32_t x, int32_t y, int32_t w, int32_t h);
    std::vector<std::tuple<int32_t, std::string, int32_t>> get_port_forwards() const;
    void add_port_forward(int32_t port, const std::string& remote_host, int32_t remote_port);
    void remove_port_forward(int32_t port);

    std::string get_view_style() const;
    void save_view_style(const std::string& value);
    std::string get_image_quality() const;
    void save_image_quality(const std::string& value);
    std::vector<int32_t> get_custom_image_quality() const;
    void save_custom_image_quality(int32_t bitrate, int32_t quantizer);
    void refresh_video();
    bool support_refresh() const;
    bool get_toggle_option(const std::string& name) const;
    void toggle_option(const std::string& name);
    bool get_remember() const;

    void on_error(const std::string& err);
    void send_data(Data data);

    // Внутренние хелперы для Remote-цикла.
    void notify_cursor_data(const hbb::CursorData& cd);
    void notify_cursor_id(uint64_t id);
    void notify_cursor_position(const hbb::CursorPosition& cp);
    void notify_display(int32_t x, int32_t y, int32_t w, int32_t h);

    LoginPtr login_ptr() const { return lc_; }

private:
    RemoteHandler(std::string cmd, std::string id, std::vector<std::string> args,
                  std::shared_ptr<RemoteView> view);

    std::string peer_platform() const;
    void io_loop_entry();
    void run_port_forward_loop(hbb_common::mpsc::UnboundedSender<Data> sender,
                               hbb_common::mpsc::UnboundedReceiver<Data> receiver);
    void run_remote_session(hbb_common::TcpFramedStream peer, bool direct,
                            hbb_common::mpsc::UnboundedSender<Data> sender,
                            hbb_common::mpsc::UnboundedReceiver<Data> receiver,
                            bool enable_clipboard);

    mutable std::shared_mutex mu_;
    std::shared_ptr<RemoteView> view_;
    std::optional<hbb_common::mpsc::UnboundedSender<Data>> sender_;
    std::thread io_thread_;
    std::unordered_map<std::string, std::string> close_state_;

    std::string cmd_;
    std::string id_;
    std::vector<std::string> args_;
    LoginPtr lc_;
};

}  // namespace rustdesk::ui
