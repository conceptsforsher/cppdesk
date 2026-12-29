// SPDX-License-Identifier: AGPL-3.0-only
// uinput_and_rdp_input.hpp — C++20 translation of modern src/server/uinput.rs
// and src/server/rdp_input.rs (rustdesk@8cf2266, v1.5.5).
//
// Linux kernel /dev/uinput virtual keyboard/mouse/touch device controller,
// full ControlKey/ASCII -> Linux KEY_* evdev mapping, RDP virtual-key &
// scancode input translation, and relative-mouse motion delta accumulator.
#pragma once

#include <message.pb.h>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace rustdesk::server {

struct LinuxKeyMapping {
    uint16_t keycode = 0;  // Linux input-event-codes.h KEY_*
    bool need_shift = false;
};

// Maps RustDesk protobuf ControlKey to Linux kernel evdev KEY_* code.
std::optional<uint16_t> control_key_to_linux_evdev(hbb::ControlKey key);

// Maps printable ASCII character ('a'-'z', 'A'-'Z', '0'-'9', punctuation) to (KEY_*, shift).
std::optional<LinuxKeyMapping> ascii_to_linux_evdev(uint32_t ch);

// Linux /dev/uinput virtual HID controller (falls back cleanly to dry-run event log
// when /dev/uinput is unavailable in unprivileged containers).
class UinputController {
public:
    struct RecordedEvent {
        uint16_t type = 0;
        uint16_t code = 0;
        int32_t value = 0;
    };

    UinputController() = default;
    ~UinputController();

    UinputController(const UinputController&) = delete;
    UinputController& operator=(const UinputController&) = delete;

    // Opens /dev/uinput and registers virtual keyboard + relative/absolute pointer.
    bool open_device(int32_t abs_width = 1920, int32_t abs_height = 1080);
    void enable_dry_run(bool dry_run);
    void close_device();

    bool is_open() const { return fd_ >= 0; }
    bool is_dry_run() const { return dry_run_; }

    bool emit_key(uint16_t evdev_code, bool down);
    bool emit_mouse_rel(int32_t dx, int32_t dy);
    bool emit_mouse_abs(int32_t x, int32_t y);
    bool emit_mouse_button(int32_t button_mask, bool down);
    bool emit_wheel(int32_t dx, int32_t dy);

    std::vector<RecordedEvent> dry_run_events() const { return recorded_; }
    void clear_dry_run_events() { recorded_.clear(); }

private:
    bool write_event(uint16_t type, uint16_t code, int32_t value);
    bool sync();

    int fd_ = -1;
    bool dry_run_ = false;
    std::vector<RecordedEvent> recorded_;
};

// RDP Virtual-Key & PC/AT Set-1 Scancode translator (src/server/rdp_input.rs parity).
struct RdpKeyEvent {
    uint16_t scancode = 0;
    bool extended = false;  // E0 prefix (arrows, Insert, Delete, RCtrl, RAlt, etc.)
    bool down = true;
};

struct RdpMouseEvent {
    uint16_t flags = 0;  // PTR_FLAGS_*
    uint16_t x = 0;
    uint16_t y = 0;
};

inline constexpr uint16_t kPtrFlagsMove = 0x0800;
inline constexpr uint16_t kPtrFlagsDown = 0x8000;
inline constexpr uint16_t kPtrFlagsButton1 = 0x1000;  // Left
inline constexpr uint16_t kPtrFlagsButton2 = 0x2000;  // Right
inline constexpr uint16_t kPtrFlagsButton3 = 0x4000;  // Middle
inline constexpr uint16_t kPtrFlagsWheel = 0x0200;
inline constexpr uint16_t kPtrFlagsWheelNegative = 0x0100;

class RdpInputMapper {
public:
    static std::optional<RdpKeyEvent> map_control_key(hbb::ControlKey key, bool down);
    static std::optional<RdpKeyEvent> map_ascii_key(uint32_t ch, bool down);
    static RdpMouseEvent map_mouse_event(const hbb::MouseEvent& ev);
};

// Sub-pixel relative mouse motion accumulator with sensitivity scaling.
class RelativeMouseAccumulator {
public:
    explicit RelativeMouseAccumulator(double sensitivity = 1.0);

    void set_sensitivity(double s);
    std::pair<int32_t, int32_t> accumulate(double dx, double dy);
    void reset();

private:
    double sensitivity_ = 1.0;
    double rem_x_ = 0.0;
    double rem_y_ = 0.0;
};

}  // namespace rustdesk::server
