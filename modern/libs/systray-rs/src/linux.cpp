// SPDX-License-Identifier: AGPL-3.0-only
// linux.cpp — GTK3 implementation of the system tray (libs/systray-rs/src/api/linux/mod.rs).
#include <systray/systray.hpp>

#include <gtk/gtk.h>

#include <condition_variable>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"

namespace systray {
namespace {

struct GtkStash {
    GtkStatusIcon* icon = nullptr;
    GtkWidget* menu = nullptr;
    std::unordered_map<uint32_t, GtkWidget*> items;
    std::shared_ptr<EventQueue> queue;
};

GtkStash*& current_stash() {
    static GtkStash* s = nullptr;
    return s;
}

struct IdleTask {
    std::function<void(GtkStash*)> fn;
};

gboolean run_idle_task(gpointer user_data) {
    std::unique_ptr<IdleTask> task(static_cast<IdleTask*>(user_data));
    if (auto* st = current_stash()) {
        task->fn(st);
    }
    return G_SOURCE_REMOVE;
}

void post_to_gtk(std::function<void(GtkStash*)> fn) {
    auto* task = new IdleTask{std::move(fn)};
    g_idle_add(run_idle_task, task);
}

struct MenuItemActivation {
    uint32_t idx;
    std::weak_ptr<EventQueue> queue;
};

void on_menu_item_activate(GtkMenuItem* /*item*/, gpointer user_data) {
    auto* act = static_cast<MenuItemActivation*>(user_data);
    if (auto q = act->queue.lock()) {
        q->push(SystrayEvent{act->idx});
    }
}

void on_menu_item_destroy(gpointer data, GClosure* /*closure*/) {
    delete static_cast<MenuItemActivation*>(data);
}

void on_status_icon_popup(GtkStatusIcon* /*icon*/, guint /*button*/, guint /*activate_time*/,
                          gpointer user_data) {
    auto* st = static_cast<GtkStash*>(user_data);
    if (st && st->menu) {
        gtk_menu_popup_at_pointer(GTK_MENU(st->menu), nullptr);
    }
}

class LinuxWindow : public PlatformWindow {
public:
    explicit LinuxWindow(std::shared_ptr<EventQueue> queue) : queue_(std::move(queue)) {
        std::mutex mu;
        std::condition_variable cv;
        bool ready = false;
        std::string init_err;

        gtk_thread_ = std::thread([this, &mu, &cv, &ready, &init_err]() {
            const char* disp = std::getenv("DISPLAY");
            if (!disp || disp[0] == '\0' || !gtk_init_check(nullptr, nullptr)) {
                {
                    std::lock_guard<std::mutex> lock(mu);
                    init_err = "Gtk init error!";
                    ready = true;
                }
                cv.notify_one();
                return;
            }

            auto stash = std::make_unique<GtkStash>();
            stash->queue = queue_;
            stash->menu = gtk_menu_new();
            stash->icon = gtk_status_icon_new();
            gtk_status_icon_set_visible(stash->icon, TRUE);
            g_signal_connect(stash->icon, "popup-menu", G_CALLBACK(on_status_icon_popup),
                             stash.get());
            current_stash() = stash.get();

            {
                std::lock_guard<std::mutex> lock(mu);
                ready = true;
            }
            cv.notify_one();

            if (!quit_flag_.load()) {
                gtk_main();
            }

            current_stash() = nullptr;
            if (stash->icon) {
                gtk_status_icon_set_visible(stash->icon, FALSE);
                g_object_unref(stash->icon);
                stash->icon = nullptr;
            }
            if (stash->menu) {
                gtk_widget_destroy(stash->menu);
                stash->menu = nullptr;
            }
        });

        {
            std::unique_lock<std::mutex> lock(mu);
            cv.wait(lock, [&]() { return ready; });
        }
        if (!init_err.empty()) {
            if (gtk_thread_.joinable()) {
                gtk_thread_.join();
            }
            throw Error(ErrorKind::OsError, init_err);
        }
    }

    ~LinuxWindow() override { shutdown(); }

    void add_menu_entry(uint32_t item_idx, const std::string& item_name) override {
        post_to_gtk([item_idx, item_name](GtkStash* st) {
            auto it = st->items.find(item_idx);
            if (it != st->items.end()) {
                gtk_menu_item_set_label(GTK_MENU_ITEM(it->second), item_name.c_str());
                gtk_widget_show_all(st->menu);
                return;
            }
            GtkWidget* item = gtk_menu_item_new_with_label(item_name.c_str());
            auto* act = new MenuItemActivation{item_idx, st->queue};
            g_signal_connect_data(item, "activate", G_CALLBACK(on_menu_item_activate), act,
                                  on_menu_item_destroy, static_cast<GConnectFlags>(0));
            gtk_menu_shell_append(GTK_MENU_SHELL(st->menu), item);
            st->items[item_idx] = item;
            gtk_widget_show_all(st->menu);
        });
    }

    void remove_menu_entry(uint32_t item_idx) override {
        post_to_gtk([item_idx](GtkStash* st) {
            auto it = st->items.find(item_idx);
            if (it != st->items.end()) {
                gtk_container_remove(GTK_CONTAINER(st->menu), it->second);
                st->items.erase(it);
                gtk_widget_show_all(st->menu);
            }
        });
    }

    void add_menu_separator(uint32_t item_idx) override {
        post_to_gtk([item_idx](GtkStash* st) {
            GtkWidget* sep = gtk_separator_menu_item_new();
            gtk_menu_shell_append(GTK_MENU_SHELL(st->menu), sep);
            st->items[item_idx] = sep;
            gtk_widget_show_all(st->menu);
        });
    }

    void set_icon_from_file(const std::string& file) override {
        post_to_gtk([file](GtkStash* st) {
            if (st->icon) {
                gtk_status_icon_set_from_file(st->icon, file.c_str());
            }
        });
    }

    void set_icon_from_resource(const std::string& /*resource*/) override {
        throw Error(ErrorKind::NotImplementedError, "set_icon_from_resource not supported on Linux");
    }

    void set_icon_from_buffer(const uint8_t* buffer, size_t len, uint32_t /*width*/,
                              uint32_t /*height*/) override {
        std::vector<uint8_t> data(buffer, buffer + len);
        post_to_gtk([data = std::move(data)](GtkStash* st) {
            if (!st->icon || data.empty()) return;
            GdkPixbufLoader* loader = gdk_pixbuf_loader_new();
            if (gdk_pixbuf_loader_write(loader, data.data(), data.size(), nullptr)) {
                gdk_pixbuf_loader_close(loader, nullptr);
                if (GdkPixbuf* pb = gdk_pixbuf_loader_get_pixbuf(loader)) {
                    gtk_status_icon_set_from_pixbuf(st->icon, pb);
                }
            }
            g_object_unref(loader);
        });
    }

    void set_tooltip(const std::string& tooltip) override {
        post_to_gtk([tooltip](GtkStash* st) {
            if (st->icon) {
                gtk_status_icon_set_tooltip_text(st->icon, tooltip.c_str());
            }
        });
    }

    void shutdown() override {
        if (!stopped_.exchange(true)) {
            quit();
            if (gtk_thread_.joinable()) {
                gtk_thread_.join();
            }
        }
    }

    void quit() override {
        quit_flag_.store(true);
        g_idle_add(
            [](gpointer) -> gboolean {
                if (gtk_main_level() > 0) {
                    gtk_main_quit();
                }
                return G_SOURCE_REMOVE;
            },
            nullptr);
    }

private:
    std::shared_ptr<EventQueue> queue_;
    std::thread gtk_thread_;
    std::atomic<bool> stopped_{false};
    std::atomic<bool> quit_flag_{false};
};

}  // namespace

std::unique_ptr<PlatformWindow> PlatformWindow::create(std::shared_ptr<EventQueue> queue) {
    return std::make_unique<LinuxWindow>(std::move(queue));
}

}  // namespace systray

#pragma GCC diagnostic pop
