// gtk_ui.hpp — native GTK3 + Cairo graphical interface (Sciter replacement, step 22).
#pragma once

#include <rustdesk/ui.hpp>
#include <rustdesk/ui_cm.hpp>
#include <rustdesk/ui_remote.hpp>

#include <string>
#include <vector>

namespace rustdesk::ui::gtk_frontend {

// Main application windows (index / install / cm / remote).
void run_main_window(ChildsPtr childs);
void run_install_window(ChildsPtr childs);
void run_cm_window();
void run_remote_window(const std::string& cmd, const std::string& id,
                       const std::vector<std::string>& args);

// Convert a GDK keyval to a key name from client::KEY_MAP ("VK_*").
std::string gdk_keyval_to_vk(uint32_t keyval);

// Smoke test for creating and rendering GTK3 windows under Xvfb (used in test_ui).
bool smoke_test_gtk_windows();

}  // namespace rustdesk::ui::gtk_frontend
