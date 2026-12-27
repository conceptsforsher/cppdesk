// test_clipboard.cpp — тесты для ClipboardContext (X11 ICCCM), check_clipboard,
// update_clipboard и clipboard_service (step 20).
#include <rustdesk/clipboard.hpp>
#include <rustdesk/clipboard_service.hpp>
#include <rustdesk/common.hpp>
#include <rustdesk/connection.hpp>

#include <hbb_common/compress.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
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

void test_headless_clipboard() {
#if defined(__linux__)
    const char* old = std::getenv("DISPLAY");
    std::string saved = old ? old : "";
    ::unsetenv("DISPLAY");

    bool threw = false;
    try {
        (void)rustdesk::ClipboardContext::create();
    } catch (const std::exception&) {
        threw = true;
    }
    REQUIRE(threw);

    // update_clipboard в headless-режиме безопасно игнорирует запись и не меняет CONTENT.
    {
        std::lock_guard<std::mutex> lock(rustdesk::content_lock());
        rustdesk::shared_content() = "unchanged";
    }
    hbb::Clipboard cb;
    cb.set_compress(false);
    cb.set_content("ignored");
    rustdesk::update_clipboard(cb);
    {
        std::lock_guard<std::mutex> lock(rustdesk::content_lock());
        REQUIRE(rustdesk::shared_content() == "unchanged");
    }

    // Невалидный UTF-8 отклоняется до обращения к ClipboardContext.
    hbb::Clipboard bad;
    bad.set_compress(false);
    bad.set_content("\xFF\xFE\xFD");
    rustdesk::update_clipboard(bad);

    if (old) {
        ::setenv("DISPLAY", saved.c_str(), 1);
    }
#endif
}

void test_xvfb_live_clipboard() {
#if defined(__linux__)
    const char* disp = ":95";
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
            rustdesk::ClipboardContext::shutdown_owner();
            if (pid > 0) {
                ::kill(pid, SIGTERM);
                int status = 0;
                ::waitpid(pid, &status, 0);
            }
        }
    } guard{xvfb_pid};

    ::setenv("DISPLAY", disp, 1);

    std::optional<rustdesk::ClipboardContext> ctx;
    for (int i = 0; i < 60; ++i) {
        int status = 0;
        if (::waitpid(xvfb_pid, &status, WNOHANG) == xvfb_pid) {
            guard.pid = -1;
            std::cout << "Xvfb not installed; skipping live X11 clipboard test\n";
            return;
        }
        try {
            ctx.emplace(rustdesk::ClipboardContext::create());
            break;
        } catch (const std::exception&) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    REQUIRE(ctx.has_value());

    // 1. Базовый UTF-8 round-trip через ICCCM X11 CLIPBOARD (UTF8_STRING).
    const std::string utf8_text = "hello rustdesk — Привет мир!";
    ctx->set_contents(utf8_text);
    REQUIRE(ctx->get_contents() == utf8_text);

    // 2. check_clipboard: дедупликация и автоматическое сжатие zstd.
    auto client_old = std::make_shared<rustdesk::ClipboardState>();
    auto msg1 = rustdesk::check_clipboard(*ctx, client_old);
    REQUIRE(msg1.has_value());
    REQUIRE(msg1->union_case() == hbb::Message::kClipboard);
    REQUIRE(!msg1->clipboard().compress());
    REQUIRE(msg1->clipboard().content() == utf8_text);
    // Повторное чтение без изменений даёт nullopt.
    REQUIRE(!rustdesk::check_clipboard(*ctx, client_old).has_value());

    // Большая повторяющаяся строка должна сжиматься zstd.
    const std::string big_text(4096, 'A');
    ctx->set_contents(big_text);
    auto msg_big = rustdesk::check_clipboard(*ctx, client_old);
    REQUIRE(msg_big.has_value());
    REQUIRE(msg_big->clipboard().compress());
    REQUIRE(msg_big->clipboard().content().size() < big_text.size());

    // 3. update_clipboard распаковывает zstd, пишет в системный буфер и обновляет old.
    ctx->set_contents("temporary");
    REQUIRE(ctx->get_contents() == "temporary");
    auto target_old = std::make_shared<rustdesk::ClipboardState>();
    rustdesk::update_clipboard(msg_big->clipboard(), target_old);
    REQUIRE(ctx->get_contents() == big_text);
    {
        std::lock_guard<std::mutex> lock(target_old->mutex);
        REQUIRE(target_old->content == big_text);
    }

    // 4. Живой clipboard_service::create(): игнорирует начальное значение,
    //    но рассылает последующее обновление подписчикам.
    {
        std::lock_guard<std::mutex> lock(rustdesk::content_lock());
        rustdesk::shared_content().clear();
    }
    ctx->set_contents("pre-existing-clipboard");
    auto svc = rustdesk::clipboard_service::create();
    auto q = std::make_shared<rustdesk::ConnQueue>();
    svc.on_subscribe(rustdesk::ConnInner{11, q});

    // Ждём первый тик сервиса (333 мс), который пометит initialized = true.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    REQUIRE(!q->wait_receive(50).has_value());

    // Меняем буфер обмена — сервис должен прислать Message::Clipboard.
    const std::string live_update = "live-clipboard-from-host-2026";
    ctx->set_contents(live_update);

    std::string received;
    for (int i = 0; i < 20 && received.empty(); ++i) {
        auto m = q->wait_receive(100);
        if (m && *m && (*m)->union_case() == hbb::Message::kClipboard) {
            const auto& cb = (*m)->clipboard();
            if (cb.compress()) {
                auto dec = hbb_common::decompress(
                    reinterpret_cast<const uint8_t*>(cb.content().data()), cb.content().size());
                received.assign(reinterpret_cast<const char*>(dec.data()), dec.size());
            } else {
                received = cb.content();
            }
        }
    }
    svc.on_unsubscribe(11);
    svc.join();
    ctx.reset();
    REQUIRE(received == live_update);
#endif
}

}  // namespace

int main() {
    try {
        test_headless_clipboard();
        test_xvfb_live_clipboard();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_clipboard exception: %s\n", e.what());
        return 1;
    }
    std::cout << "test_clipboard: all checks passed\n";
    return 0;
}
