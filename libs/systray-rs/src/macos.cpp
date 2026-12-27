// macos.cpp — заглушка macOS для libs/systray-rs (1:1 с api/cocoa/mod.rs).
#include <systray/systray.hpp>

#if defined(__APPLE__)
namespace systray {

std::unique_ptr<PlatformWindow> PlatformWindow::create(std::shared_ptr<EventQueue>) {
    throw Error(ErrorKind::NotImplementedError, "systray is not implemented on macOS");
}

}  // namespace systray
#endif
