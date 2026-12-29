// clipboard.hpp — system clipboard (copypasta::ClipboardContext parity, step 20).
//
// On Linux, uses the ICCCM X11 CLIPBOARD protocol (Xlib + a background selection owner
// thread supporting TARGETS/UTF8_STRING/STRING/INCR). On Windows — Win32
// Clipboard (CF_UNICODETEXT), on macOS — pbcopy/pbpaste.
#pragma once

#include <memory>
#include <mutex>
#include <string>

namespace rustdesk {

// Shared state of the last clipboard content (Arc<Mutex<String>> parity).
struct ClipboardState {
    std::mutex mutex;
    std::string content;
};

class ClipboardContext {
public:
    // Creates a system clipboard access context; throws std::runtime_error
    // if no graphical display is available (e.g., no DISPLAY on Linux).
    static ClipboardContext create();

    ~ClipboardContext();
    ClipboardContext(const ClipboardContext&) = delete;
    ClipboardContext& operator=(const ClipboardContext&) = delete;
    ClipboardContext(ClipboardContext&& other) noexcept;
    ClipboardContext& operator=(ClipboardContext&& other) noexcept;

    std::string get_contents();
    void set_contents(const std::string& text);

    // Stops the background X11 clipboard owner thread (useful in tests before stopping Xvfb).
    static void shutdown_owner();

private:
    struct Impl;
    explicit ClipboardContext(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

}  // namespace rustdesk
