// SPDX-License-Identifier: AGPL-3.0-only
// uinput.hpp — Linux /dev/uinput virtual keyboard & pointer driver (modern libs/enigo & src/server/uinput.rs).
#pragma once

#include <enigo/enigo.hpp>

#include <cstdint>
#include <optional>
#include <string>

namespace enigo {

// Maps enigo::Key to Linux input-event-codes KEY_* value (0 if unmapped).
uint16_t key_to_linux_evdev(const Key& key);
// Maps enigo::MouseButton to Linux BTN_LEFT/BTN_RIGHT/BTN_MIDDLE/BTN_SIDE/BTN_EXTRA.
uint16_t mouse_button_to_linux_evdev(MouseButton btn);

class UinputDevice {
public:
    UinputDevice() = default;
    ~UinputDevice();
    UinputDevice(const UinputDevice&) = delete;
    UinputDevice& operator=(const UinputDevice&) = delete;
    UinputDevice(UinputDevice&& other) noexcept;
    UinputDevice& operator=(UinputDevice&& other) noexcept;

    // Creates a virtual keyboard + relative/absolute pointer device via /dev/uinput.
    // Throws std::system_error if /dev/uinput cannot be opened/configured.
    static UinputDevice create_keyboard_and_mouse(const std::string& name = "RustDesk Virtual Input",
                                                  int32_t abs_max_x = 65535,
                                                  int32_t abs_max_y = 65535);

    bool is_open() const { return fd_ >= 0; }
    void emit(uint16_t type, uint16_t code, int32_t value);
    void syn();

    void key_down(uint16_t evdev_code);
    void key_up(uint16_t evdev_code);
    void key_click(uint16_t evdev_code);
    void mouse_move_relative(int32_t dx, int32_t dy);
    void mouse_move_absolute(int32_t x, int32_t y);
    void mouse_button(MouseButton btn, bool down);
    void mouse_scroll_y(int32_t delta);
    void mouse_scroll_x(int32_t delta);

    void close();

private:
    explicit UinputDevice(int fd) : fd_(fd) {}
    int fd_ = -1;
};

}  // namespace enigo
