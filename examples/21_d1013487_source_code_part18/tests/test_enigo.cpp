// test_enigo.cpp — тесты для libs/enigo, захвата курсора X11/XFixes и input_service (step 18).
#include <rustdesk/connection.hpp>
#include <rustdesk/input_service.hpp>
#include <rustdesk/platform.hpp>

#include <enigo/enigo.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

#define REQUIRE(cond)                                                            \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::fflush(stderr);                                                 \
            throw std::runtime_error(#cond);                                     \
        }                                                                        \
    } while (0)

void test_dsl_parser() {
    using namespace enigo::dsl;

    // 1. Upstream test: success()
    const auto tokens = tokenize("{{Hello World!}} {+CTRL}hi{-CTRL}");
    REQUIRE(tokens.size() == 4);
    REQUIRE(tokens[0].kind == TokenKind::Sequence);
    REQUIRE(tokens[0].text == "{Hello World!} ");
    REQUIRE(tokens[1].kind == TokenKind::KeyDown);
    REQUIRE(tokens[1].key == enigo::Key{enigo::KeyKind::Control});
    REQUIRE(tokens[2].kind == TokenKind::Sequence);
    REQUIRE(tokens[2].text == "hi");
    REQUIRE(tokens[3].kind == TokenKind::KeyUp);
    REQUIRE(tokens[3].key == enigo::Key{enigo::KeyKind::Control});

    // 2. Unicode toggle
    const auto ut = tokenize("{+UNICODE}Привет{-UNICODE}ok");
    REQUIRE(ut.size() == 2);
    REQUIRE(ut[0].kind == TokenKind::Unicode);
    REQUIRE(ut[0].text == "Привет");
    REQUIRE(ut[1].kind == TokenKind::Sequence);
    REQUIRE(ut[1].text == "ok");

    // 3. Upstream test: unexpected_open()
    {
        bool ok = false;
        try {
            (void)tokenize("{hello{}world}");
        } catch (const ParseError& e) {
            ok = (e.kind == ParseErrorKind::UnexpectedOpen);
        }
        REQUIRE(ok);
    }

    // 4. Upstream test: unmatched_open()
    {
        bool ok = false;
        try {
            (void)tokenize("{this is going to fail");
        } catch (const ParseError& e) {
            ok = (e.kind == ParseErrorKind::UnmatchedOpen);
        }
        REQUIRE(ok);
    }

    // 5. Upstream test: unmatched_close()
    {
        bool ok = false;
        try {
            (void)tokenize("{+CTRL}{{this}} is going to fail}");
        } catch (const ParseError& e) {
            ok = (e.kind == ParseErrorKind::UnmatchedClose);
        }
        REQUIRE(ok);
    }

    // 6. UnknownTag
    {
        bool ok = false;
        try {
            (void)tokenize("{+NO_SUCH_TAG}");
        } catch (const ParseError& e) {
            ok = (e.kind == ParseErrorKind::UnknownTag && e.tag == "+NO_SUCH_TAG");
        }
        REQUIRE(ok);
    }
}

void test_headless_enigo_and_cursor() {
#if defined(__linux__)
    const char* old_disp = std::getenv("DISPLAY");
    std::string saved = old_disp ? old_disp : "";
    ::unsetenv("DISPLAY");

    enigo::Enigo en;
    REQUIRE(!en.is_connected());
    en.mouse_move_to(10, 20);
    en.key_click(enigo::Key::layout('a'));
    REQUIRE(!en.get_key_state(enigo::Key{enigo::KeyKind::Shift}));
    REQUIRE(!rustdesk::platform::get_cursor_pos().has_value());
    REQUIRE(!rustdesk::platform::get_cursor().has_value());

    if (old_disp) {
        ::setenv("DISPLAY", saved.c_str(), 1);
    }
#endif
}

void test_xvfb_live_input_and_cursor() {
#if defined(__linux__)
    const char* disp = ":96";
    pid_t xvfb_pid = ::fork();
    if (xvfb_pid == 0) {
        ::prctl(PR_SET_PDEATHSIG, SIGTERM);
        int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            ::dup2(devnull, 0);
            ::dup2(devnull, 1);
            ::dup2(devnull, 2);
            if (devnull > 2) ::close(devnull);
        }
        ::execlp("Xvfb", "Xvfb", disp, "-screen", "0", "320x240x24", "-nolisten", "tcp",
                 static_cast<char*>(nullptr));
        ::_exit(127);
    }
    REQUIRE(xvfb_pid > 0);

    struct XvfbGuard {
        pid_t pid;
        ~XvfbGuard() {
            if (pid > 0) {
                ::kill(pid, SIGTERM);
                int status = 0;
                ::waitpid(pid, &status, 0);
            }
        }
    } guard{xvfb_pid};

    ::setenv("DISPLAY", disp, 1);

    bool ready = false;
    for (int i = 0; i < 60; ++i) {
        int status = 0;
        if (::waitpid(xvfb_pid, &status, WNOHANG) == xvfb_pid) {
            guard.pid = -1;
            std::cout << "Xvfb not installed; skipping live X11 input test\n";
            return;
        }
        if (rustdesk::platform::get_cursor_pos().has_value()) {
            ready = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    REQUIRE(ready);

    // 1. Проверяем реальное перемещение мыши через Enigo -> libxdo -> Xvfb!
    // xdo_move_mouse вызывает XFlush на отдельном X11-сокете, поэтому ждём
    // доставки события на X-сервер при чтении через отдельный X11-сокет get_cursor_pos().
    auto wait_pos = [](int32_t ex, int32_t ey) {
        std::optional<std::pair<int32_t, int32_t>> pos;
        for (int i = 0; i < 50; ++i) {
            pos = rustdesk::platform::get_cursor_pos();
            if (pos && pos->first == ex && pos->second == ey) {
                return pos;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (pos) {
            std::fprintf(stderr, "FAIL cursor pos mismatch: got (%d, %d), expected (%d, %d)\n",
                         pos->first, pos->second, ex, ey);
            std::fflush(stderr);
        }
        return pos;
    };

    enigo::Enigo en;
    REQUIRE(en.is_connected());
    en.mouse_move_to(123, 87);
    auto pos = wait_pos(123, 87);
    REQUIRE(pos.has_value());
    REQUIRE(pos->first == 123 && pos->second == 87);

    en.mouse_move_relative(10, -7);
    pos = wait_pos(133, 80);
    REQUIRE(pos.has_value());
    REQUIRE(pos->first == 133 && pos->second == 80);

    // 2. Проверяем input_service::handle_mouse + new_pos() сервис!
    auto pos_svc = rustdesk::input_service::new_pos();
    auto q = std::make_shared<rustdesk::ConnQueue>();
    rustdesk::ConnInner sub{42, q};
    pos_svc.on_subscribe(sub);

    // Двигаем мышь от соединения #7 (не #42, чтобы #42 получил CursorPosition).
    hbb::MouseEvent me;
    me.set_mask(0);  // move
    me.set_x(55);
    me.set_y(66);
    rustdesk::input_service::handle_mouse(me, 7);

    bool saw_pos = false;
    for (int i = 0; i < 30 && !saw_pos; ++i) {
        auto msg = q->wait_receive(100);
        if (msg && *msg && (*msg)->union_case() == hbb::Message::kCursorPosition) {
            const auto& cp = (*msg)->cursor_position();
            if (cp.x() == 55 && cp.y() == 66) {
                saw_pos = true;
            }
        }
    }
    pos_svc.on_unsubscribe(42);
    pos_svc.join();
    REQUIRE(saw_pos);

    // 3. Проверяем get_cursor / get_cursor_data и new_cursor() сервис на Xvfb.
    auto cur_svc = rustdesk::input_service::new_cursor();
    auto cq = std::make_shared<rustdesk::ConnQueue>();
    cur_svc.on_subscribe(rustdesk::ConnInner{99, cq});
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    cur_svc.on_unsubscribe(99);
    cur_svc.join();

    if (const auto hc = rustdesk::platform::get_cursor()) {
        auto cd = rustdesk::platform::get_cursor_data(*hc);
        REQUIRE(cd.id() == *hc);
        REQUIRE(cd.width() > 0 && cd.height() > 0);
        REQUIRE(cd.colors().size() == static_cast<size_t>(cd.width() * cd.height() * 4));
    }

    // 4. Проверяем key_down / get_key_state / key_up для Shift.
    en.key_down(enigo::Key{enigo::KeyKind::Shift});
    bool shift_down = false;
    for (int i = 0; i < 20 && !shift_down; ++i) {
        shift_down = en.get_key_state(enigo::Key{enigo::KeyKind::Shift});
        if (!shift_down) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    en.key_up(enigo::Key{enigo::KeyKind::Shift});
    bool shift_up = true;
    for (int i = 0; i < 20 && shift_up; ++i) {
        shift_up = en.get_key_state(enigo::Key{enigo::KeyKind::Shift});
        if (shift_up) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(shift_down);
    REQUIRE(!shift_up);
#endif
}

}  // namespace

int main() {
    try {
        test_dsl_parser();
        test_headless_enigo_and_cursor();
        test_xvfb_live_input_and_cursor();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_enigo exception: %s\n", e.what());
        return 1;
    }
    std::cout << "test_enigo: all checks passed\n";
    return 0;
}
