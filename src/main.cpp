// main.cpp — cppdesk step 17 (часть 14 upstream d1013487 "source code").
//
// Добавлены libs/scrap (захват экрана X11/DXGI/Quartz, libvpx VP8/VP9,
// конвертация YUV/BGRA), полный цикл video_service и client::VideoHandler.

#include <cppdesk/version.hpp>

#include <iostream>

int main() {
    std::cout << "cppdesk " << cppdesk::kVersion
              << " step 17 (d1013487 part 14): + scrap + VP9 video — input/audio/ui pending.\n";
    return 0;
}
