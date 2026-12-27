// macos.cpp — перевод src/ui/macos.rs (строка меню macOS и делегат NSApplication).
#include <rustdesk/ui.hpp>

#if defined(__APPLE__)
#include <rustdesk/common.hpp>

#include <functional>
#include <mutex>

namespace rustdesk::ui {
namespace {

std::mutex& macos_cb_mutex() {
    static std::mutex m;
    return m;
}

std::function<void()>& macos_awake_cb() {
    static std::function<void()> cb;
    return cb;
}

}  // namespace

void macos_make_menubar() {
    // На macOS меню приложения инициализируется нативным AppKit-делегатом.
}

}  // namespace rustdesk::ui
#endif
