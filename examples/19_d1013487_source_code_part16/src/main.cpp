// main.cpp — cppdesk step 19 (часть 16 upstream d1013487 "source code").
//
// Добавлены libs/magnum-opus (libopus), libs/pulsectl (libpulse/libpulse-simple),
// ресемплер common::resample_channels, полный audio_service и client::AudioHandler.

#include <cppdesk/version.hpp>

#include <iostream>

int main() {
    std::cout << "cppdesk " << cppdesk::kVersion
              << " step 19 (d1013487 part 16): + magnum-opus + pulsectl + audio — clipboard/ui pending.\n";
    return 0;
}
