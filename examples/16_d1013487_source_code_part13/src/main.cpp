// main.cpp — cppdesk step 16 (часть 13 upstream d1013487 "source code").
//
// Добавлены src/port_forward.cpp и src/cli.cpp; полный argv-диспетчер
// (--server, --service, --cm, --connect, ...) появится на финальном шаге UI.

#include <cppdesk/version.hpp>

#include <iostream>

int main() {
    std::cout << "cppdesk " << cppdesk::kVersion
              << " step 16 (d1013487 part 13): + port_forward + cli — media/ui pending.\n";
    return 0;
}
