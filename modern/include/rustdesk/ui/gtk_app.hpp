// SPDX-License-Identifier: AGPL-3.0-only
// gtk_app.hpp — Native GTK3 + Cairo desktop UI for modern CppDesk (RustDesk v1.5.5 C++20).
#pragma once

#include <rustdesk/core_main.hpp>
#include <rustdesk/ui_cm_interface.hpp>
#include <rustdesk/ui_interface.hpp>
#include <rustdesk/ui_session_interface.hpp>

#include <gtk/gtk.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::ui::gtk {

enum class ThemeMode {
    Light,
    Dark,
};

// Theme & localization utilities (modern/ui/theme.cpp).
void apply_theme(ThemeMode mode);
ThemeMode current_theme();
std::string tr(const std::string& key);
void draw_rustdesk_logo_cairo(cairo_t* cr, double x, double y, double size);

// Interactive dialogs (modern/ui/dialogs.cpp).
struct PasswordPromptResult {
    bool accepted = false;
    std::string password;
    bool remember = false;
};

struct TotpPromptResult {
    bool accepted = false;
    std::string code;
    bool trust_this_device = false;
};

PasswordPromptResult show_password_dialog(GtkWindow* parent, const std::string& remote_id,
                                          const std::string& subtitle = {});
TotpPromptResult show_totp_dialog(GtkWindow* parent, const std::string& remote_id,
                                  bool allow_trust_device = true);
std::optional<std::string> show_text_input_dialog(GtkWindow* parent, const std::string& title,
                                                  const std::string& prompt,
                                                  const std::string& initial_value = {});
void show_message_dialog(GtkWindow* parent, GtkMessageType type, const std::string& title,
                         const std::string& text);

// Remote desktop Cairo framebuffer + Whiteboard + HUD canvas (modern/ui/canvas_widget.cpp).
class RemoteCanvasWidget {
public:
    explicit RemoteCanvasWidget(SessionController* controller);
    ~RemoteCanvasWidget();

    GtkWidget* widget() const { return drawing_area_; }
    void queue_redraw();
    void set_show_hud(bool show);
    void set_whiteboard_color(uint32_t argb);
    void set_whiteboard_width(double width);

    // Direct Cairo paint entrypoint (invoked by GTK "draw" signal and testable offscreen).
    void paint(cairo_t* cr, int width, int height);
    void set_on_shortcut_action(std::function<void(const std::string& action_id)> cb);

private:
    static gboolean on_draw(GtkWidget* w, cairo_t* cr, gpointer user_data);
    static gboolean on_motion(GtkWidget* w, GdkEventMotion* ev, gpointer user_data);
    static gboolean on_button(GtkWidget* w, GdkEventButton* ev, gpointer user_data);
    static gboolean on_scroll(GtkWidget* w, GdkEventScroll* ev, gpointer user_data);
    static gboolean on_key(GtkWidget* w, GdkEventKey* ev, gpointer user_data);

    std::pair<int32_t, int32_t> map_widget_to_remote(double wx, double wy) const;

    SessionController* controller_ = nullptr;
    GtkWidget* drawing_area_ = nullptr;
    bool show_hud_ = false;
    uint32_t wb_color_ = 0xFFFF3333u;
    double wb_width_ = 3.0;
    std::function<void(const std::string&)> on_shortcut_;
};

// Remote Desktop Session Window (modern/ui/remote_window.cpp).
class RemoteSessionWindow {
public:
    explicit RemoteSessionWindow(std::shared_ptr<SessionController> controller);
    ~RemoteSessionWindow();

    GtkWidget* window() const { return window_; }
    RemoteCanvasWidget* canvas() const { return canvas_.get(); }
    void show();
    void close();
    void refresh_ui();
    void append_chat_message(const SessionChatEntry& entry);

    void set_on_open_file_transfer(std::function<void(std::shared_ptr<SessionController>)> cb);
    void set_on_open_terminal(std::function<void(std::shared_ptr<SessionController>)> cb);
    void set_on_open_port_forward(std::function<void(std::shared_ptr<SessionController>)> cb);

private:
    void build_toolbar(GtkWidget* parent_box);
    void build_display_bar(GtkWidget* parent_box);
    void build_chat_drawer(GtkWidget* parent_paned);
    void rebuild_display_buttons();

    std::shared_ptr<SessionController> controller_;
    GtkWidget* window_ = nullptr;
    GtkWidget* display_bar_ = nullptr;
    GtkWidget* status_label_ = nullptr;
    GtkWidget* chat_box_ = nullptr;
    GtkWidget* chat_view_ = nullptr;
    GtkWidget* chat_entry_ = nullptr;
    GtkWidget* record_btn_ = nullptr;
    GtkWidget* privacy_btn_ = nullptr;
    GtkWidget* wb_btn_ = nullptr;
    std::unique_ptr<RemoteCanvasWidget> canvas_;
    guint refresh_timer_id_ = 0;

    std::function<void(std::shared_ptr<SessionController>)> on_open_ft_;
    std::function<void(std::shared_ptr<SessionController>)> on_open_term_;
    std::function<void(std::shared_ptr<SessionController>)> on_open_pf_;
};

// Dual-Pane File Transfer Window (modern/ui/file_transfer_window.cpp).
class FileTransferWindow {
public:
    explicit FileTransferWindow(std::shared_ptr<SessionController> controller);
    ~FileTransferWindow();

    GtkWidget* window() const { return window_; }
    void show();
    void close();
    void refresh_local(const std::filesystem::path& dir);
    void refresh_remote(const std::string& dir);
    size_t local_row_count() const;
    size_t remote_row_count() const;

private:
    std::shared_ptr<SessionController> controller_;
    GtkWidget* window_ = nullptr;
    GtkWidget* local_path_entry_ = nullptr;
    GtkWidget* remote_path_entry_ = nullptr;
    GtkListStore* local_store_ = nullptr;
    GtkListStore* remote_store_ = nullptr;
    GtkWidget* local_tree_ = nullptr;
    GtkWidget* remote_tree_ = nullptr;
    GtkWidget* job_status_label_ = nullptr;
    std::filesystem::path current_local_dir_;
    std::string current_remote_dir_;
    bool show_hidden_ = false;
};

// Interactive POSIX Remote Terminal Window (modern/ui/terminal_window.cpp).
class TerminalWindow {
public:
    explicit TerminalWindow(std::shared_ptr<SessionController> controller);
    ~TerminalWindow();

    GtkWidget* window() const { return window_; }
    void show();
    void close();
    int32_t open_new_tab();
    void append_output(int32_t terminal_id, const std::string& text);
    std::string terminal_text(int32_t terminal_id) const;
    size_t tab_count() const;

private:
    struct TabWidgets {
        int32_t terminal_id = 0;
        GtkWidget* container = nullptr;
        GtkWidget* text_view = nullptr;
        GtkWidget* input_entry = nullptr;
    };

    std::shared_ptr<SessionController> controller_;
    GtkWidget* window_ = nullptr;
    GtkWidget* notebook_ = nullptr;
    int32_t next_tid_ = 1;
    std::vector<TabWidgets> tabs_;
};

// Port Forwarding Tunnel Manager Window (modern/ui/port_forward_window.cpp).
class PortForwardWindow {
public:
    explicit PortForwardWindow(std::shared_ptr<SessionController> controller);
    ~PortForwardWindow();

    GtkWidget* window() const { return window_; }
    void show();
    void close();
    void reload_rules();
    bool add_rule_from_inputs(uint16_t local_port, const std::string& remote_host,
                              uint16_t remote_port, bool is_rdp = false);
    size_t rule_count() const;

private:
    std::shared_ptr<SessionController> controller_;
    GtkWidget* window_ = nullptr;
    GtkListStore* store_ = nullptr;
    GtkWidget* tree_ = nullptr;
    GtkWidget* local_port_entry_ = nullptr;
    GtkWidget* remote_host_entry_ = nullptr;
    GtkWidget* remote_port_entry_ = nullptr;
    GtkWidget* rdp_check_ = nullptr;
};

// Tabbed Settings Dialog (modern/ui/settings_dialog.cpp).
class SettingsDialog {
public:
    explicit SettingsDialog(GtkWindow* parent, UiInterface* model);
    ~SettingsDialog();

    GtkWidget* dialog() const { return dialog_; }
    void show();
    void apply_and_save();
    int page_count() const;

private:
    GtkWidget* build_general_tab();
    GtkWidget* build_security_tab();
    GtkWidget* build_network_tab();
    GtkWidget* build_display_tab();
    GtkWidget* build_audio_tab();
    GtkWidget* build_account_printer_tab();
    GtkWidget* build_about_tab();

    UiInterface* model_ = nullptr;
    GtkWidget* dialog_ = nullptr;
    GtkWidget* notebook_ = nullptr;

    // Form controls saved on Apply.
    GtkWidget* lang_combo_ = nullptr;
    GtkWidget* theme_combo_ = nullptr;
    GtkWidget* approve_combo_ = nullptr;
    GtkWidget* direct_ip_check_ = nullptr;
    GtkWidget* whitelist_entry_ = nullptr;
    GtkWidget* id_srv_entry_ = nullptr;
    GtkWidget* relay_srv_entry_ = nullptr;
    GtkWidget* api_srv_entry_ = nullptr;
    GtkWidget* key_entry_ = nullptr;
    GtkWidget* proxy_host_entry_ = nullptr;
    GtkWidget* proxy_user_entry_ = nullptr;
    GtkWidget* proxy_pass_entry_ = nullptr;
    GtkWidget* allow_ws_check_ = nullptr;
    GtkWidget* ice_entry_ = nullptr;
    GtkWidget* codec_combo_ = nullptr;
    GtkWidget* quality_combo_ = nullptr;
    GtkWidget* fps_spin_ = nullptr;
    GtkWidget* i444_check_ = nullptr;
    GtkWidget* audio_enable_check_ = nullptr;
    GtkWidget* totp_status_label_ = nullptr;
};

// Incoming Connection Manager Window (modern/ui/cm_window.cpp).
class ConnectionManagerWindow {
public:
    explicit ConnectionManagerWindow(ConnectionManagerModel* model);
    ~ConnectionManagerWindow();

    GtkWidget* window() const { return window_; }
    void show();
    void close();
    void refresh_clients();
    size_t displayed_client_count() const;

private:
    ConnectionManagerModel* model_ = nullptr;
    GtkWidget* window_ = nullptr;
    GtkWidget* clients_list_ = nullptr;
    GtkWidget* chat_view_ = nullptr;
    GtkWidget* chat_entry_ = nullptr;
    GtkWidget* status_label_ = nullptr;
    int32_t selected_conn_id_ = 0;
};

// Main Desktop Window (modern/ui/main_window.cpp).
class MainWindow {
public:
    explicit MainWindow(UiInterface* model, ConnectionManagerModel* cm_model = nullptr);
    ~MainWindow();

    GtkWidget* window() const { return window_; }
    void show();
    void close();
    void refresh_identity();
    void refresh_peer_tabs();
    void set_search_query(const std::string& query);
    void set_connect_target(const std::string& target);
    std::string connect_target() const;
    int peer_tab_count() const;

    void set_on_connect(std::function<void(const std::string& target, client::ClientMode mode)> cb);
    void set_on_open_settings(std::function<void()> cb);
    void set_on_open_cm(std::function<void()> cb);
    void set_on_open_peers_mgr(std::function<void()> cb);
    void set_on_open_trusted_devices(std::function<void()> cb);
    void set_on_open_audit_plugins(std::function<void()> cb);

private:
    GtkWidget* build_left_pane();
    GtkWidget* build_right_pane();
    void populate_peer_list(GtkWidget* flow_box, const std::vector<PeerCard>& peers);

    UiInterface* model_ = nullptr;
    ConnectionManagerModel* cm_model_ = nullptr;
    GtkWidget* window_ = nullptr;
    GtkWidget* id_label_ = nullptr;
    GtkWidget* pw_label_ = nullptr;
    GtkWidget* pw_toggle_btn_ = nullptr;
    GtkWidget* status_dot_ = nullptr;
    GtkWidget* status_text_ = nullptr;
    GtkWidget* target_entry_ = nullptr;
    GtkWidget* mode_combo_ = nullptr;
    GtkWidget* search_entry_ = nullptr;
    GtkWidget* peer_notebook_ = nullptr;
    GtkWidget* recent_box_ = nullptr;
    GtkWidget* fav_box_ = nullptr;
    GtkWidget* lan_box_ = nullptr;
    GtkWidget* ab_box_ = nullptr;
    GtkWidget* group_box_ = nullptr;

    bool pw_visible_ = false;
    std::string search_query_;
    std::function<void(const std::string&, client::ClientMode)> on_connect_;
    std::function<void()> on_open_settings_;
    std::function<void()> on_open_cm_;
    std::function<void()> on_open_peers_mgr_;
    std::function<void()> on_open_trusted_devices_;
    std::function<void()> on_open_audit_plugins_;
};

// Launches the full GTK3 + Cairo desktop application (registered with core_main).
int run_desktop_app(const CliArgs& args);

}  // namespace rustdesk::ui::gtk
