// test_systray.cpp — тесты для libs/systray-rs (GTK3 трей, меню, таймер) (step 21).
#include <systray/systray.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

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

void test_headless_systray() {
#if defined(__linux__)
    const char* old = std::getenv("DISPLAY");
    std::string saved = old ? old : "";
    ::unsetenv("DISPLAY");

    bool threw_os = false;
    try {
        (void)systray::Application::create();
    } catch (const systray::Error& e) {
        threw_os = (e.kind() == systray::ErrorKind::OsError);
    }
    REQUIRE(threw_os);

    if (old) {
        ::setenv("DISPLAY", saved.c_str(), 1);
    }
#endif
}

void test_xvfb_live_systray() {
#if defined(__linux__)
    const char* disp = ":94";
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

    std::optional<systray::Application> app;
    for (int i = 0; i < 60; ++i) {
        int status = 0;
        if (::waitpid(xvfb_pid, &status, WNOHANG) == xvfb_pid) {
            guard.pid = -1;
            std::cout << "Xvfb not installed; skipping live GTK3 systray test\n";
            return;
        }
        try {
            app.emplace(systray::Application::create());
            break;
        } catch (const std::exception&) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    REQUIRE(app.has_value());

    std::atomic<int> open_clicks{0};
    std::atomic<int> timer_ticks{0};

    app->set_tooltip("RustDesk");
    const uint32_t open_id = app->add_menu_item("Open Window", [&](systray::Application&) {
        open_clicks.fetch_add(1);
    });
    const uint32_t sep_id = app->add_menu_separator();
    const uint32_t stop_id = app->add_menu_item("Stop Service", [&](systray::Application& a) {
        a.quit();
    });
    REQUIRE(open_id == 0);
    REQUIRE(sep_id == 1);
    REQUIRE(stop_id == 2);

    // Таймер срабатывает несколько раз, затем отправляет клики по пунктам меню.
    app->set_timer(std::chrono::milliseconds(40), [&](systray::Application& a) {
        const int n = timer_ticks.fetch_add(1) + 1;
        if (n == 1) {
            a.post_menu_event(open_id);
        } else if (n >= 2) {
            a.post_menu_event(stop_id);
        }
    });

    app->wait_for_message();
    app->remove_menu_item(open_id);
    app->shutdown();
    app.reset();

    REQUIRE(open_clicks.load() == 1);
    REQUIRE(timer_ticks.load() >= 2);
#endif
}

}  // namespace

int main() {
    try {
        test_headless_systray();
        test_xvfb_live_systray();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_systray exception: %s\n", e.what());
        return 1;
    }
    std::cout << "test_systray: all checks passed\n";
    return 0;
}
