// SPDX-License-Identifier: AGPL-3.0-only
// gtk_extras.hpp — Additional Native GTK3 + Cairo Desktop Windows & Dialogs:
//   - TabbedRemoteWorkspace (multi-session tabbed desktop workspace)
//   - CameraViewerWindow (live ViewCamera VP9/AV1 webcam viewer)
//   - TrustedDevicesDialog (trusted device v2 token list / revoke / clear)
//   - AddressBookDialog (peer alias/tag/note editor + LAN scan + Wake-on-LAN)
//   - AuditAndPluginsDialog (audit log viewer + plugin manager + update checker)
#pragma once

#include <rustdesk/tray_and_account.hpp>
#include <rustdesk/trusted_devices.hpp>
#include <rustdesk/ui/gtk_app.hpp>

#include <memory>
#include <string>
#include <vector>

namespace rustdesk::ui::gtk {

// Multi-session tabbed workspace hosting multiple remote desktops in one window.
class TabbedRemoteWorkspace {
public:
    TabbedRemoteWorkspace();
    ~TabbedRemoteWorkspace();

    GtkWidget* window() const { return window_; }
    void show();
    void close();

    int add_session_tab(std::shared_ptr<SessionController> controller);
    bool close_tab(int page_index);
    int tab_count() const;

private:
    struct TabEntry {
        std::shared_ptr<SessionController> controller;
        std::unique_ptr<RemoteCanvasWidget> canvas;
        GtkWidget* container = nullptr;
    };

    GtkWidget* window_ = nullptr;
    GtkWidget* notebook_ = nullptr;
    std::vector<TabEntry> tabs_;
};

// Live ViewCamera window (webcam stream canvas + camera selector + snapshot).
class CameraViewerWindow {
public:
    explicit CameraViewerWindow(std::shared_ptr<SessionController> controller);
    ~CameraViewerWindow();

    GtkWidget* window() const { return window_; }
    RemoteCanvasWidget* canvas() const { return canvas_.get(); }
    void show();
    void close();
    void set_camera_list(const std::vector<std::string>& names);
    int camera_count() const;

private:
    std::shared_ptr<SessionController> controller_;
    GtkWidget* window_ = nullptr;
    GtkWidget* cam_combo_ = nullptr;
    std::unique_ptr<RemoteCanvasWidget> canvas_;
    int cam_count_ = 0;
};

// Trusted Devices v2 Manager Dialog (list / remove / clear enrolled devices).
class TrustedDevicesDialog {
public:
    TrustedDevicesDialog(GtkWindow* parent, trusted_devices::Grants* grants);
    ~TrustedDevicesDialog();

    GtkWidget* dialog() const { return dialog_; }
    void show();
    void reload();
    void clear_all();
    size_t row_count() const;

private:
    trusted_devices::Grants* grants_ = nullptr;
    GtkWidget* dialog_ = nullptr;
    GtkListStore* store_ = nullptr;
    GtkWidget* tree_ = nullptr;
};

// Address Book & LAN Discovery / Wake-on-LAN Manager Dialog.
class PeerManagementDialog {
public:
    PeerManagementDialog(GtkWindow* parent, UiInterface* model);
    ~PeerManagementDialog();

    GtkWidget* dialog() const { return dialog_; }
    void show();
    void reload_lan();
    bool trigger_wol(const std::string& mac);
    size_t lan_row_count() const;

private:
    UiInterface* model_ = nullptr;
    GtkWidget* dialog_ = nullptr;
    GtkListStore* lan_store_ = nullptr;
    GtkWidget* wol_entry_ = nullptr;
    GtkWidget* status_label_ = nullptr;
};

// Audit Log, Plugin Manager & Update Checker Dialog.
class AuditAndPluginsDialog {
public:
    AuditAndPluginsDialog(GtkWindow* parent, AccountAndAuditClient* audit,
                          PluginRegistry* plugins);
    ~AuditAndPluginsDialog();

    GtkWidget* dialog() const { return dialog_; }
    void show();
    void reload();
    size_t audit_row_count() const;
    size_t plugin_row_count() const;

private:
    AccountAndAuditClient* audit_ = nullptr;
    PluginRegistry* plugins_ = nullptr;
    GtkWidget* dialog_ = nullptr;
    GtkListStore* audit_store_ = nullptr;
    GtkListStore* plugin_store_ = nullptr;
};

}  // namespace rustdesk::ui::gtk
