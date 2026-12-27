// main.cpp — cppdesk step 20 (часть 17 upstream d1013487 "source code").
//
// Добавлены системный буфер обмена ClipboardContext (X11 ICCCM / Win32 / macOS),
// функции check_clipboard/update_clipboard и полный цикл clipboard_service.

#include <cppdesk/version.hpp>

#include <iostream>

int main() {
    std::cout << "cppdesk " << cppdesk::kVersion
              << " step 20 (d1013487 part 17): + X11 clipboard + clipboard_service — platform/ui pending.\n";
    return 0;
}
