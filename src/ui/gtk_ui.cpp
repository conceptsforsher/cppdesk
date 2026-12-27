// gtk_ui.cpp — нативный графический интерфейс GTK3 + Cairo (замена Sciter, step 22).
//
// Реализует все четыре окна RustDesk:
// - Главное окно (ID, пароль, статус сети, подключение, недавние сессии, настройки)
// - Менеджер подключений (--cm: входящие клиенты, принятие/отклонение, права, чат)
// - Окно удалённого сеанса (--connect / --file-transfer / --port-forward / --rdp):
//   видеохолст Cairo RGB32, ввод мыши/клавиатуры, кастомный курсор, панель инструментов,
//   переключение дисплеев, качество, чат, двухпанельный файловый менеджер, проброс портов
// - Окно установки (--install)
#include <rustdesk/gtk_ui.hpp>

#if defined(__linux__)

#include <gtk/gtk.h>
#include <gdk/gdkkeysyms.h>
#include <cairo.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace rustdesk::ui::gtk_frontend {
namespace {

void post_gtk(std::function<void()> fn) {
    auto* heap_fn = new std::function<void()>(std::move(fn));
    g_idle_add(
        [](gpointer data) -> gboolean {
            std::unique_ptr<std::function<void()>> f(
                static_cast<std::function<void()>*>(data));
            (*f)();
            return G_SOURCE_REMOVE;
        },
        heap_fn);
}

bool ensure_gtk_init() {
    const char* disp = std::getenv("DISPLAY");
    if (!disp || disp[0] == '\0') {
        return false;
    }
    return gtk_init_check(nullptr, nullptr) != FALSE;
}

// --- Главное окно (index.html parity) -----------------------------------------

struct MainWindowCtx {
    std::unique_ptr<UI> ui;
    GtkWidget* window = nullptr;
    GtkWidget* id_entry = nullptr;
    GtkWidget* pw_entry = nullptr;
    GtkWidget* status_label = nullptr;
    GtkWidget* remote_entry = nullptr;
    GtkWidget* recent_list = nullptr;
    GtkWidget* error_label = nullptr;
    guint timer_id = 0;

    void refresh_recent() {
        if (!recent_list) return;
        GList* children = gtk_container_get_children(GTK_CONTAINER(recent_list));
        for (GList* l = children; l != nullptr; l = l->next) {
            gtk_widget_destroy(GTK_WIDGET(l->data));
        }
        g_list_free(children);

        for (const auto& [id, user, host, plat] : ui->get_recent_sessions()) {
            GtkWidget* row_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            std::string label = id;
            if (!user.empty() || !host.empty()) {
                label += "  (" + user + "@" + host;
                if (!plat.empty()) label += " / " + plat;
                label += ")";
            }
            GtkWidget* lbl = gtk_label_new(label.c_str());
            gtk_label_set_xalign(GTK_LABEL(lbl), 0.0f);
            gtk_box_pack_start(GTK_BOX(row_box), lbl, TRUE, TRUE, 4);

            GtkWidget* btn_conn = gtk_button_new_with_label("Connect");
            auto* id_copy = new std::string(id);
            g_object_set_data_full(G_OBJECT(btn_conn), "peer_id", id_copy,
                                   [](gpointer p) { delete static_cast<std::string*>(p); });
            g_signal_connect(
                btn_conn, "clicked",
                G_CALLBACK(+[](GtkButton* btn, gpointer ud) {
                    auto* ctx = static_cast<MainWindowCtx*>(ud);
                    const auto* pid =
                        static_cast<const std::string*>(g_object_get_data(G_OBJECT(btn), "peer_id"));
                    if (pid && ctx->ui) {
                        ctx->ui->set_remote_id(*pid);
                        ctx->ui->new_remote(*pid, "connect");
                    }
                }),
                this);
            gtk_box_pack_end(GTK_BOX(row_box), btn_conn, FALSE, FALSE, 2);

            GtkWidget* row = gtk_list_box_row_new();
            gtk_container_add(GTK_CONTAINER(row), row_box);
            gtk_list_box_insert(GTK_LIST_BOX(recent_list), row, -1);
        }
        gtk_widget_show_all(recent_list);
    }

    void refresh_status() {
        if (!ui) return;
        const std::string my_id = ui->get_id();
        if (id_entry && !my_id.empty()) {
            if (std::strcmp(gtk_entry_get_text(GTK_ENTRY(id_entry)), my_id.c_str()) != 0) {
                gtk_entry_set_text(GTK_ENTRY(id_entry), my_id.c_str());
            }
        }
        const std::string pw = ui->get_password();
        if (pw_entry && !pw.empty()) {
            if (std::strcmp(gtk_entry_get_text(GTK_ENTRY(pw_entry)), pw.c_str()) != 0) {
                gtk_entry_set_text(GTK_ENTRY(pw_entry), pw.c_str());
            }
        }
        const auto [st, confirmed] = ui->get_connect_status();
        std::string st_text;
        if (st == 1 && confirmed) {
            st_text = "Ready";
        } else if (st == 1) {
            st_text = "Connecting (key unconfirmed)...";
        } else if (st == -1) {
            st_text = "Not ready. Check connection to server.";
        } else {
            st_text = "Connecting to RustDesk network...";
        }
        if (status_label) {
            gtk_label_set_text(GTK_LABEL(status_label), st_text.c_str());
        }
        if (ui->recent_sessions_updated()) {
            refresh_recent();
        }
    }

    void open_settings_dialog() {
        GtkWidget* dlg = gtk_dialog_new_with_buttons(
            "Settings", GTK_WINDOW(window), GTK_DIALOG_MODAL, "_Cancel", GTK_RESPONSE_CANCEL,
            "_Save", GTK_RESPONSE_ACCEPT, nullptr);
        GtkWidget* content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
        GtkWidget* grid = gtk_grid_new();
        gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
        gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
        gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
        gtk_box_pack_start(GTK_BOX(content), grid, TRUE, TRUE, 0);

        GtkWidget* id_srv_lbl = gtk_label_new("ID Server:");
        GtkWidget* id_srv_ent = gtk_entry_new();
        gtk_entry_set_text(GTK_ENTRY(id_srv_ent), ui->get_option("custom-rendezvous-server").c_str());
        gtk_grid_attach(GTK_GRID(grid), id_srv_lbl, 0, 0, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), id_srv_ent, 1, 0, 1, 1);

        GtkWidget* relay_lbl = gtk_label_new("Relay Server:");
        GtkWidget* relay_ent = gtk_entry_new();
        gtk_entry_set_text(GTK_ENTRY(relay_ent), ui->get_option("relay-server").c_str());
        gtk_grid_attach(GTK_GRID(grid), relay_lbl, 0, 1, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), relay_ent, 1, 1, 1, 1);

        GtkWidget* audio_lbl = gtk_label_new("Audio Input:");
        GtkWidget* audio_combo = gtk_combo_box_text_new();
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(audio_combo), "Default");
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(audio_combo), "Mute");
        const std::string cur_audio = ui->get_option("audio-input");
        int active_idx = (cur_audio == "Mute") ? 1 : 0;
        int idx = 2;
        for (const auto& name : ui->get_sound_inputs()) {
            gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(audio_combo), name.c_str());
            if (name == cur_audio) active_idx = idx;
            ++idx;
        }
        gtk_combo_box_set_active(GTK_COMBO_BOX(audio_combo), active_idx);
        gtk_grid_attach(GTK_GRID(grid), audio_lbl, 0, 2, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), audio_combo, 1, 2, 1, 1);

        GtkWidget* direct_chk = gtk_check_button_new_with_label("Enable direct IP access");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(direct_chk),
                                     !ui->get_option("direct-server").empty());
        gtk_grid_attach(GTK_GRID(grid), direct_chk, 0, 3, 2, 1);

        gtk_widget_show_all(dlg);
        if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
            auto opts = ui->get_options();
            opts["custom-rendezvous-server"] = gtk_entry_get_text(GTK_ENTRY(id_srv_ent));
            opts["relay-server"] = gtk_entry_get_text(GTK_ENTRY(relay_ent));
            gchar* sel_audio = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(audio_combo));
            if (sel_audio) {
                std::string a = sel_audio;
                g_free(sel_audio);
                opts["audio-input"] = (a == "Default") ? "" : a;
            }
            opts["direct-server"] =
                gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(direct_chk)) ? "Y" : "";
            ui->set_options(opts);
        }
        gtk_widget_destroy(dlg);
    }
};

GtkWidget* build_main_window_widget(MainWindowCtx* ctx) {
    GtkWidget* win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    ctx->window = win;
    const std::string title = ctx->ui->get_app_name() + " " + ctx->ui->get_version();
    gtk_window_set_title(GTK_WINDOW(win), title.c_str());
    const auto sz = ctx->ui->get_size();
    gtk_window_set_default_size(GTK_WINDOW(win), sz[2] > 300 ? sz[2] : 780,
                                sz[3] > 200 ? sz[3] : 520);

    GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(root), 14);
    gtk_container_add(GTK_CONTAINER(win), root);

    // Верхняя панель: слева «Ваш рабочий стол», справа «Удалённый рабочий стол».
    GtkWidget* top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_box_pack_start(GTK_BOX(root), top, FALSE, FALSE, 0);

    GtkWidget* left_frame = gtk_frame_new("Your Desktop");
    GtkWidget* left_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(left_box), 10);
    gtk_container_add(GTK_CONTAINER(left_frame), left_box);
    gtk_box_pack_start(GTK_BOX(top), left_frame, TRUE, TRUE, 0);

    GtkWidget* id_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(id_row), gtk_label_new("ID:"), FALSE, FALSE, 0);
    ctx->id_entry = gtk_entry_new();
    gtk_editable_set_editable(GTK_EDITABLE(ctx->id_entry), FALSE);
    gtk_box_pack_start(GTK_BOX(id_row), ctx->id_entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(left_box), id_row, FALSE, FALSE, 0);

    GtkWidget* pw_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_start(GTK_BOX(pw_row), gtk_label_new("Password:"), FALSE, FALSE, 0);
    ctx->pw_entry = gtk_entry_new();
    gtk_editable_set_editable(GTK_EDITABLE(ctx->pw_entry), FALSE);
    gtk_box_pack_start(GTK_BOX(pw_row), ctx->pw_entry, TRUE, TRUE, 0);
    GtkWidget* btn_refresh_pw = gtk_button_new_with_label("Refresh");
    g_signal_connect(
        btn_refresh_pw, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            auto* c = static_cast<MainWindowCtx*>(ud);
            c->ui->update_password("");
            c->refresh_status();
        }),
        ctx);
    gtk_box_pack_start(GTK_BOX(pw_row), btn_refresh_pw, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(left_box), pw_row, FALSE, FALSE, 0);

    GtkWidget* btn_settings = gtk_button_new_with_label("Settings...");
    g_signal_connect(
        btn_settings, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            static_cast<MainWindowCtx*>(ud)->open_settings_dialog();
        }),
        ctx);
    gtk_box_pack_start(GTK_BOX(left_box), btn_settings, FALSE, FALSE, 0);

    // Правая панель: подключение к удалённому ID.
    GtkWidget* right_frame = gtk_frame_new("Control Remote Desktop");
    GtkWidget* right_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(right_box), 10);
    gtk_container_add(GTK_CONTAINER(right_frame), right_box);
    gtk_box_pack_start(GTK_BOX(top), right_frame, TRUE, TRUE, 0);

    ctx->remote_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(ctx->remote_entry), "Enter Remote ID");
    gtk_entry_set_text(GTK_ENTRY(ctx->remote_entry), ctx->ui->get_remote_id().c_str());
    gtk_box_pack_start(GTK_BOX(right_box), ctx->remote_entry, FALSE, FALSE, 0);

    GtkWidget* act_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    auto add_launch_btn = [&](const char* label, const char* mode) {
        GtkWidget* b = gtk_button_new_with_label(label);
        g_object_set_data(G_OBJECT(b), "mode", const_cast<char*>(mode));
        g_signal_connect(
            b, "clicked",
            G_CALLBACK(+[](GtkButton* btn, gpointer ud) {
                auto* c = static_cast<MainWindowCtx*>(ud);
                const char* m = static_cast<const char*>(g_object_get_data(G_OBJECT(btn), "mode"));
                std::string rid = gtk_entry_get_text(GTK_ENTRY(c->remote_entry));
                rid.erase(std::remove(rid.begin(), rid.end(), ' '), rid.end());
                if (!rid.empty()) {
                    c->ui->set_remote_id(rid);
                    c->ui->new_remote(rid, m);
                }
            }),
            ctx);
        gtk_box_pack_start(GTK_BOX(act_row), b, TRUE, TRUE, 0);
    };
    add_launch_btn("Connect", "connect");
    add_launch_btn("Transfer File", "file-transfer");
    add_launch_btn("TCP Tunnel", "port-forward");
    gtk_box_pack_start(GTK_BOX(right_box), act_row, FALSE, FALSE, 0);

    // Предупреждение о Wayland/ошибках дисплея (если есть).
    const std::string err = ctx->ui->get_error();
    if (!err.empty()) {
        ctx->error_label = gtk_label_new(err.c_str());
        gtk_box_pack_start(GTK_BOX(root), ctx->error_label, FALSE, FALSE, 0);
    }

    // Недавние сессии.
    GtkWidget* rec_frame = gtk_frame_new("Recent Sessions");
    GtkWidget* scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC,
                                   GTK_POLICY_AUTOMATIC);
    ctx->recent_list = gtk_list_box_new();
    gtk_container_add(GTK_CONTAINER(scroll), ctx->recent_list);
    gtk_container_add(GTK_CONTAINER(rec_frame), scroll);
    gtk_box_pack_start(GTK_BOX(root), rec_frame, TRUE, TRUE, 0);

    // Строка статуса внизу.
    ctx->status_label = gtk_label_new("Starting...");
    gtk_label_set_xalign(GTK_LABEL(ctx->status_label), 0.0f);
    gtk_box_pack_end(GTK_BOX(root), ctx->status_label, FALSE, FALSE, 0);

    ctx->refresh_recent();
    ctx->refresh_status();
    return win;
}

// --- Окно менеджера подключений (cm.html parity) ------------------------------

class GtkCmView : public CmView, public std::enable_shared_from_this<GtkCmView> {
public:
    explicit GtkCmView(std::shared_ptr<ConnectionManager> cm) : cm_(std::move(cm)) {}

    GtkWidget* build_window() {
        window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        gtk_window_set_title(GTK_WINDOW(window_), "RustDesk — Connection Manager");
        gtk_window_set_default_size(GTK_WINDOW(window_), 460, 420);

        GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_container_set_border_width(GTK_CONTAINER(root), 10);
        gtk_container_add(GTK_CONTAINER(window_), root);

        notebook_ = gtk_notebook_new();
        gtk_box_pack_start(GTK_BOX(root), notebook_, TRUE, TRUE, 0);
        return window_;
    }

    void detach() { window_ = nullptr; notebook_ = nullptr; }

    void add_connection(int32_t id, bool is_file_transfer, const std::string& port_forward,
                        const std::string& peer_id, const std::string& name, bool authorized,
                        bool keyboard, bool clipboard, bool audio) override {
        auto weak = weak_from_this();
        post_gtk([=]() {
            auto self = weak.lock();
            if (!self || !self->notebook_) return;
            GtkWidget* page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
            gtk_container_set_border_width(GTK_CONTAINER(page), 8);

            std::string info = name + " (" + peer_id + ")";
            if (is_file_transfer) info += " [File Transfer]";
            if (!port_forward.empty()) info += " [Tunnel " + port_forward + "]";
            gtk_box_pack_start(GTK_BOX(page), gtk_label_new(info.c_str()), FALSE, FALSE, 0);

            // Чекбоксы разрешений
            GtkWidget* perms = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            auto add_perm = [&](const char* label, const char* key, bool init) {
                GtkWidget* chk = gtk_check_button_new_with_label(label);
                gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(chk), init);
                auto* ud = new std::pair<std::weak_ptr<ConnectionManager>, std::pair<int32_t, std::string>>(
                    self->cm_, {id, key});
                g_object_set_data_full(G_OBJECT(chk), "ud", ud, [](gpointer p) {
                    delete static_cast<
                        std::pair<std::weak_ptr<ConnectionManager>, std::pair<int32_t, std::string>>*>(p);
                });
                auto perm_cb = +[](GtkToggleButton* tb, gpointer data) {
                    auto* u = static_cast<
                        std::pair<std::weak_ptr<ConnectionManager>, std::pair<int32_t, std::string>>*>(
                        data);
                    if (auto cm = u->first.lock()) {
                        cm->switch_permission(u->second.first, u->second.second,
                                              gtk_toggle_button_get_active(tb) != FALSE);
                    }
                };
                g_signal_connect(chk, "toggled", G_CALLBACK(perm_cb), ud);
                gtk_box_pack_start(GTK_BOX(perms), chk, FALSE, FALSE, 0);
            };
            add_perm("Keyboard/Mouse", "keyboard", keyboard);
            add_perm("Clipboard", "clipboard", clipboard);
            add_perm("Audio", "audio", audio);
            gtk_box_pack_start(GTK_BOX(page), perms, FALSE, FALSE, 0);

            // Кнопки Accept / Dismiss
            GtkWidget* btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            if (!authorized) {
                GtkWidget* acc = gtk_button_new_with_label("Accept");
                auto* aud = new std::pair<std::weak_ptr<ConnectionManager>, int32_t>(self->cm_, id);
                g_object_set_data_full(G_OBJECT(acc), "ud", aud, [](gpointer p) {
                    delete static_cast<std::pair<std::weak_ptr<ConnectionManager>, int32_t>*>(p);
                });
                auto acc_cb = +[](GtkButton* b, gpointer data) {
                    auto* u =
                        static_cast<std::pair<std::weak_ptr<ConnectionManager>, int32_t>*>(data);
                    if (auto cm = u->first.lock()) cm->authorize(u->second);
                    gtk_widget_set_sensitive(GTK_WIDGET(b), FALSE);
                };
                g_signal_connect(acc, "clicked", G_CALLBACK(acc_cb), aud);
                gtk_box_pack_start(GTK_BOX(btns), acc, FALSE, FALSE, 0);
            }
            GtkWidget* dis = gtk_button_new_with_label("Disconnect");
            auto* dud = new std::pair<std::weak_ptr<ConnectionManager>, int32_t>(self->cm_, id);
            g_object_set_data_full(G_OBJECT(dis), "ud", dud, [](gpointer p) {
                delete static_cast<std::pair<std::weak_ptr<ConnectionManager>, int32_t>*>(p);
            });
            auto dis_cb = +[](GtkButton*, gpointer data) {
                auto* u = static_cast<std::pair<std::weak_ptr<ConnectionManager>, int32_t>*>(data);
                if (auto cm = u->first.lock()) cm->close(u->second);
            };
            g_signal_connect(dis, "clicked", G_CALLBACK(dis_cb), dud);
            gtk_box_pack_start(GTK_BOX(btns), dis, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(page), btns, FALSE, FALSE, 0);

            // Панель чата
            GtkWidget* tv = gtk_text_view_new();
            gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), FALSE);
            GtkWidget* sc = gtk_scrolled_window_new(nullptr, nullptr);
            gtk_container_add(GTK_CONTAINER(sc), tv);
            gtk_box_pack_start(GTK_BOX(page), sc, TRUE, TRUE, 0);

            GtkWidget* chat_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
            GtkWidget* entry = gtk_entry_new();
            GtkWidget* send_btn = gtk_button_new_with_label("Send");
            struct ChatData {
                std::weak_ptr<ConnectionManager> cm;
                int32_t id;
                GtkWidget* entry;
                GtkWidget* tv;
            };
            auto* cd = new ChatData{self->cm_, id, entry, tv};
            g_object_set_data_full(G_OBJECT(send_btn), "cd", cd,
                                   [](gpointer p) { delete static_cast<ChatData*>(p); });
            g_signal_connect(
                send_btn, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer data) {
                    auto* c = static_cast<ChatData*>(data);
                    const std::string text = gtk_entry_get_text(GTK_ENTRY(c->entry));
                    if (text.empty()) return;
                    if (auto cm = c->cm.lock()) cm->send_msg(c->id, text);
                    GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(c->tv));
                    GtkTextIter end;
                    gtk_text_buffer_get_end_iter(buf, &end);
                    std::string line = "Me: " + text + "\n";
                    gtk_text_buffer_insert(buf, &end, line.c_str(), -1);
                    gtk_entry_set_text(GTK_ENTRY(c->entry), "");
                }),
                cd);
            gtk_box_pack_start(GTK_BOX(chat_row), entry, TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(chat_row), send_btn, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(page), chat_row, FALSE, FALSE, 0);

            gtk_notebook_append_page(GTK_NOTEBOOK(self->notebook_), page,
                                     gtk_label_new(name.empty() ? peer_id.c_str() : name.c_str()));
            gtk_widget_show_all(page);
            self->pages_[id] = {page, tv};
            if (self->window_) gtk_window_present(GTK_WINDOW(self->window_));
        });
    }

    void remove_connection(int32_t id) override {
        auto weak = weak_from_this();
        post_gtk([weak, id]() {
            auto self = weak.lock();
            if (!self || !self->notebook_) return;
            auto it = self->pages_.find(id);
            if (it != self->pages_.end()) {
                const gint idx = gtk_notebook_page_num(GTK_NOTEBOOK(self->notebook_), it->second.first);
                if (idx >= 0) gtk_notebook_remove_page(GTK_NOTEBOOK(self->notebook_), idx);
                self->pages_.erase(it);
            }
        });
    }

    void new_message(int32_t id, const std::string& text) override {
        auto weak = weak_from_this();
        post_gtk([weak, id, text]() {
            auto self = weak.lock();
            if (!self) return;
            auto it = self->pages_.find(id);
            if (it != self->pages_.end() && it->second.second) {
                GtkTextBuffer* buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(it->second.second));
                GtkTextIter end;
                gtk_text_buffer_get_end_iter(buf, &end);
                std::string line = "Peer: " + text + "\n";
                gtk_text_buffer_insert(buf, &end, line.c_str(), -1);
            }
        });
    }

    void reset_click_callback(int64_t /*ms*/) override {}

private:
    std::shared_ptr<ConnectionManager> cm_;
    GtkWidget* window_ = nullptr;
    GtkWidget* notebook_ = nullptr;
    std::unordered_map<int32_t, std::pair<GtkWidget*, GtkWidget*>> pages_;
};

// --- Окно удалённого рабочего стола / файлов / туннелей (remote.html parity) --

class GtkRemoteView : public RemoteView, public std::enable_shared_from_this<GtkRemoteView> {
public:
    explicit GtkRemoteView(std::shared_ptr<RemoteHandler> handler) : handler_(std::move(handler)) {}

    GtkWidget* build_window() {
        window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        gtk_window_set_title(GTK_WINDOW(window_), handler_->get_id().c_str());
        const auto sz = handler_->get_size();
        gtk_window_set_default_size(GTK_WINDOW(window_), sz[2] > 300 ? sz[2] : 1024,
                                    sz[3] > 200 ? sz[3] : 680);

        GtkWidget* root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_container_add(GTK_CONTAINER(window_), root);

        if (handler_->is_file_transfer()) {
            build_file_transfer_ui(root);
        } else if (handler_->is_port_forward()) {
            build_port_forward_ui(root);
        } else {
            build_desktop_ui(root);
        }

        status_label_ = gtk_label_new("Connecting...");
        gtk_label_set_xalign(GTK_LABEL(status_label_), 0.0f);
        gtk_box_pack_end(GTK_BOX(root), status_label_, FALSE, FALSE, 4);
        return window_;
    }

    void detach() {
        std::lock_guard<std::mutex> lock(frame_mu_);
        window_ = nullptr;
        canvas_ = nullptr;
        status_label_ = nullptr;
        remote_tree_ = nullptr;
    }

    void draw_canvas(cairo_t* cr, int alloc_w, int alloc_h) {
        std::lock_guard<std::mutex> lock(frame_mu_);
        if (frame_bgra_.empty() || frame_w_ == 0 || frame_h_ == 0) {
            cairo_set_source_rgb(cr, 0.1, 0.1, 0.12);
            cairo_paint(cr);
            return;
        }
        cairo_surface_t* surf = cairo_image_surface_create_for_data(
            frame_bgra_.data(), CAIRO_FORMAT_RGB24, static_cast<int>(frame_w_),
            static_cast<int>(frame_h_), static_cast<int>(frame_w_ * 4));
        if (cairo_surface_status(surf) == CAIRO_STATUS_SUCCESS) {
            const double sx = static_cast<double>(alloc_w) / static_cast<double>(frame_w_);
            const double sy = static_cast<double>(alloc_h) / static_cast<double>(frame_h_);
            const double scale = (handler_->get_view_style() == "original") ? 1.0 : std::min(sx, sy);
            scale_ = scale > 0.0 ? scale : 1.0;
            cairo_save(cr);
            cairo_scale(cr, scale_, scale_);
            cairo_set_source_surface(cr, surf, 0, 0);
            cairo_paint(cr);
            cairo_restore(cr);
        }
        cairo_surface_destroy(surf);
    }

    // --- RemoteView callbacks (вызываются из сетевого потока) -----------------

    void set_connection_type(bool secured, bool direct) override {
        auto weak = weak_from_this();
        post_gtk([weak, secured, direct]() {
            if (auto self = weak.lock(); self && self->status_label_) {
                std::string s = secured ? "Encrypted" : "Unencrypted";
                s += direct ? " • Direct" : " • Relayed";
                gtk_label_set_text(GTK_LABEL(self->status_label_), s.c_str());
            }
        });
    }

    void msgbox(const std::string& msgtype, const std::string& title,
                const std::string& text) override {
        auto weak = weak_from_this();
        post_gtk([weak, msgtype, title, text]() {
            auto self = weak.lock();
            if (!self || !self->window_) return;
            if (self->status_label_) {
                gtk_label_set_text(GTK_LABEL(self->status_label_), (title + ": " + text).c_str());
            }
            if (msgtype == "input-password") {
                GtkWidget* dlg = gtk_dialog_new_with_buttons(
                    title.c_str(), GTK_WINDOW(self->window_), GTK_DIALOG_MODAL, "_Cancel",
                    GTK_RESPONSE_CANCEL, "_OK", GTK_RESPONSE_ACCEPT, nullptr);
                GtkWidget* area = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
                GtkWidget* ent = gtk_entry_new();
                gtk_entry_set_visibility(GTK_ENTRY(ent), FALSE);
                GtkWidget* rem = gtk_check_button_new_with_label("Remember password");
                gtk_box_pack_start(GTK_BOX(area), ent, FALSE, FALSE, 6);
                gtk_box_pack_start(GTK_BOX(area), rem, FALSE, FALSE, 6);
                gtk_widget_show_all(dlg);
                if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
                    self->handler_->login(gtk_entry_get_text(GTK_ENTRY(ent)),
                                          gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(rem)) != FALSE);
                }
                gtk_widget_destroy(dlg);
            }
        });
    }

    void close_success() override {}
    void adapt_size() override {}

    void update_pi(const hbb::PeerInfo& pi, const std::string& username) override {
        auto weak = weak_from_this();
        std::string title = handler_->get_id() + " — " + username + "@" + pi.hostname();
        post_gtk([weak, title]() {
            if (auto self = weak.lock(); self && self->window_) {
                gtk_window_set_title(GTK_WINDOW(self->window_), title.c_str());
            }
        });
    }

    void set_display(int32_t x, int32_t y, int32_t w, int32_t h) override {
        std::lock_guard<std::mutex> lock(frame_mu_);
        disp_x_ = x;
        disp_y_ = y;
        disp_w_ = w;
        disp_h_ = h;
    }

    void switch_display(int32_t /*display*/) override {}

    void render_frame(const uint8_t* bgra, size_t width, size_t height) override {
        if (!bgra || width == 0 || height == 0) return;
        {
            std::lock_guard<std::mutex> lock(frame_mu_);
            frame_w_ = width;
            frame_h_ = height;
            frame_bgra_.assign(bgra, bgra + width * height * 4);
        }
        auto weak = weak_from_this();
        post_gtk([weak]() {
            if (auto self = weak.lock(); self && self->canvas_) {
                gtk_widget_queue_draw(self->canvas_);
            }
        });
    }

    void set_cursor_data(const CursorImage& cursor) override {
        if (cursor.width <= 0 || cursor.height <= 0 ||
            cursor.rgba.size() < static_cast<size_t>(cursor.width * cursor.height * 4)) {
            return;
        }
        auto weak = weak_from_this();
        post_gtk([weak, cursor]() {
            auto self = weak.lock();
            if (!self || !self->canvas_) return;
            self->cursors_[cursor.id] = cursor;
            self->apply_cursor_gtk(cursor);
        });
    }

    void set_cursor_id(uint64_t id) override {
        auto weak = weak_from_this();
        post_gtk([weak, id]() {
            auto self = weak.lock();
            if (!self || !self->canvas_) return;
            if (auto it = self->cursors_.find(id); it != self->cursors_.end()) {
                self->apply_cursor_gtk(it->second);
            }
        });
    }

    void set_cursor_position(int32_t /*x*/, int32_t /*y*/) override {}

    void new_message(const std::string& text) override {
        auto weak = weak_from_this();
        post_gtk([weak, text]() {
            if (auto self = weak.lock(); self && self->status_label_) {
                gtk_label_set_text(GTK_LABEL(self->status_label_), ("Chat: " + text).c_str());
            }
        });
    }

    void set_permission(const std::string& /*name*/, bool /*enabled*/) override {}

    void update_folder_files(int32_t /*id*/, const std::string& path,
                             const std::vector<hbb::FileEntry>& entries, uint64_t /*total_size*/,
                             bool only_count) override {
        if (only_count) return;
        auto weak = weak_from_this();
        post_gtk([weak, path, entries]() {
            auto self = weak.lock();
            if (!self || !self->remote_store_) return;
            gtk_list_store_clear(self->remote_store_);
            if (self->remote_path_entry_ && !path.empty()) {
                gtk_entry_set_text(GTK_ENTRY(self->remote_path_entry_), path.c_str());
            }
            for (const auto& e : entries) {
                GtkTreeIter iter;
                gtk_list_store_append(self->remote_store_, &iter);
                const char* kind = (e.entry_type() == hbb::Dir || e.entry_type() == hbb::DirDrive)
                                       ? "[DIR]"
                                       : "FILE";
                gtk_list_store_set(self->remote_store_, &iter, 0, kind, 1, e.name().c_str(), 2,
                                   static_cast<guint64>(e.size()), -1);
            }
        });
    }

    void job_progress(int32_t id, int32_t /*file_num*/, double speed,
                      uint64_t finished_size) override {
        auto weak = weak_from_this();
        post_gtk([weak, id, speed, finished_size]() {
            if (auto self = weak.lock(); self && self->status_label_) {
                std::ostringstream ss;
                ss << "Job #" << id << ": " << finished_size << " B (" << static_cast<int>(speed)
                   << " B/s)";
                gtk_label_set_text(GTK_LABEL(self->status_label_), ss.str().c_str());
            }
        });
    }

    void job_done(int32_t id, int32_t /*file_num*/) override {
        auto weak = weak_from_this();
        post_gtk([weak, id]() {
            if (auto self = weak.lock(); self && self->status_label_) {
                gtk_label_set_text(GTK_LABEL(self->status_label_),
                                   ("Job #" + std::to_string(id) + " done").c_str());
            }
        });
    }

    void job_error(int32_t id, const std::string& err, int32_t /*file_num*/) override {
        auto weak = weak_from_this();
        post_gtk([weak, id, err]() {
            if (auto self = weak.lock(); self && self->status_label_) {
                gtk_label_set_text(GTK_LABEL(self->status_label_),
                                   ("Job #" + std::to_string(id) + " error: " + err).c_str());
            }
        });
    }

    void confirm_delete_files(int32_t /*id*/, int32_t /*file_num*/,
                              const std::string& /*name*/) override {}

private:
    void apply_cursor_gtk(const CursorImage& c) {
        GdkWindow* gwin = gtk_widget_get_window(canvas_);
        if (!gwin) return;
        auto* buf = static_cast<guchar*>(std::malloc(c.rgba.size()));
        if (!buf) return;
        std::memcpy(buf, c.rgba.data(), c.rgba.size());
        GdkPixbuf* pb = gdk_pixbuf_new_from_data(
            buf, GDK_COLORSPACE_RGB, TRUE, 8, c.width, c.height, c.width * 4,
            +[](guchar* pixels, gpointer) { std::free(pixels); }, nullptr);
        if (pb) {
            const int hx = std::clamp(c.hotx, 0, std::max(0, c.width - 1));
            const int hy = std::clamp(c.hoty, 0, std::max(0, c.height - 1));
            GdkCursor* cur = gdk_cursor_new_from_pixbuf(gdk_window_get_display(gwin), pb, hx, hy);
            if (cur) {
                gdk_window_set_cursor(gwin, cur);
                g_object_unref(cur);
            }
            g_object_unref(pb);
        }
    }

    void build_desktop_ui(GtkWidget* root) {
        GtkWidget* toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_container_set_border_width(GTK_CONTAINER(toolbar), 4);
        gtk_box_pack_start(GTK_BOX(root), toolbar, FALSE, FALSE, 0);

        auto add_btn = [&](const char* label, std::function<void()> cb) {
            GtkWidget* b = gtk_button_new_with_label(label);
            auto* f = new std::function<void()>(std::move(cb));
            g_object_set_data_full(G_OBJECT(b), "cb", f, [](gpointer p) {
                delete static_cast<std::function<void()>*>(p);
            });
            g_signal_connect(
                b, "clicked",
                G_CALLBACK(+[](GtkButton*, gpointer data) {
                    (*static_cast<std::function<void()>*>(data))();
                }),
                f);
            gtk_box_pack_start(GTK_BOX(toolbar), b, FALSE, FALSE, 0);
        };

        auto h = handler_;
        add_btn("Ctrl+Alt+Del", [h]() { h->ctrl_alt_del(); });
        add_btn("Lock", [h]() { h->lock_screen(); });
        add_btn("Files", [h]() { h->transfer_file(); });
        add_btn("Tunnel", [h]() { h->tunnel(); });
        add_btn("Refresh", [h]() { h->refresh_video(); });
        add_btn("Best", [h]() { h->save_image_quality("best"); });
        add_btn("Balanced", [h]() { h->save_image_quality("balanced"); });
        add_btn("Low", [h]() { h->save_image_quality("low"); });

        canvas_ = gtk_drawing_area_new();
        gtk_widget_set_can_focus(canvas_, TRUE);
        gtk_widget_add_events(canvas_, GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK |
                                           GDK_BUTTON_RELEASE_MASK | GDK_SCROLL_MASK |
                                           GDK_KEY_PRESS_MASK | GDK_KEY_RELEASE_MASK);

        g_signal_connect(
            canvas_, "draw",
            G_CALLBACK(+[](GtkWidget* w, cairo_t* cr, gpointer ud) -> gboolean {
                auto* self = static_cast<GtkRemoteView*>(ud);
                self->draw_canvas(cr, gtk_widget_get_allocated_width(w),
                                  gtk_widget_get_allocated_height(w));
                return FALSE;
            }),
            this);

        g_signal_connect(
            canvas_, "motion-notify-event",
            G_CALLBACK(+[](GtkWidget*, GdkEventMotion* ev, gpointer ud) -> gboolean {
                auto* self = static_cast<GtkRemoteView*>(ud);
                const int32_t x = static_cast<int32_t>(ev->x / self->scale_) + self->disp_x_;
                const int32_t y = static_cast<int32_t>(ev->y / self->scale_) + self->disp_y_;
                self->handler_->send_mouse(0, x, y, (ev->state & GDK_MOD1_MASK) != 0,
                                           (ev->state & GDK_CONTROL_MASK) != 0,
                                           (ev->state & GDK_SHIFT_MASK) != 0,
                                           (ev->state & GDK_SUPER_MASK) != 0);
                return TRUE;
            }),
            this);

        auto mouse_btn_cb = +[](GtkWidget* w, GdkEventButton* ev, gpointer ud) -> gboolean {
            gtk_widget_grab_focus(w);
            auto* self = static_cast<GtkRemoteView*>(ud);
            int32_t btn = 0;
            if (ev->button == 1) btn = 1;
            else if (ev->button == 3) btn = 2;
            else if (ev->button == 2) btn = 4;
            if (btn == 0) return FALSE;
            const int32_t type = (ev->type == GDK_BUTTON_RELEASE) ? 2 : 1;
            const int32_t x = static_cast<int32_t>(ev->x / self->scale_) + self->disp_x_;
            const int32_t y = static_cast<int32_t>(ev->y / self->scale_) + self->disp_y_;
            self->handler_->send_mouse((btn << 3) | type, x, y, (ev->state & GDK_MOD1_MASK) != 0,
                                       (ev->state & GDK_CONTROL_MASK) != 0,
                                       (ev->state & GDK_SHIFT_MASK) != 0,
                                       (ev->state & GDK_SUPER_MASK) != 0);
            return TRUE;
        };
        g_signal_connect(canvas_, "button-press-event", G_CALLBACK(mouse_btn_cb), this);
        g_signal_connect(canvas_, "button-release-event", G_CALLBACK(mouse_btn_cb), this);

        auto scroll_cb = +[](GtkWidget*, GdkEventScroll* ev, gpointer ud) -> gboolean {
            auto* self = static_cast<GtkRemoteView*>(ud);
            int32_t dx = 0;
            int32_t dy = 0;
            if (ev->direction == GDK_SCROLL_UP) dy = 1;
            else if (ev->direction == GDK_SCROLL_DOWN) dy = -1;
            else if (ev->direction == GDK_SCROLL_LEFT) dx = -1;
            else if (ev->direction == GDK_SCROLL_RIGHT) dx = 1;
            self->handler_->send_mouse(3, dx, dy, false, false, false, false);
            return TRUE;
        };
        g_signal_connect(canvas_, "scroll-event", G_CALLBACK(scroll_cb), this);

        auto key_cb = +[](GtkWidget*, GdkEventKey* ev, gpointer ud) -> gboolean {
            auto* self = static_cast<GtkRemoteView*>(ud);
            const std::string vk = gdk_keyval_to_vk(ev->keyval);
            const int32_t down = (ev->type == GDK_KEY_PRESS) ? 1 : 0;
            self->handler_->key_down_or_up(down, vk, static_cast<int32_t>(ev->keyval),
                                           (ev->state & GDK_MOD1_MASK) != 0,
                                           (ev->state & GDK_CONTROL_MASK) != 0,
                                           (ev->state & GDK_SHIFT_MASK) != 0,
                                           (ev->state & GDK_SUPER_MASK) != 0, false);
            return TRUE;
        };
        g_signal_connect(canvas_, "key-press-event", G_CALLBACK(key_cb), this);
        g_signal_connect(canvas_, "key-release-event", G_CALLBACK(key_cb), this);

        gtk_box_pack_start(GTK_BOX(root), canvas_, TRUE, TRUE, 0);
    }

    void build_file_transfer_ui(GtkWidget* root) {
        GtkWidget* paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_box_pack_start(GTK_BOX(root), paned, TRUE, TRUE, 0);

        // Левая панель (локальные файлы)
        GtkWidget* left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        GtkWidget* local_path = gtk_entry_new();
        gtk_entry_set_text(GTK_ENTRY(local_path), handler_->get_home_dir().c_str());
        gtk_box_pack_start(GTK_BOX(left), local_path, FALSE, FALSE, 0);
        GtkListStore* local_store = gtk_list_store_new(3, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_UINT64);
        if (auto fd = handler_->read_dir(handler_->get_home_dir(), false)) {
            for (const auto& e : fd->entries()) {
                GtkTreeIter it;
                gtk_list_store_append(local_store, &it);
                gtk_list_store_set(local_store, &it, 0,
                                   e.entry_type() == hbb::Dir ? "[DIR]" : "FILE", 1,
                                   e.name().c_str(), 2, static_cast<guint64>(e.size()), -1);
            }
        }
        GtkWidget* local_tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(local_store));
        gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(local_tree), -1, "Type",
                                                    gtk_cell_renderer_text_new(), "text", 0, nullptr);
        gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(local_tree), -1, "Name",
                                                    gtk_cell_renderer_text_new(), "text", 1, nullptr);
        GtkWidget* lsc = gtk_scrolled_window_new(nullptr, nullptr);
        gtk_container_add(GTK_CONTAINER(lsc), local_tree);
        gtk_box_pack_start(GTK_BOX(left), lsc, TRUE, TRUE, 0);
        gtk_paned_add1(GTK_PANED(paned), left);

        // Правая панель (удалённые файлы)
        GtkWidget* right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        remote_path_entry_ = gtk_entry_new();
        gtk_box_pack_start(GTK_BOX(right), remote_path_entry_, FALSE, FALSE, 0);
        remote_store_ = gtk_list_store_new(3, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_UINT64);
        remote_tree_ = gtk_tree_view_new_with_model(GTK_TREE_MODEL(remote_store_));
        gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(remote_tree_), -1, "Type",
                                                    gtk_cell_renderer_text_new(), "text", 0, nullptr);
        gtk_tree_view_insert_column_with_attributes(GTK_TREE_VIEW(remote_tree_), -1, "Name",
                                                    gtk_cell_renderer_text_new(), "text", 1, nullptr);
        GtkWidget* rsc = gtk_scrolled_window_new(nullptr, nullptr);
        gtk_container_add(GTK_CONTAINER(rsc), remote_tree_);
        gtk_box_pack_start(GTK_BOX(right), rsc, TRUE, TRUE, 0);
        gtk_paned_add2(GTK_PANED(paned), right);
    }

    void build_port_forward_ui(GtkWidget* root) {
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_container_set_border_width(GTK_CONTAINER(box), 12);
        gtk_box_pack_start(GTK_BOX(root), box, TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(box), gtk_label_new("TCP Port Forwarding Rules"), FALSE, FALSE, 0);
        GtkWidget* list = gtk_list_box_new();
        for (const auto& [lp, rh, rp] : handler_->get_port_forwards()) {
            const std::string txt = "localhost:" + std::to_string(lp) + " -> " + rh + ":" +
                                    std::to_string(rp);
            gtk_list_box_insert(GTK_LIST_BOX(list), gtk_label_new(txt.c_str()), -1);
        }
        gtk_box_pack_start(GTK_BOX(box), list, TRUE, TRUE, 0);
    }

    std::shared_ptr<RemoteHandler> handler_;
    GtkWidget* window_ = nullptr;
    GtkWidget* canvas_ = nullptr;
    GtkWidget* status_label_ = nullptr;
    GtkWidget* remote_path_entry_ = nullptr;
    GtkWidget* remote_tree_ = nullptr;
    GtkListStore* remote_store_ = nullptr;

    std::mutex frame_mu_;
    std::vector<uint8_t> frame_bgra_;
    size_t frame_w_ = 0;
    size_t frame_h_ = 0;
    int32_t disp_x_ = 0;
    int32_t disp_y_ = 0;
    int32_t disp_w_ = 0;
    int32_t disp_h_ = 0;
    double scale_ = 1.0;
    std::unordered_map<uint64_t, CursorImage> cursors_;
};

}  // namespace

std::string gdk_keyval_to_vk(uint32_t keyval) {
    if (keyval >= GDK_KEY_a && keyval <= GDK_KEY_z) {
        return std::string("VK_") + static_cast<char>('A' + (keyval - GDK_KEY_a));
    }
    if (keyval >= GDK_KEY_A && keyval <= GDK_KEY_Z) {
        return std::string("VK_") + static_cast<char>('A' + (keyval - GDK_KEY_A));
    }
    if (keyval >= GDK_KEY_0 && keyval <= GDK_KEY_9) {
        return std::string("VK_") + static_cast<char>('0' + (keyval - GDK_KEY_0));
    }
    if (keyval >= GDK_KEY_F1 && keyval <= GDK_KEY_F12) {
        return "VK_F" + std::to_string(1 + (keyval - GDK_KEY_F1));
    }
    if (keyval >= GDK_KEY_KP_0 && keyval <= GDK_KEY_KP_9) {
        return "VK_NUMPAD" + std::to_string(keyval - GDK_KEY_KP_0);
    }
    switch (keyval) {
        case GDK_KEY_Return: return "VK_RETURN";
        case GDK_KEY_KP_Enter: return "VK_ENTER";
        case GDK_KEY_BackSpace: return "VK_BACK";
        case GDK_KEY_Tab: return "VK_TAB";
        case GDK_KEY_Escape: return "VK_ESCAPE";
        case GDK_KEY_space: return "VK_SPACE";
        case GDK_KEY_Left: return "VK_LEFT";
        case GDK_KEY_Up: return "VK_UP";
        case GDK_KEY_Right: return "VK_RIGHT";
        case GDK_KEY_Down: return "VK_DOWN";
        case GDK_KEY_Home: return "VK_HOME";
        case GDK_KEY_End: return "VK_END";
        case GDK_KEY_Page_Up: return "VK_PRIOR";
        case GDK_KEY_Page_Down: return "VK_NEXT";
        case GDK_KEY_Insert: return "VK_INSERT";
        case GDK_KEY_Delete: return "VK_DELETE";
        case GDK_KEY_Shift_L:
        case GDK_KEY_Shift_R: return "VK_SHIFT";
        case GDK_KEY_Control_L:
        case GDK_KEY_Control_R: return "VK_CONTROL";
        case GDK_KEY_Alt_L:
        case GDK_KEY_Alt_R: return "VK_MENU";
        case GDK_KEY_Caps_Lock: return "VK_CAPITAL";
        case GDK_KEY_comma: return "VK_COMMA";
        case GDK_KEY_period: return "VK_PERIOD";
        case GDK_KEY_slash: return "VK_SLASH";
        case GDK_KEY_semicolon: return "VK_SEMICOLON";
        case GDK_KEY_apostrophe: return "VK_QUOTE";
        case GDK_KEY_bracketleft: return "VK_LBRACKET";
        case GDK_KEY_bracketright: return "VK_RBRACKET";
        case GDK_KEY_backslash: return "VK_BACKSLASH";
        case GDK_KEY_minus: return "VK_MINUS";
        case GDK_KEY_equal: return "VK_PLUS";
        case GDK_KEY_grave: return "VK_GRAVE";
        case GDK_KEY_KP_Divide: return "VK_DIVIDE";
        case GDK_KEY_KP_Multiply: return "VK_MULTIPLY";
        case GDK_KEY_KP_Subtract: return "VK_SUBTRACT";
        case GDK_KEY_KP_Add: return "VK_ADD";
        case GDK_KEY_KP_Decimal: return "VK_DECIMAL";
        default: return "";
    }
}

void run_main_window(ChildsPtr childs) {
    if (!ensure_gtk_init()) {
        std::cerr << "GTK display not available (DISPLAY unset)\n";
        return;
    }
    MainWindowCtx ctx;
    ctx.ui = std::make_unique<UI>(std::move(childs), true);
    GtkWidget* win = build_main_window_widget(&ctx);

    ctx.timer_id = g_timeout_add(
        500,
        [](gpointer ud) -> gboolean {
            static_cast<MainWindowCtx*>(ud)->refresh_status();
            return G_SOURCE_CONTINUE;
        },
        &ctx);

    g_signal_connect(
        win, "destroy",
        G_CALLBACK(+[](GtkWidget*, gpointer ud) {
            auto* c = static_cast<MainWindowCtx*>(ud);
            if (c->timer_id) {
                g_source_remove(c->timer_id);
                c->timer_id = 0;
            }
            gtk_main_quit();
        }),
        &ctx);

    gtk_widget_show_all(win);
    gtk_main();
    ctx.ui->stop();
}

void run_install_window(ChildsPtr childs) {
    if (!ensure_gtk_init()) {
        return;
    }
    UI ui(std::move(childs), false);
    GtkWidget* win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(win), "Install RustDesk");
    gtk_window_set_default_size(GTK_WINDOW(win), 420, 220);

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(box), 16);
    gtk_container_add(GTK_CONTAINER(win), box);
    gtk_box_pack_start(GTK_BOX(box),
                       gtk_label_new(("Install " + ui.get_app_name() + " " + ui.get_version()).c_str()),
                       FALSE, FALSE, 0);
    GtkWidget* btn = gtk_button_new_with_label("Accept and Install");
    g_signal_connect(
        btn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer ud) {
            static_cast<UI*>(ud)->install_me("desktopicon startmenu");
            gtk_main_quit();
        }),
        &ui);
    gtk_box_pack_end(GTK_BOX(box), btn, FALSE, FALSE, 0);
    g_signal_connect(win, "destroy", G_CALLBACK(gtk_main_quit), nullptr);

    gtk_widget_show_all(win);
    gtk_main();
}

void run_cm_window() {
    if (!ensure_gtk_init()) {
        return;
    }
    auto cm = ConnectionManager::create();
    auto view = std::make_shared<GtkCmView>(cm);
    cm->set_view(view);
    cm->start_background("_cm", true, "_pa");

    GtkWidget* win = view->build_window();
    g_signal_connect(
        win, "destroy",
        G_CALLBACK(+[](GtkWidget*, gpointer ud) {
            static_cast<GtkCmView*>(ud)->detach();
            gtk_main_quit();
        }),
        view.get());

    gtk_widget_show_all(win);
    gtk_main();
    cm->stop();
}

void run_remote_window(const std::string& cmd, const std::string& id,
                       const std::vector<std::string>& args) {
    if (!ensure_gtk_init()) {
        return;
    }
    auto handler = RemoteHandler::create(cmd, id, args);
    auto view = std::make_shared<GtkRemoteView>(handler);
    handler->set_view(view);

    GtkWidget* win = view->build_window();
    g_signal_connect(
        win, "destroy",
        G_CALLBACK(+[](GtkWidget*, gpointer ud) {
            static_cast<GtkRemoteView*>(ud)->detach();
            gtk_main_quit();
        }),
        view.get());

    gtk_widget_show_all(win);
    handler->reconnect();
    gtk_main();
    handler->disconnect();
}

bool smoke_test_gtk_windows() {
    if (!ensure_gtk_init()) {
        return false;
    }
    auto pump = []() {
        for (int i = 0; i < 30 && gtk_events_pending(); ++i) {
            gtk_main_iteration_do(FALSE);
        }
    };

    // 1. Главное окно
    {
        MainWindowCtx ctx;
        ctx.ui = std::make_unique<UI>(std::make_shared<ChildsState>(), false);
        GtkWidget* win = build_main_window_widget(&ctx);
        gtk_widget_show_all(win);
        pump();
        gtk_widget_destroy(win);
        pump();
    }

    // 2. Менеджер подключений
    {
        auto cm = ConnectionManager::create();
        auto view = std::make_shared<GtkCmView>(cm);
        cm->set_view(view);
        GtkWidget* win = view->build_window();
        gtk_widget_show_all(win);
        view->add_connection(1, false, "", "123456789", "alice", false, true, true, true);
        pump();
        view->new_message(1, "hello from peer");
        pump();
        view->remove_connection(1);
        pump();
        view->detach();
        gtk_widget_destroy(win);
        pump();
    }

    // 3. Окно удалённого сеанса + Cairo-кадр + курсор
    {
        auto handler = RemoteHandler::create("--connect", "123456789");
        auto view = std::make_shared<GtkRemoteView>(handler);
        handler->set_view(view);
        GtkWidget* win = view->build_window();
        gtk_widget_show_all(win);
        pump();

        std::vector<uint8_t> frame(64 * 64 * 4, 0x80);
        view->render_frame(frame.data(), 64, 64);
        CursorImage cur;
        cur.id = 42;
        cur.width = 16;
        cur.height = 16;
        cur.hotx = 2;
        cur.hoty = 2;
        cur.rgba.assign(16 * 16 * 4, 0xFF);
        view->set_cursor_data(cur);
        pump();

        view->detach();
        gtk_widget_destroy(win);
        pump();
    }
    return true;
}

}  // namespace rustdesk::ui::gtk_frontend

#else

#include <iostream>

namespace rustdesk::ui::gtk_frontend {

std::string gdk_keyval_to_vk(uint32_t) { return ""; }
void run_main_window(ChildsPtr) { std::cerr << "GTK3 frontend requires Linux\n"; }
void run_install_window(ChildsPtr) {}
void run_cm_window() {}
void run_remote_window(const std::string&, const std::string&, const std::vector<std::string>&) {}
bool smoke_test_gtk_windows() { return false; }

}  // namespace rustdesk::ui::gtk_frontend

#endif
