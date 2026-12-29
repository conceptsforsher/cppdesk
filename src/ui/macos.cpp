// macos.cpp — translation of src/ui/macos.rs (macOS menu bar and NSApplication delegate).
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
    // On macOS, the application menu is initialized by the native AppKit delegate.
}

}  // namespace rustdesk::ui
#endif
