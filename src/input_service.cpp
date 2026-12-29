// input_service.cpp — full implementation of src/server/input_service.rs (step 18).
#include <rustdesk/input_service.hpp>

#include <rustdesk/common.hpp>
#include <rustdesk/ipc.hpp>
#include <rustdesk/platform.hpp>
#include <rustdesk/video_service.hpp>

#include <hbb_common/compress.hpp>
#include <hbb_common/config.hpp>

#include <enigo/enigo.hpp>

#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rustdesk::input_service {
namespace {

// ENIGO: Arc<Mutex<Enigo>>.
std::mutex& enigo_lock() {
    static std::mutex m;
    return m;
}
::enigo::Enigo& enigo_instance() {
    // Like lazy_static in Rust: intentionally not freed on process exit so that
    // XCloseDisplay in xdo_free does not trigger XIOError if the X server terminates before the process.
    static auto* e = new ::enigo::Enigo();
    return *e;
}

// LATEST_INPUT (static mut Input { conn, time }).
struct Input {
    int32_t conn = 0;
    int64_t time = 0;
};
std::mutex& latest_input_lock() {
    static std::mutex m;
    return m;
}
Input& latest_input_value() {
    static Input v;
    return v;
}

struct StateCursor {
    uint64_t hcursor = 0;
    MessagePtr cursor_data = std::make_shared<hbb::Message>();
    std::unordered_map<uint64_t, MessagePtr> cached_cursor_data;

    void reset() {
        hcursor = 0;
        cursor_data = std::make_shared<hbb::Message>();
        cached_cursor_data.clear();
        platform::reset_input_cache();
    }
};

struct StatePos {
    std::pair<int32_t, int32_t> cursor_pos{0, 0};

    void reset() { cursor_pos = {0, 0}; }
};

void run_pos(GenericService sp, StatePos& state) {
    if (const auto pos = platform::get_cursor_pos()) {
        if (state.cursor_pos.first != pos->first || state.cursor_pos.second != pos->second) {
            state.cursor_pos = *pos;
            hbb::Message msg_out;
            auto* cp = msg_out.mutable_cursor_position();
            cp->set_x(pos->first);
            cp->set_y(pos->second);
            int32_t exclude = 0;
            {
                std::lock_guard<std::mutex> l(latest_input_lock());
                if (get_time() - latest_input_value().time < 300) {
                    exclude = latest_input_value().conn;
                }
            }
            sp.send_without(msg_out, exclude);
        }
    }

    sp.snapshot([&](ServiceSwap<ConnInner> sps) {
        hbb::Message msg_out;
        auto* cp = msg_out.mutable_cursor_position();
        cp->set_x(state.cursor_pos.first);
        cp->set_y(state.cursor_pos.second);
        sps.send(msg_out);
    });
}

void run_cursor(MouseCursorService sp, StateCursor& state) {
    if (const auto hcursor_opt = platform::get_cursor()) {
        const uint64_t hcursor = *hcursor_opt;
        if (hcursor != state.hcursor) {
            MessagePtr msg;
            const auto it = state.cached_cursor_data.find(hcursor);
            if (it != state.cached_cursor_data.end()) {
                msg = it->second;
            } else {
                hbb::CursorData data = platform::get_cursor_data(hcursor);
                const auto compressed = hbb_common::compress(
                    reinterpret_cast<const uint8_t*>(data.colors().data()), data.colors().size(),
                    hbb_common::kCompressLevel);
                data.set_colors(compressed.data(), compressed.size());
                auto tmp = std::make_shared<hbb::Message>();
                *tmp->mutable_cursor_data() = std::move(data);
                msg = std::move(tmp);
                state.cached_cursor_data.emplace(hcursor, msg);
            }
            state.hcursor = hcursor;
            sp.send_shared(msg);
            state.cursor_data = msg;
        }
    }
    sp.snapshot([&](ServiceSwap<MouseCursorSub> sps) { sps.send_shared(state.cursor_data); });
}

const std::unordered_map<int32_t, ::enigo::Key>& key_map() {
    using ::enigo::KeyKind;
    static const std::unordered_map<int32_t, ::enigo::Key> map = [] {
        const std::pair<hbb::ControlKey, KeyKind> table[] = {
            {hbb::Alt, KeyKind::Alt},
            {hbb::Backspace, KeyKind::Backspace},
            {hbb::CapsLock, KeyKind::CapsLock},
            {hbb::Control, KeyKind::Control},
            {hbb::Delete, KeyKind::Delete},
            {hbb::DownArrow, KeyKind::DownArrow},
            {hbb::End, KeyKind::End},
            {hbb::Escape, KeyKind::Escape},
            {hbb::F1, KeyKind::F1},
            {hbb::F10, KeyKind::F10},
            {hbb::F11, KeyKind::F11},
            {hbb::F12, KeyKind::F12},
            {hbb::F2, KeyKind::F2},
            {hbb::F3, KeyKind::F3},
            {hbb::F4, KeyKind::F4},
            {hbb::F5, KeyKind::F5},
            {hbb::F6, KeyKind::F6},
            {hbb::F7, KeyKind::F7},
            {hbb::F8, KeyKind::F8},
            {hbb::F9, KeyKind::F9},
            {hbb::Home, KeyKind::Home},
            {hbb::LeftArrow, KeyKind::LeftArrow},
            {hbb::Meta, KeyKind::Meta},
            {hbb::Option, KeyKind::Option},
            {hbb::PageDown, KeyKind::PageDown},
            {hbb::PageUp, KeyKind::PageUp},
            {hbb::Return, KeyKind::Return},
            {hbb::RightArrow, KeyKind::RightArrow},
            {hbb::Shift, KeyKind::Shift},
            {hbb::Space, KeyKind::Space},
            {hbb::Tab, KeyKind::Tab},
            {hbb::UpArrow, KeyKind::UpArrow},
            {hbb::Numpad0, KeyKind::Numpad0},
            {hbb::Numpad1, KeyKind::Numpad1},
            {hbb::Numpad2, KeyKind::Numpad2},
            {hbb::Numpad3, KeyKind::Numpad3},
            {hbb::Numpad4, KeyKind::Numpad4},
            {hbb::Numpad5, KeyKind::Numpad5},
            {hbb::Numpad6, KeyKind::Numpad6},
            {hbb::Numpad7, KeyKind::Numpad7},
            {hbb::Numpad8, KeyKind::Numpad8},
            {hbb::Numpad9, KeyKind::Numpad9},
            {hbb::Cancel, KeyKind::Cancel},
            {hbb::Clear, KeyKind::Clear},
            {hbb::Menu, KeyKind::Menu},
            {hbb::Pause, KeyKind::Pause},
            {hbb::Kana, KeyKind::Kana},
            {hbb::Hangul, KeyKind::Hangul},
            {hbb::Junja, KeyKind::Junja},
            {hbb::Final, KeyKind::Final},
            {hbb::Hanja, KeyKind::Hanja},
            {hbb::Kanji, KeyKind::Kanji},
            {hbb::Convert, KeyKind::Convert},
            {hbb::Select, KeyKind::Select},
            {hbb::Print, KeyKind::Print},
            {hbb::Execute, KeyKind::Execute},
            {hbb::Snapshot, KeyKind::Snapshot},
            {hbb::Insert, KeyKind::Insert},
            {hbb::Help, KeyKind::Help},
            {hbb::Sleep, KeyKind::Sleep},
            {hbb::Separator, KeyKind::Separator},
            {hbb::Scroll, KeyKind::Scroll},
            {hbb::NumLock, KeyKind::NumLock},
            {hbb::RWin, KeyKind::RWin},
            {hbb::Apps, KeyKind::Apps},
            {hbb::Multiply, KeyKind::Multiply},
            {hbb::Add, KeyKind::Add},
            {hbb::Subtract, KeyKind::Subtract},
            {hbb::Decimal, KeyKind::Decimal},
            {hbb::Divide, KeyKind::Divide},
            {hbb::Equals, KeyKind::Equals},
            {hbb::NumpadEnter, KeyKind::NumpadEnter},
        };
        std::unordered_map<int32_t, ::enigo::Key> m;
        for (const auto& [ck, kind] : table) {
            m.emplace(static_cast<int32_t>(ck), ::enigo::Key{kind});
        }
        return m;
    }();
    return map;
}

const ::enigo::Key* key_map_get(int32_t value) {
    const auto& map = key_map();
    const auto it = map.find(value);
    return it == map.end() ? nullptr : &it->second;
}

void modifier_sleep() {
#if defined(_WIN32)
    std::this_thread::sleep_for(std::chrono::nanoseconds(1));
#endif
}

void send_sas() {
    ipc::Connection stream = ipc::connect(1000, kPostfixService);
    stream.send(ipc::Data::SAS{});
}

void handle_key_(const hbb::KeyEvent& evt) {
    std::lock_guard<std::mutex> lock(enigo_lock());
    ::enigo::Enigo& en = enigo_instance();
    std::vector<::enigo::Key> to_release;
    bool has_cap = false;
#if defined(__APPLE__)
    en.reset_flag();
#endif
    for (int i = 0; i < evt.modifiers_size(); ++i) {
        if (const ::enigo::Key* key = key_map_get(evt.modifiers(i))) {
#if defined(__APPLE__)
            en.add_flag(*key);
#else
            if (*key == ::enigo::Key{::enigo::KeyKind::CapsLock}) {
                has_cap = true;
            } else if (*key == ::enigo::Key{::enigo::KeyKind::NumLock}) {
                // Windows: NumLock is handled separately
            } else {
                if (!en.get_key_state(*key)) {
                    en.key_down(*key);
                    modifier_sleep();
                    to_release.push_back(*key);
                }
            }
#endif
        }
    }
#if !defined(__APPLE__)
    if (valid_for_capslock(evt)) {
        if (has_cap != en.get_key_state(::enigo::Key{::enigo::KeyKind::CapsLock})) {
            en.key_down(::enigo::Key{::enigo::KeyKind::CapsLock});
            en.key_up(::enigo::Key{::enigo::KeyKind::CapsLock});
        }
    }
#endif
    switch (evt.union_case()) {
        case hbb::KeyEvent::kControlKey: {
            const int32_t ck = evt.control_key();
            if (const ::enigo::Key* key = key_map_get(ck)) {
                if (evt.down()) {
                    en.key_down(*key);
                } else {
                    en.key_up(*key);
                }
            } else if (ck == hbb::CtrlAltDel) {
                std::thread([] { HBB_ALLOW_ERR(send_sas()); }).detach();
            } else if (ck == hbb::LockScreen) {
                platform::lock_screen();
                video_service::switch_to_primary();
            }
            break;
        }
        case hbb::KeyEvent::kChr: {
            const ::enigo::Key key = ::enigo::Key::layout(evt.chr() & 0xFFu);
            if (evt.down()) {
                en.key_down(key);
            } else {
                en.key_up(key);
            }
            break;
        }
        case hbb::KeyEvent::kUnicode: {
            const uint32_t chr = evt.unicode();
            if (chr <= 0x10FFFF && !(chr >= 0xD800 && chr <= 0xDFFF)) {
                std::string s;
                if (chr < 0x80) {
                    s.push_back(static_cast<char>(chr));
                } else if (chr < 0x800) {
                    s.push_back(static_cast<char>(0xC0 | (chr >> 6)));
                    s.push_back(static_cast<char>(0x80 | (chr & 0x3F)));
                } else if (chr < 0x10000) {
                    s.push_back(static_cast<char>(0xE0 | (chr >> 12)));
                    s.push_back(static_cast<char>(0x80 | ((chr >> 6) & 0x3F)));
                    s.push_back(static_cast<char>(0x80 | (chr & 0x3F)));
                } else {
                    s.push_back(static_cast<char>(0xF0 | (chr >> 18)));
                    s.push_back(static_cast<char>(0x80 | ((chr >> 12) & 0x3F)));
                    s.push_back(static_cast<char>(0x80 | ((chr >> 6) & 0x3F)));
                    s.push_back(static_cast<char>(0x80 | (chr & 0x3F)));
                }
                en.key_sequence(s);
            }
            break;
        }
        case hbb::KeyEvent::kSeq:
            en.key_sequence(evt.seq());
            break;
        default:
            break;
    }
#if !defined(__APPLE__)
    for (const ::enigo::Key& key : to_release) {
        en.key_up(key);
    }
#endif
}

}  // namespace

bool is_left_up(const hbb::MouseEvent& evt) {
    const int32_t buttons = evt.mask() >> 3;
    const int32_t evt_type = evt.mask() & 0x7;
    return buttons == 1 && evt_type == 2;
}

#if defined(_WIN32)
void mouse_move_relative(int32_t x, int32_t y) {
    std::lock_guard<std::mutex> lock(enigo_lock());
    enigo_instance().mouse_move_relative(x, y);
}
#endif

void handle_mouse(const hbb::MouseEvent& evt, int32_t conn) {
    const int32_t buttons = evt.mask() >> 3;
    const int32_t evt_type = evt.mask() & 0x7;
    if (evt_type == 0) {
        std::lock_guard<std::mutex> l(latest_input_lock());
        latest_input_value() = Input{conn, get_time()};
    }
    std::lock_guard<std::mutex> lock(enigo_lock());
    ::enigo::Enigo& en = enigo_instance();
    std::vector<::enigo::Key> to_release;
#if defined(__APPLE__)
    en.reset_flag();
#endif
    for (int i = 0; i < evt.modifiers_size(); ++i) {
        if (const ::enigo::Key* key = key_map_get(evt.modifiers(i))) {
            if (evt_type == 1 || evt_type == 2) {
#if defined(__APPLE__)
                en.add_flag(*key);
#else
                if (*key != ::enigo::Key{::enigo::KeyKind::CapsLock} &&
                    *key != ::enigo::Key{::enigo::KeyKind::NumLock}) {
                    if (!en.get_key_state(*key)) {
                        en.key_down(*key);
                        modifier_sleep();
                        to_release.push_back(*key);
                    }
                }
#endif
            }
        }
    }
    switch (evt_type) {
        case 0:
            en.mouse_move_to(evt.x(), evt.y());
            break;
        case 1:
            switch (buttons) {
                case 1: en.mouse_down(::enigo::MouseButton::Left); break;
                case 2: en.mouse_down(::enigo::MouseButton::Right); break;
                case 4: en.mouse_down(::enigo::MouseButton::Middle); break;
                default: break;
            }
            break;
        case 2:
            switch (buttons) {
                case 1: en.mouse_up(::enigo::MouseButton::Left); break;
                case 2: en.mouse_up(::enigo::MouseButton::Right); break;
                case 4: en.mouse_up(::enigo::MouseButton::Middle); break;
                default: break;
            }
            break;
        case 3: {
            int32_t x = evt.x();
            int32_t y = evt.y();
#if !defined(_WIN32)
            x = -x;
            y = -y;
#endif
            if (x != 0) en.mouse_scroll_x(x);
            if (y != 0) en.mouse_scroll_y(y);
            break;
        }
        default:
            break;
    }
#if !defined(__APPLE__)
    for (const ::enigo::Key& key : to_release) {
        en.key_up(key);
    }
#endif
}

bool is_enter(const hbb::KeyEvent& evt) {
    if (evt.union_case() == hbb::KeyEvent::kControlKey) {
        const int32_t ck = evt.control_key();
        if (ck == hbb::Return || ck == hbb::NumpadEnter) {
            return true;
        }
    }
    return false;
}

void handle_key(const hbb::KeyEvent& evt) {
    handle_key_(evt);
}

std::pair<int32_t, int64_t> latest_input() {
    std::lock_guard<std::mutex> l(latest_input_lock());
    return {latest_input_value().conn, latest_input_value().time};
}

void MouseCursorSub::send(const MessagePtr& msg) {
    if (msg->union_case() == hbb::Message::kCursorData) {
        const uint64_t id = msg->cursor_data().id();
        const auto it = cached.find(id);
        if (it != cached.end()) {
            inner.send(it->second);
        } else {
            inner.send(msg);
            hbb::Message tmp;
            tmp.set_cursor_id(id);
            cached.emplace(id, std::make_shared<hbb::Message>(std::move(tmp)));
        }
    } else {
        inner.send(msg);
    }
}

MouseCursorService new_cursor() {
    MouseCursorService sp(kNameCursor, true);
    sp.repeat<StateCursor>(33, run_cursor);
    return sp;
}

GenericService new_pos() {
    GenericService sp(kNamePos, false);
    sp.repeat<StatePos>(33, run_pos);
    return sp;
}

}  // namespace rustdesk::input_service
