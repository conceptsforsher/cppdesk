// SPDX-License-Identifier: AGPL-3.0-only
// privacy_mode.hpp — C++20 translation of modern src/privacy_mode/
// (rustdesk@8cf2266, v1.5.5): Linux X11/XRandR/DPMS/D-Bus Wayland, macOS,
// and Windows virtual-display/magnifier privacy mode controller & RAII guards.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::privacy_mode {

inline constexpr char kImplX11RandR[] = "x11_randr_dpms";
inline constexpr char kImplWaylandDbus[] = "wayland_dbus";
inline constexpr char kImplWinMag[] = "win_mag";
inline constexpr char kImplWinVirtualDisplay[] = "win_virtual_display";
inline constexpr char kImplMacOs[] = "macos_display";
inline constexpr char kImplInMemory[] = "in_memory_test";

enum class PrivacyModeState {
    Off,
    OnByMe,
    OnByOther,
};

struct PrivacyModeStatus {
    bool supported = false;
    bool active = false;
    int32_t owner_conn_id = 0;
    std::string active_impl;
    std::string last_error;
};

// Platform backend interface for turning physical displays dark & blocking local input.
class PrivacyBackend {
public:
    virtual ~PrivacyBackend() = default;
    virtual std::string impl_key() const = 0;
    virtual bool is_supported() const = 0;
    virtual bool turn_on(int32_t conn_id, std::string& err_out) = 0;
    virtual bool turn_off(int32_t conn_id, std::string& err_out) = 0;
    virtual bool is_on() const = 0;
    virtual bool block_local_input(bool block) = 0;
};

// Linux X11 XRandR brightness/gamma + DPMS blackout backend (real X11/XRandR API).
class LinuxX11PrivacyBackend : public PrivacyBackend {
public:
    explicit LinuxX11PrivacyBackend(std::string display_name = {});
    ~LinuxX11PrivacyBackend() override;

    std::string impl_key() const override { return kImplX11RandR; }
    bool is_supported() const override;
    bool turn_on(int32_t conn_id, std::string& err_out) override;
    bool turn_off(int32_t conn_id, std::string& err_out) override;
    bool is_on() const override { return active_; }
    bool block_local_input(bool block) override;

private:
    struct SavedOutput {
        uint64_t crtc = 0;
        std::vector<uint16_t> red;
        std::vector<uint16_t> green;
        std::vector<uint16_t> blue;
    };
    std::string display_name_;
    bool active_ = false;
    bool input_blocked_ = false;
    std::vector<SavedOutput> saved_gammas_;
};

// Stateful in-memory backend for deterministic unit tests and fallback.
class InMemoryPrivacyBackend : public PrivacyBackend {
public:
    explicit InMemoryPrivacyBackend(bool supported = true) : supported_(supported) {}
    std::string impl_key() const override { return kImplInMemory; }
    bool is_supported() const override { return supported_; }
    bool turn_on(int32_t conn_id, std::string& err_out) override;
    bool turn_off(int32_t conn_id, std::string& err_out) override;
    bool is_on() const override { return active_; }
    bool block_local_input(bool block) override {
        input_blocked_ = block;
        return true;
    }

    bool input_blocked() const { return input_blocked_; }
    int32_t owner_conn_id() const { return owner_conn_id_; }

private:
    bool supported_ = true;
    bool active_ = false;
    bool input_blocked_ = false;
    int32_t owner_conn_id_ = 0;
};

// Central coordinator enforcing single-connection ownership, exclusive control,
// peer disconnect cleanup, and emergency Ctrl+Alt+Del / local unlock exit.
class PrivacyModeManager {
public:
    static PrivacyModeManager& instance();

    explicit PrivacyModeManager(std::shared_ptr<PrivacyBackend> backend = nullptr);
    ~PrivacyModeManager();

    void set_backend(std::shared_ptr<PrivacyBackend> backend);
    std::vector<std::string> supported_impls() const;

    PrivacyModeState state_for(int32_t conn_id) const;
    PrivacyModeStatus status() const;

    // Turns privacy mode on for `conn_id`. Fails if another connection owns it.
    bool turn_on(int32_t conn_id, const std::string& impl_key, std::string& err_out);

    // Turns privacy mode off if `conn_id` owns it (or `force` = true for local emergency exit).
    bool turn_off(int32_t conn_id, bool force = false);

    // Called when a remote connection closes; automatically restores display if it was the owner.
    void on_connection_closed(int32_t conn_id);

    // Local user escape (e.g., Ctrl+Alt+Del or physical hotkey): forces privacy mode off.
    void emergency_restore_all();

    void set_state_callback(std::function<void(const PrivacyModeStatus&)> cb);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// RAII guard ensuring privacy mode turns off if a session scope exits unexpectedly.
class ScopedPrivacyMode {
public:
    ScopedPrivacyMode(PrivacyModeManager& mgr, int32_t conn_id);
    ~ScopedPrivacyMode();

    ScopedPrivacyMode(const ScopedPrivacyMode&) = delete;
    ScopedPrivacyMode& operator=(const ScopedPrivacyMode&) = delete;

    bool enable(const std::string& impl_key, std::string& err_out);
    void disable();
    bool active() const { return enabled_; }

private:
    PrivacyModeManager& mgr_;
    int32_t conn_id_ = 0;
    bool enabled_ = false;
};

}  // namespace rustdesk::privacy_mode
