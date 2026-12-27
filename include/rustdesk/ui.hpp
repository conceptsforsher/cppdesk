// ui.hpp — перевод src/ui.rs (контроллер главного окна, трея и дочерних сессий, step 22).
#pragma once

#include <hbb_common/config.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rustdesk::ui {

// Childs = Arc<Mutex<(bool, HashMap<(String, String), Child>)>> parity.
struct ChildsState {
    std::mutex mutex;
    bool updated = false;
    // Ключ: id + '\0' + remote_type; значение: pid дочернего процесса.
    std::unordered_map<std::string, intptr_t> children;
};
using ChildsPtr = std::shared_ptr<ChildsState>;

struct StatusState {
    std::mutex mutex;
    int32_t status = 0;
    bool key_confirmed = false;
};

struct OptionsState {
    std::mutex mutex;
    std::unordered_map<std::string, std::string> options;
};

// Контроллер главного окна и окна установки (struct UI parity в src/ui.rs).
class UI {
public:
    explicit UI(ChildsPtr childs, bool start_status_poll = true);
    ~UI();

    UI(const UI&) = delete;
    UI& operator=(const UI&) = delete;

    void stop();

    bool recent_sessions_updated();
    std::string get_id();
    std::string get_password();
    void update_password(const std::string& password);
    std::string get_remote_id();
    void set_remote_id(const std::string& id);
    void goto_install();
    void install_me(const std::string& options);
    void update_me(const std::string& path);
    std::string get_option(const std::string& key) const;
    std::unordered_map<std::string, std::string> get_options() const;
    void set_options(const std::unordered_map<std::string, std::string>& opts);
    std::string test_if_valid_server(const std::string& host) const;
    std::vector<std::string> get_sound_inputs() const;
    std::string install_path() const;
    bool is_installed() const;
    bool is_installed_lower_version() const;
    void save_size(int32_t x, int32_t y, int32_t w, int32_t h);
    hbb_common::Size get_size() const;
    std::pair<int32_t, bool> get_connect_status() const;
    // Каждый элемент: (id, username, hostname, platform).
    std::vector<std::tuple<std::string, std::string, std::string, std::string>>
    get_recent_sessions() const;
    std::string get_icon() const;
    void remove_peer(const std::string& id);
    void new_remote(const std::string& id, const std::string& remote_type);
    bool is_process_trusted(bool prompt) const;
    bool is_can_screen_recording(bool prompt) const;
    std::string get_error() const;
    bool is_login_wayland() const;
    void fix_login_wayland();
    std::string get_software_update_url() const;
    std::string get_new_version() const;
    std::string get_version() const;
    std::string get_app_name() const;
    std::string get_software_ext() const;
    std::string get_software_store_path() const;
    void open_url(const std::string& url) const;

private:
    ChildsPtr childs_;
    std::shared_ptr<StatusState> status_;
    std::shared_ptr<OptionsState> options_;
    std::shared_ptr<std::atomic<bool>> stop_flag_;
    std::thread status_thread_;
};

// Фоновая очистка завершившихся дочерних процессов (check_zombie parity).
void check_zombie(ChildsPtr childs, std::shared_ptr<std::atomic<bool>> stop);

// Список системных источников звука (get_sound_inputs parity).
std::vector<std::string> get_sound_inputs();

// Запуск иконки системного трея (--tray, start_tray parity).
void start_tray();

// Точка входа графического интерфейса (src/ui.rs::start parity).
void start(std::vector<std::string>& args);

#if defined(__APPLE__)
void macos_make_menubar();
#endif

}  // namespace rustdesk::ui
