// clipboard.hpp — системный буфер обмена (copypasta::ClipboardContext parity, step 20).
//
// На Linux использует протокол ICCCM X11 CLIPBOARD (Xlib + фоновый поток-владелец
// выделения с поддержкой TARGETS/UTF8_STRING/STRING/INCR). На Windows — Win32
// Clipboard (CF_UNICODETEXT), на macOS — pbcopy/pbpaste.
#pragma once

#include <memory>
#include <mutex>
#include <string>

namespace rustdesk {

// Общее состояние последнего содержимого буфера (Arc<Mutex<String>> parity).
struct ClipboardState {
    std::mutex mutex;
    std::string content;
};

class ClipboardContext {
public:
    // Создаёт контекст доступа к системному буферу обмена; бросает std::runtime_error,
    // если графический дисплей недоступен (например, нет DISPLAY на Linux).
    static ClipboardContext create();

    ~ClipboardContext();
    ClipboardContext(const ClipboardContext&) = delete;
    ClipboardContext& operator=(const ClipboardContext&) = delete;
    ClipboardContext(ClipboardContext&& other) noexcept;
    ClipboardContext& operator=(ClipboardContext&& other) noexcept;

    std::string get_contents();
    void set_contents(const std::string& text);

    // Останавливает фоновый X11-поток владельца буфера (полезно в тестах до остановки Xvfb).
    static void shutdown_owner();

private:
    struct Impl;
    explicit ClipboardContext(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

}  // namespace rustdesk
