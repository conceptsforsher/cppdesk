// main.cpp — cppdesk step 18 (часть 15 upstream d1013487 "source code").
//
// Добавлены libs/enigo (libxdo/SendInput/CoreGraphics + DSL), захват курсора
// X11/XFixes и полные циклы input_service (new_pos/new_cursor/handle_*).

#include <cppdesk/version.hpp>

#include <iostream>

int main() {
    std::cout << "cppdesk " << cppdesk::kVersion
              << " step 18 (d1013487 part 15): + enigo + XFixes cursor — audio/clipboard/ui pending.\n";
    return 0;
}
