// main.cpp — cppdesk step 21 (часть 18 upstream d1013487 "source code").
//
// Завершён платформенный слой (Linux start_os_service/get_cm/get_display/Wayland,
// Windows/macOS модули, Windows named-pipe IPC, MAC auto-ID) и библиотека libs/systray-rs.

#include <cppdesk/version.hpp>

#include <iostream>

int main() {
    std::cout << "cppdesk " << cppdesk::kVersion
              << " step 21 (d1013487 part 18): + platform + systray + win IPC — ui/entry pending.\n";
    return 0;
}
