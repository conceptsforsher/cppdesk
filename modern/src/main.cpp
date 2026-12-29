// SPDX-License-Identifier: AGPL-3.0-only
// main.cpp — Entry point for cppdesk_modern (modern RustDesk v1.5.5 C++20 binary).
#include <rustdesk/core_main.hpp>

#ifdef CPPDESK_HAS_GTK3_UI
#include <rustdesk/ui/gtk_app.hpp>
#endif

int main(int argc, char** argv) {
#ifdef CPPDESK_HAS_GTK3_UI
    rustdesk::register_gui_launcher(
        [](const rustdesk::CliArgs& args) { return rustdesk::ui::gtk::run_desktop_app(args); });
#endif
    return rustdesk::run_cli_main(argc, argv);
}
