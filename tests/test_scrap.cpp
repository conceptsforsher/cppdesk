// test_scrap.cpp — тесты для libs/scrap, video_service::run и client::VideoHandler (step 17).
#include <rustdesk/client.hpp>
#include <rustdesk/connection.hpp>
#include <rustdesk/video_service.hpp>

#include <scrap/scrap.hpp>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

#define REQUIRE(cond)                                                          \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::fflush(stderr);                                               \
            std::_Exit(1);                                                     \
        }                                                                      \
    } while (0)

std::vector<uint8_t> make_test_bgra(size_t w, size_t h, uint8_t shift = 0) {
    std::vector<uint8_t> bgra(w * h * 4, 255);
    for (size_t y = 0; y < h; ++y) {
        for (size_t x = 0; x < w; ++x) {
            const size_t idx = (y * w + x) * 4;
            const bool right = x >= w / 2;
            const bool bottom = y >= h / 2;
            uint8_t r = 0, g = 0, b = 0;
            if (!right && !bottom) {
                r = 220;
                g = 40;
                b = 40;
            } else if (right && !bottom) {
                r = 40;
                g = 220;
                b = 40;
            } else if (!right && bottom) {
                r = 40;
                g = 40;
                b = 220;
            } else {
                r = static_cast<uint8_t>((200 + shift) & 0xFF);
                g = static_cast<uint8_t>((200 + shift) & 0xFF);
                b = static_cast<uint8_t>((200 + shift) & 0xFF);
            }
            bgra[idx + 0] = b;
            bgra[idx + 1] = g;
            bgra[idx + 2] = r;
            bgra[idx + 3] = 255;
        }
    }
    return bgra;
}

void test_color_conversions() {
    constexpr size_t w = 64;
    constexpr size_t h = 64;
    const auto bgra = make_test_bgra(w, h);

    std::vector<uint8_t> i420;
    scrap::bgra_to_i420(w, h, bgra, i420);
    REQUIRE(2 * i420.size() >= 3 * w * h);

    std::vector<uint8_t> rgb;
    scrap::i420_to_rgb(w, h, i420.data(), rgb);
    REQUIRE(rgb.size() == w * h * 3);

    // Проверяем верхний левый квадрант (красный: R >> G, B).
    const size_t tl = (8 * w + 8) * 3;
    REQUIRE(rgb[tl + 0] > 180);
    REQUIRE(rgb[tl + 1] < 80);
    REQUIRE(rgb[tl + 2] < 80);

    // Проверяем нижний левый квадрант (синий: B >> R, G).
    const size_t bl = (48 * w + 8) * 3;
    REQUIRE(rgb[bl + 0] < 80);
    REQUIRE(rgb[bl + 1] < 80);
    REQUIRE(rgb[bl + 2] > 180);

    // Проверяем зеркалирование и поворот на 180 градусов.
    std::vector<uint8_t> mirrored(w * h * 4, 0);
    std::vector<uint8_t> rotated(w * h * 4, 0);
    scrap::argb_mirror(bgra.data(), static_cast<int>(w * 4), mirrored.data(),
                       static_cast<int>(w * 4), static_cast<int>(w), static_cast<int>(h));
    // После зеркалирования верхний левый угол стал зеленым.
    const size_t m_tl = (8 * w + 8) * 4;
    REQUIRE(mirrored[m_tl + 1] > 180);
    REQUIRE(mirrored[m_tl + 2] < 80);

    scrap::argb_rotate(mirrored.data(), static_cast<int>(w * 4), rotated.data(),
                       static_cast<int>(w * 4), static_cast<int>(w), static_cast<int>(h), 180);
    // Зеркалирование + поворот 180 = вертикальное отражение (верхний левый стал синим).
    const size_t r_tl = (8 * w + 8) * 4;
    REQUIRE(rotated[r_tl + 0] > 180);
    REQUIRE(rotated[r_tl + 2] < 80);
}

void test_vpx_encode_decode_and_video_handler() {
    constexpr size_t w = 160;
    constexpr size_t h = 120;
    const auto bgra = make_test_bgra(w, h);
    std::vector<uint8_t> i420;
    scrap::bgra_to_i420(w, h, bgra, i420);

    scrap::Config cfg;
    cfg.width = w;
    cfg.height = h;
    cfg.timebase[0] = 1;
    cfg.timebase[1] = 1000;
    cfg.bitrate = 500;
    cfg.codec = scrap::VideoCodecId::VP9;
    cfg.rc_min_quantizer = 12;
    cfg.rc_max_quantizer = 56;
    cfg.speed = 7;

    scrap::Encoder enc(cfg, 1);
    auto frames = enc.encode(0, i420, scrap::kStrideAlign);
    auto flushed = enc.flush();
    frames.insert(frames.end(), std::make_move_iterator(flushed.begin()),
                  std::make_move_iterator(flushed.end()));
    REQUIRE(!frames.empty());
    REQUIRE(frames.front().key);
    REQUIRE(!frames.front().data.empty());

    // Декодируем напрямую через scrap::Decoder.
    scrap::Decoder dec(scrap::VideoCodecId::VP9, 1);
    const auto decoded_bgra = dec.decode2rgb(frames.front().data, true);
    REQUIRE(decoded_bgra.size() == w * h * 4);
    const size_t tl = (16 * w + 16) * 4;
    REQUIRE(decoded_bgra[tl + 2] > 160);  // R
    REQUIRE(decoded_bgra[tl + 0] < 90);   // B

    // Декодируем через client::VideoHandler + protobuf VP9s.
    hbb::VP9s vp9s;
    for (const auto& f : frames) {
        auto* p = vp9s.add_frames();
        p->set_data(f.data.data(), f.data.size());
        p->set_key(f.key);
        p->set_pts(f.pts);
    }
    rustdesk::VideoHandler vh;
    REQUIRE(vh.handle_vp9s(vp9s));
    REQUIRE(vh.width() == w);
    REQUIRE(vh.height() == h);
    REQUIRE(vh.rgb().size() == w * h * 4);
    REQUIRE(vh.rgb()[tl + 2] > 160);

    // reset() пересоздает декодер и снова корректно декодирует ключевой кадр.
    vh.reset();
    REQUIRE(vh.handle_vp9s(vp9s));
    REQUIRE(vh.width() == w);
    REQUIRE(vh.height() == h);
}

void test_headless_display_refused() {
#if defined(__linux__)
    const char* old_disp = std::getenv("DISPLAY");
    std::string saved = old_disp ? old_disp : "";
    ::unsetenv("DISPLAY");

    bool threw = false;
    try {
        (void)scrap::Display::all();
    } catch (const std::exception& e) {
        threw = (std::string(e.what()) == "connection refused");
    }
    REQUIRE(threw);

    if (old_disp) {
        ::setenv("DISPLAY", saved.c_str(), 1);
    }
#endif
}

void test_xvfb_live_capture_and_video_service() {
#if defined(__linux__)
    // Запускаем Xvfb на свободном дисплее, если Xvfb установлен (в CI он есть).
    const char* disp = ":97";
    pid_t xvfb_pid = ::fork();
    if (xvfb_pid == 0) {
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

    // Ждем до 3 секунд, пока Xvfb начнет принимать XCB-подключения.
    bool ready = false;
    for (int i = 0; i < 60; ++i) {
        int status = 0;
        if (::waitpid(xvfb_pid, &status, WNOHANG) == xvfb_pid) {
            guard.pid = -1;
            std::cout << "Xvfb not installed; skipping live X11 capture test\n";
            return;
        }
        try {
            auto all = scrap::Display::all();
            if (!all.empty()) {
                ready = true;
                break;
            }
        } catch (...) {
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    REQUIRE(ready);

    // 1. Проверяем Display::all() и Display::primary().
    auto all = scrap::Display::all();
    REQUIRE(all.size() >= 1);
    auto primary = scrap::Display::primary();
    REQUIRE(primary.width() == 320);
    REQUIRE(primary.height() == 240);

    // 2. Проверяем реальный X11-захват в BGRA и I420.
    {
        scrap::Capturer cap_bgra(primary, false);
        const auto fv = cap_bgra.frame(100);
        REQUIRE(fv.size == 320 * 240 * 4);
    }
    {
        scrap::Capturer cap_yuv(primary, true);
        const auto fv = cap_yuv.frame(100);
        REQUIRE(2 * fv.size >= 3 * 320 * 240);
    }

    // 3. Проверяем полный конвейер video_service::create() -> ConnQueue -> VideoHandler!
    auto [cur_idx, infos] = rustdesk::video_service::get_displays();
    REQUIRE(infos.size() >= 1);
    REQUIRE(cur_idx < infos.size());
    REQUIRE(infos[cur_idx].width() == 320);
    REQUIRE(infos[cur_idx].height() == 240);

    auto svc = rustdesk::video_service::create();
    auto q = std::make_shared<rustdesk::ConnQueue>();
    rustdesk::ConnInner sub{1, q};
    svc.on_subscribe(sub);

    bool got_decoded_frame = false;
    rustdesk::VideoHandler vh;
    for (int attempt = 0; attempt < 20 && !got_decoded_frame; ++attempt) {
        auto msg = q->wait_receive(500);
        if (!msg || !*msg) {
            continue;
        }
        const hbb::Message& m = **msg;
        if (m.union_case() == hbb::Message::kVideoFrame &&
            m.video_frame().union_case() == hbb::VideoFrame::kVp9S) {
            if (vh.handle_vp9s(m.video_frame().vp9s())) {
                got_decoded_frame = true;
            }
        }
    }
    svc.on_unsubscribe(1);
    svc.join();

    REQUIRE(got_decoded_frame);
    REQUIRE(vh.width() == 320);
    REQUIRE(vh.height() == 240);
    REQUIRE(vh.rgb().size() == 320 * 240 * 4);
#endif
}

}  // namespace

int main() {
    test_color_conversions();
    test_vpx_encode_decode_and_video_handler();
    test_headless_display_refused();
    test_xvfb_live_capture_and_video_service();
    std::cout << "test_scrap: all checks passed\n";
    return 0;
}
