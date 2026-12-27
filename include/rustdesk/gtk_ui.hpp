// gtk_ui.hpp — нативный графический интерфейс GTK3 + Cairo (замена Sciter, step 22).
#pragma once

#include <rustdesk/ui.hpp>
#include <rustdesk/ui_cm.hpp>
#include <rustdesk/ui_remote.hpp>

#include <string>
#include <vector>

namespace rustdesk::ui::gtk_frontend {

// Главные окна приложения (index / install / cm / remote).
void run_main_window(ChildsPtr childs);
void run_install_window(ChildsPtr childs);
void run_cm_window();
void run_remote_window(const std::string& cmd, const std::string& id,
                       const std::vector<std::string>& args);

// Преобразование GDK keyval в имя клавиши из client::KEY_MAP ("VK_*").
std::string gdk_keyval_to_vk(uint32_t keyval);

// Smoke-тест создания и рендеринга GTK3-окон под Xvfb (используется в test_ui).
bool smoke_test_gtk_windows();

}  // namespace rustdesk::ui::gtk_frontend
