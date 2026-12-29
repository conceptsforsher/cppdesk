// SPDX-License-Identifier: AGPL-3.0-only
// systray.hpp — C++20 port of libs/systray-rs/src/lib.rs and api/{linux,win32,cocoa}.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace systray {

enum class ErrorKind {
    OsError,
    NotImplementedError,
    UnknownError,
    CallbackError,
};

class Error : public std::runtime_error {
public:
    Error(ErrorKind kind, const std::string& msg) : std::runtime_error(msg), kind_(kind) {}
    ErrorKind kind() const noexcept { return kind_; }

private:
    ErrorKind kind_;
};

struct SystrayEvent {
    uint32_t menu_index = 0;
};

// Thread-safe queue of events from the OS tray thread (mpsc::channel<SystrayEvent> parity).
class EventQueue {
public:
    void push(SystrayEvent ev);
    void close();
    std::optional<SystrayEvent> pop_timeout(std::chrono::milliseconds timeout);
    std::optional<SystrayEvent> pop();
    bool is_closed() const;

private:
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<SystrayEvent> queue_;
    bool closed_ = false;
};

// Platform tray window (api::Window parity).
class PlatformWindow {
public:
    static std::unique_ptr<PlatformWindow> create(std::shared_ptr<EventQueue> queue);

    virtual ~PlatformWindow() = default;
    virtual void add_menu_entry(uint32_t item_idx, const std::string& item_name) = 0;
    virtual void remove_menu_entry(uint32_t item_idx) = 0;
    virtual void add_menu_separator(uint32_t item_idx) = 0;
    virtual void set_icon_from_file(const std::string& file) = 0;
    virtual void set_icon_from_resource(const std::string& resource) = 0;
    virtual void set_icon_from_buffer(const uint8_t* buffer, size_t len, uint32_t width,
                                      uint32_t height) = 0;
    virtual void set_tooltip(const std::string& tooltip) = 0;
    virtual void shutdown() = 0;
    virtual void quit() = 0;
};

class Application {
public:
    using Callback = std::function<void(Application&)>;

    static Application create();

    ~Application();
    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;
    Application(Application&&) noexcept = default;
    Application& operator=(Application&&) noexcept = default;

    void set_timer(std::chrono::milliseconds interval, Callback callback);
    uint32_t add_menu_item(const std::string& item_name, Callback callback);
    void remove_menu_item(uint32_t pos);
    uint32_t add_menu_separator();
    void set_icon_from_file(const std::string& file);
    void set_icon_from_resource(const std::string& resource);
    void set_icon_from_buffer(const uint8_t* buffer, size_t len, uint32_t width, uint32_t height);
    void set_tooltip(const std::string& tooltip);
    void shutdown();
    void quit();
    void wait_for_message();

    // Inject a menu item click (for automated testing of dispatch).
    void post_menu_event(uint32_t menu_index);

private:
    Application(std::unique_ptr<PlatformWindow> window, std::shared_ptr<EventQueue> queue);

    std::unique_ptr<PlatformWindow> window_;
    std::shared_ptr<EventQueue> queue_;
    uint32_t menu_idx_ = 0;
    std::unordered_map<uint32_t, Callback> callbacks_;
    std::optional<std::pair<std::chrono::milliseconds, Callback>> timer_;
    bool quit_requested_ = false;
};

}  // namespace systray
