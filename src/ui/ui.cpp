// ui.cpp — translation of src/ui.rs (UI controller, IPC status, tray, and window dispatch).
#include <rustdesk/ui.hpp>

#include <rustdesk/common.hpp>
#include <rustdesk/gtk_ui.hpp>
#include <rustdesk/ipc.hpp>
#include <rustdesk/platform.hpp>
#include <rustdesk/process.hpp>

#include <cppdesk/version.hpp>
#include <hbb_common/config.hpp>
#include <hbb_common/icon.hpp>
#include <hbb_common/util.hpp>
#include <systray/systray.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <thread>

#if !defined(_WIN32)
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#endif

namespace rustdesk::ui {
namespace {

std::string child_key(const std::string& id, const std::string& remote_type) {
    return id + '\0' + remote_type;
}

bool try_wait_child(intptr_t pid) {
#if !defined(_WIN32)
    int st = 0;
    const pid_t r = ::waitpid(static_cast<pid_t>(pid), &st, WNOHANG);
    return r == static_cast<pid_t>(pid) || r < 0;
#else
    (void)pid;
    return false;
#endif
}

void kill_child(intptr_t pid) {
#if !defined(_WIN32)
    ::kill(static_cast<pid_t>(pid), SIGKILL);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    int st = 0;
    ::waitpid(static_cast<pid_t>(pid), &st, WNOHANG);
#else
    (void)pid;
#endif
}

void check_connect_status_loop(bool reconnect, std::shared_ptr<StatusState> status,
                               std::shared_ptr<OptionsState> options,
                               std::shared_ptr<std::atomic<bool>> stop) {
    bool key_confirmed = false;
    while (!stop->load()) {
        try {
            ipc::Connection c = ipc::connect(1000, "");
            auto last_tick = std::chrono::steady_clock::now() - std::chrono::seconds(2);
            while (!stop->load()) {
                const auto now = std::chrono::steady_clock::now();
                if (now - last_tick >= std::chrono::seconds(1)) {
                    last_tick = now;
                    try {
                        c.send(ipc::Data::OnlineStatus{});
                        c.send(ipc::Data::Options{});
                    } catch (const std::exception&) {
                        break;
                    }
                }
                const auto next = c.next_timeout2(200);
                if (!next) {
                    continue;
                }
                if (*next) {
                    if (const auto* opt = (*next)->get_if<ipc::Data::Options>()) {
                        if (opt->value) {
                            std::lock_guard<std::mutex> lock(options->mutex);
                            options->options = *opt->value;
                        }
                    } else if (const auto* os = (*next)->get_if<ipc::Data::OnlineStatus>()) {
                        if (os->value) {
                            int64_t x = os->value->first;
                            if (x > 0) x = 1;
                            key_confirmed = os->value->second;
                            std::lock_guard<std::mutex> lock(status->mutex);
                            status->status = static_cast<int32_t>(x);
                            status->key_confirmed = key_confirmed;
                        }
                    }
                }
            }
        } catch (const std::exception&) {
            // Connection to the IPC server is lost or not yet established.
        }
        if (stop->load()) {
            break;
        }
        if (!reconnect) {
            std::exit(0);
        }
        {
            std::lock_guard<std::mutex> lock(status->mutex);
            status->status = -1;
            status->key_confirmed = key_confirmed;
        }
        for (int i = 0; i < 10 && !stop->load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}

}  // namespace

std::vector<std::string> get_sound_inputs() {
    std::vector<std::string> out;
#if defined(__linux__)
    for (auto& [name, desc] : platform::get_pa_sources()) {
        (void)name;
        out.push_back(std::move(desc));
    }
#endif
    return out;
}

UI::UI(ChildsPtr childs, bool start_status_poll)
    : childs_(childs ? std::move(childs) : std::make_shared<ChildsState>()),
      status_(std::make_shared<StatusState>()),
      options_(std::make_shared<OptionsState>()),
      stop_flag_(std::make_shared<std::atomic<bool>>(false)) {
    if (start_status_poll) {
        status_thread_ = std::thread(check_connect_status_loop, true, status_, options_, stop_flag_);
    }
}

UI::~UI() { stop(); }

void UI::stop() {
    if (stop_flag_) {
        stop_flag_->store(true);
    }
    if (status_thread_.joinable()) {
        status_thread_.join();
    }
}

bool UI::recent_sessions_updated() {
    std::lock_guard<std::mutex> lock(childs_->mutex);
    if (childs_->updated) {
        childs_->updated = false;
        return true;
    }
    return false;
}

std::string UI::get_id() { return ipc::get_id(); }

std::string UI::get_password() { return ipc::get_password(); }

void UI::update_password(const std::string& password) {
    try {
        ipc::set_password(password.empty() ? hbb_common::get_auto_password() : password);
    } catch (const std::exception&) {
    }
}

std::string UI::get_remote_id() { return hbb_common::get_remote_id(); }

void UI::set_remote_id(const std::string& id) { hbb_common::set_remote_id(id); }

void UI::goto_install() {
    try {
        (void)run_me({"--install"});
    } catch (const std::exception&) {
    }
}

void UI::install_me(const std::string& options) {
#if defined(_WIN32)
    std::thread([options]() {
        try {
            platform::install_me(options);
        } catch (const std::exception&) {
        }
        std::exit(0);
    }).detach();
#else
    (void)options;
#endif
}

void UI::update_me(const std::string& path) {
#if defined(__linux__)
    try {
        (void)process::spawn("pkexec", {"apt", "install", "-f", path});
    } catch (const std::exception&) {
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
    try {
        (void)run_me({});
    } catch (const std::exception&) {
    }
#elif defined(_WIN32)
    std::string p = path;
    if (p.empty()) {
        try {
            p = process::current_exe();
        } catch (const std::exception&) {
        }
    }
    try {
        (void)process::spawn(p, {"--update"});
    } catch (const std::exception&) {
    }
    std::exit(0);
#else
    (void)path;
#endif
}

std::string UI::get_option(const std::string& key) const {
    std::lock_guard<std::mutex> lock(options_->mutex);
    const auto it = options_->options.find(key);
    return it != options_->options.end() ? it->second : "";
}

std::unordered_map<std::string, std::string> UI::get_options() const {
    std::lock_guard<std::mutex> lock(options_->mutex);
    return options_->options;
}

void UI::set_options(const std::unordered_map<std::string, std::string>& opts) {
    std::unordered_map<std::string, std::string> filtered;
    for (const auto& [k, v] : opts) {
        if (!v.empty()) {
            filtered[k] = v;
        }
    }
    try {
        ipc::set_options(filtered);
    } catch (const std::exception&) {
    }
}

std::string UI::test_if_valid_server(const std::string& host) const {
    return rustdesk::test_if_valid_server(host);
}

std::vector<std::string> UI::get_sound_inputs() const { return rustdesk::ui::get_sound_inputs(); }

std::string UI::install_path() const {
#if defined(_WIN32)
    return std::get<1>(platform::get_install_info());
#else
    return "";
#endif
}

bool UI::is_installed() const { return platform::is_installed(); }

bool UI::is_installed_lower_version() const {
#if defined(_WIN32)
    const std::string installed = platform::get_installed_version();
    return get_version_number(cppdesk::kVersion) > get_version_number(installed);
#else
    return false;
#endif
}

void UI::save_size(int32_t x, int32_t y, int32_t w, int32_t h) {
    hbb_common::set_size(x, y, w, h);
}

hbb_common::Size UI::get_size() const { return hbb_common::get_size(); }

std::pair<int32_t, bool> UI::get_connect_status() const {
    std::lock_guard<std::mutex> lock(status_->mutex);
    return {status_->status, status_->key_confirmed};
}

std::vector<std::tuple<std::string, std::string, std::string, std::string>>
UI::get_recent_sessions() const {
    std::vector<std::tuple<std::string, std::string, std::string, std::string>> out;
    for (const auto& [id, tp, info] : hbb_common::peers()) {
        (void)tp;
        out.emplace_back(id, info.username, info.hostname, info.platform);
    }
    return out;
}

std::string UI::get_icon() const { return hbb_common::kIcon; }

void UI::remove_peer(const std::string& id) { hbb_common::peer_remove(id); }

void UI::new_remote(const std::string& id, const std::string& remote_type) {
    std::lock_guard<std::mutex> lock(childs_->mutex);
    const std::string key = child_key(id, remote_type);
    auto it = childs_->children.find(key);
    if (it != childs_->children.end()) {
        if (try_wait_child(it->second)) {
            childs_->children.erase(it);
        } else {
            if (remote_type == "rdp") {
                kill_child(it->second);
                childs_->children.erase(it);
            } else {
                return;
            }
        }
    }
    try {
        const intptr_t pid = run_me({"--" + remote_type, id});
        childs_->children[key] = pid;
    } catch (const std::exception&) {
    }
}

bool UI::is_process_trusted(bool prompt) const {
#if defined(__APPLE__)
    return platform::is_process_trusted(prompt);
#else
    (void)prompt;
    return true;
#endif
}

bool UI::is_can_screen_recording(bool prompt) const {
#if defined(__APPLE__)
    return platform::is_can_screen_recording(prompt);
#else
    (void)prompt;
    return true;
#endif
}

std::string UI::get_error() const {
#if defined(__linux__)
    const std::string dtype = platform::get_display_server();
    if (!dtype.empty() && dtype != "x11") {
        return "Unsupported display server type " + dtype + ", x11 expected!";
    }
#endif
    return "";
}

bool UI::is_login_wayland() const {
#if defined(__linux__)
    return platform::is_login_wayland();
#else
    return false;
#endif
}

void UI::fix_login_wayland() {
#if defined(__linux__)
    platform::fix_login_wayland();
#endif
}

std::string UI::get_software_update_url() const {
    std::lock_guard<std::mutex> lock(update_url_lock());
    return software_update_url();
}

std::string UI::get_new_version() const {
    std::lock_guard<std::mutex> lock(update_url_lock());
    return hbb_common::get_version_from_url(software_update_url());
}

std::string UI::get_version() const { return cppdesk::kVersion; }

std::string UI::get_app_name() const { return hbb_common::kAppName; }

std::string UI::get_software_ext() const {
#if defined(_WIN32)
    return "exe";
#elif defined(__APPLE__)
    return "dmg";
#else
    return "deb";
#endif
}

std::string UI::get_software_store_path() const {
    std::string url;
    {
        std::lock_guard<std::mutex> lock(update_url_lock());
        url = software_update_url();
    }
    std::string name = hbb_common::kAppName;
    if (const size_t slash = url.rfind('/'); slash != std::string::npos && slash + 1 < url.size()) {
        name = url.substr(slash + 1);
    } else if (!url.empty()) {
        name = url;
    }
    const auto p = std::filesystem::temp_directory_path() / name;
    return p.string() + "." + get_software_ext();
}

void UI::open_url(const std::string& url) const {
#if defined(_WIN32)
    const char* p = "explorer";
#elif defined(__APPLE__)
    const char* p = "open";
#else
    const char* p = "xdg-open";
#endif
    try {
        (void)process::spawn(p, {url});
    } catch (const std::exception&) {
    }
}

void check_zombie(ChildsPtr childs, std::shared_ptr<std::atomic<bool>> stop) {
    while (!stop->load()) {
        {
            std::lock_guard<std::mutex> lock(childs->mutex);
            size_t removed = 0;
            for (auto it = childs->children.begin(); it != childs->children.end();) {
                if (try_wait_child(it->second)) {
                    it = childs->children.erase(it);
                    ++removed;
                } else {
                    ++it;
                }
            }
            if (removed > 0) {
                childs->updated = true;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

void start_tray() {
    auto app = systray::Application::create();
    app.set_tooltip(hbb_common::kAppName);
    app.add_menu_item("Open Window", [](systray::Application&) {
        try {
            (void)run_me({});
        } catch (const std::exception&) {
        }
    });
    auto status = std::make_shared<StatusState>();
    auto options = std::make_shared<OptionsState>();
    auto stop_flag = std::make_shared<std::atomic<bool>>(false);
    std::thread poll_th(check_connect_status_loop, false, status, options, stop_flag);
    auto idx_stopped = std::make_shared<std::pair<uint32_t, int>>(0, 0);

    app.set_timer(std::chrono::milliseconds(1000), [options, idx_stopped](systray::Application& a) {
        bool stopped_flag = false;
        {
            std::lock_guard<std::mutex> lock(options->mutex);
            auto it = options->options.find("stop-service");
            stopped_flag = (it != options->options.end() && !it->second.empty());
        }
        const int state = stopped_flag ? 2 : 1;
        if (state != idx_stopped->second) {
            if (idx_stopped->first > 0) {
                a.remove_menu_item(idx_stopped->first);
            }
            if (state == 1) {
                idx_stopped->first = a.add_menu_item("Stop Service", [](systray::Application&) {
                    ipc::set_option("stop-service", "Y");
                });
            } else {
                idx_stopped->first = a.add_menu_item("Start Service", [](systray::Application&) {
                    ipc::set_option("stop-service", "");
                });
            }
            idx_stopped->second = state;
        }
    });
    app.wait_for_message();
    stop_flag->store(true);
    if (poll_th.joinable()) poll_th.join();
}

void start(std::vector<std::string>& args) {
    if (!args.empty() && args[0] == "--tray") {
        while (true) {
            try {
                start_tray();
                break;
            } catch (const std::exception&) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
            }
        }
        return;
    }

#if defined(__APPLE__)
    macos_make_menubar();
#endif

    if (args.size() > 1 && args[0] == "--play") {
        args[0] = "--connect";
        const std::filesystem::path p(args[1]);
        args[1] = p.stem().string();
    }

    if (args.empty()) {
        auto childs = std::make_shared<ChildsState>();
        auto stop_z = std::make_shared<std::atomic<bool>>(false);
        std::thread zth(check_zombie, childs, stop_z);
        check_software_update();
        gtk_frontend::run_main_window(childs);
        stop_z->store(true);
        if (zth.joinable()) zth.join();
    } else if (args[0] == "--install") {
        auto childs = std::make_shared<ChildsState>();
        gtk_frontend::run_install_window(childs);
    } else if (args[0] == "--cm") {
        gtk_frontend::run_cm_window();
    } else if ((args[0] == "--connect" || args[0] == "--file-transfer" ||
                args[0] == "--port-forward" || args[0] == "--rdp") &&
               args.size() > 1) {
        const std::string cmd = args[0];
        const std::string id = args[1];
        std::vector<std::string> rest(args.begin() + 2, args.end());
        gtk_frontend::run_remote_window(cmd, id, rest);
    } else {
        std::cerr << "Wrong command:";
        for (const auto& a : args) std::cerr << ' ' << a;
        std::cerr << '\n';
    }
}

}  // namespace rustdesk::ui
