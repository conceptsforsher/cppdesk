// SPDX-License-Identifier: AGPL-3.0-only
// enigo.hpp — port of libs/enigo/src/{lib,dsl,linux,win,macos}.rs
// (step 18, part 15 of d1013487).
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace enigo {

enum class MouseButton {
    Left,
    Middle,
    Right,
    ScrollUp,
    ScrollDown,
    ScrollLeft,
    ScrollRight,
    Back,
    Forward,
};

enum class KeyKind {
    Alt,
    Backspace,
    CapsLock,
    Command,
    Control,
    Delete,
    DownArrow,
    End,
    Escape,
    F1,
    F10,
    F11,
    F12,
    F2,
    F3,
    F4,
    F5,
    F6,
    F7,
    F8,
    F9,
    Home,
    LeftArrow,
    Meta,
    Option,
    PageDown,
    PageUp,
    Return,
    RightArrow,
    Shift,
    Space,
    Super,
    Tab,
    UpArrow,
    Windows,
    Numpad0,
    Numpad1,
    Numpad2,
    Numpad3,
    Numpad4,
    Numpad5,
    Numpad6,
    Numpad7,
    Numpad8,
    Numpad9,
    Cancel,
    Clear,
    Menu,
    Pause,
    Kana,
    Hangul,
    Junja,
    Final,
    Hanja,
    Kanji,
    Convert,
    Select,
    Print,
    Execute,
    Snapshot,
    Insert,
    Help,
    Sleep,
    Separator,
    VolumeUp,
    VolumeDown,
    Mute,
    Scroll,
    NumLock,
    RWin,
    RAlt,
    RControl,
    RShift,
    MediaNextTrack,
    MediaPrevTrack,
    MediaStop,
    MediaPlayPause,
    Apps,
    Multiply,
    Add,
    Subtract,
    Decimal,
    Divide,
    Equals,
    NumpadEnter,
    Layout,  // payload = Unicode code point (char)
    Raw,     // payload = raw keycode (u16)
};

struct Key {
    KeyKind kind = KeyKind::Space;
    uint32_t payload = 0;

    constexpr Key() = default;
    constexpr Key(KeyKind k, uint32_t p = 0) : kind(k), payload(p) {}

    static constexpr Key layout(uint32_t c) { return Key{KeyKind::Layout, c}; }
    static constexpr Key raw(uint16_t k) { return Key{KeyKind::Raw, k}; }

    bool operator==(const Key& o) const { return kind == o.kind && payload == o.payload; }
    bool operator!=(const Key& o) const { return !(*this == o); }
};

// Mouse and keyboard input interface (MouseControllable + KeyboardControllable).
class Enigo {
public:
    Enigo();
    ~Enigo();

    Enigo(const Enigo&) = delete;
    Enigo& operator=(const Enigo&) = delete;
    Enigo(Enigo&& other) noexcept;
    Enigo& operator=(Enigo&& other) noexcept;

    uint64_t delay() const { return delay_; }
    void set_delay(uint64_t delay_us) { delay_ = delay_us; }

    // Reconnect to the display if DISPLAY was not set during creation.
    bool ensure_connected();
    bool is_connected() const;

    // MouseControllable
    void mouse_move_to(int32_t x, int32_t y);
    void mouse_move_relative(int32_t x, int32_t y);
    void mouse_down(MouseButton button);
    void mouse_up(MouseButton button);
    void mouse_click(MouseButton button);
    void mouse_scroll_x(int32_t length);
    void mouse_scroll_y(int32_t length);

    // KeyboardControllable
    bool get_key_state(Key key);
    void key_sequence(const std::string& sequence);
    void key_down(Key key);
    void key_up(Key key);
    void key_click(Key key);
    void key_sequence_parse(const std::string& sequence);

    // macOS compatibility (modifier flags for CGEvent).
    void reset_flag();
    void add_flag(Key key);

private:
    const void* handle_ = nullptr;  // xdo_t* on Linux
    uint64_t delay_ = 12000;        // DEFAULT_DELAY (microseconds, Linux)
    uint64_t flags_ = 0;            // CGEventFlags (macOS)
};

// --- DSL parser (libs/enigo/src/dsl.rs) ----------------------------------------

namespace dsl {

enum class ParseErrorKind {
    UnknownTag,
    UnexpectedOpen,
    UnmatchedOpen,
    UnmatchedClose,
};

struct ParseError : public std::runtime_error {
    ParseErrorKind kind;
    std::string tag;

    ParseError(ParseErrorKind k, std::string t = "");
    bool operator==(const ParseError& o) const { return kind == o.kind && tag == o.tag; }
};

enum class TokenKind {
    Sequence,
    Unicode,
    KeyUp,
    KeyDown,
};

struct Token {
    TokenKind kind;
    std::string text;
    Key key;

    bool operator==(const Token& o) const {
        return kind == o.kind && text == o.text && key == o.key;
    }
};

std::vector<Token> tokenize(const std::string& input);
void eval(Enigo& enigo, const std::string& input);

}  // namespace dsl

}  // namespace enigo
