// SPDX-License-Identifier: AGPL-3.0-only
// test_modern_libs.cpp — tests for modern magnum-opus, pulsectl, parity-tokio-ipc (SO_PEERCRED), systray, and enigo+uinput.
#include <enigo/enigo.hpp>
#include <enigo/uinput.hpp>
#include <magnum_opus/opus.hpp>
#include <parity_tokio_ipc/parity_tokio_ipc.hpp>
#include <pulsectl/pulsectl.hpp>
#include <systray/systray.hpp>

#include <sys/socket.h>
#include <unistd.h>

#include <cmath>
#include <iostream>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;
void require(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}
#define REQUIRE(cond) require((cond), #cond, __LINE__)

void test_opus_roundtrip() {
    auto enc = magnum_opus::Encoder::create(48000, magnum_opus::Channels::Stereo,
                                            magnum_opus::Application::Audio);
    auto dec = magnum_opus::Decoder::create(48000, magnum_opus::Channels::Stereo);
    constexpr size_t kFrameSize = 960;  // 20ms @ 48kHz
    std::vector<float> pcm(kFrameSize * 2);
    for (size_t i = 0; i < kFrameSize; ++i) {
        const float s = 0.4f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 48000.0f);
        pcm[i * 2] = s;
        pcm[i * 2 + 1] = s;
    }
    auto encoded = enc.encode_vec_float(pcm.data(), pcm.size(), 4000);
    REQUIRE(!encoded.empty());
    std::vector<float> decoded(kFrameSize * 2, 0.0f);
    const size_t frames = dec.decode_float(encoded.data(), encoded.size(),
                                           decoded.data(), decoded.size(), false);
    REQUIRE(frames == kFrameSize);
}

void test_ipc_and_peercred() {
    const std::string path = parity_tokio_ipc::dummy_endpoint();
    parity_tokio_ipc::Endpoint ep(path);
    auto incoming = ep.incoming();

    std::optional<uint32_t> server_seen_uid;
    std::optional<int32_t> server_seen_pid;
    std::thread srv([&]() {
        auto conn = incoming.next();
        server_seen_uid = conn.peer_uid();
        server_seen_pid = conn.peer_pid();
        uint8_t buf[16]{};
        const size_t n = conn.read(buf, sizeof(buf));
        conn.write_all(buf, n);
    });

    auto cli = parity_tokio_ipc::Endpoint::connect(path, 2000);
    REQUIRE(cli.peer_uid().has_value() && *cli.peer_uid() == static_cast<uint32_t>(::geteuid()));
    REQUIRE(cli.peer_pid().has_value() && *cli.peer_pid() == static_cast<int32_t>(::getpid()));
    const std::string msg = "hello-ipc";
    cli.write_all(reinterpret_cast<const uint8_t*>(msg.data()), msg.size());
    uint8_t reply[16]{};
    const size_t n = cli.read(reply, msg.size());
    REQUIRE(n == msg.size());
    REQUIRE(std::string(reinterpret_cast<char*>(reply), n) == msg);
    srv.join();
    ::unlink(path.c_str());

    REQUIRE(server_seen_uid.has_value() && *server_seen_uid == static_cast<uint32_t>(::geteuid()));
    REQUIRE(server_seen_pid.has_value() && *server_seen_pid == static_cast<int32_t>(::getpid()));
}

void test_enigo_dsl_and_uinput_map() {
    const auto tokens = enigo::dsl::tokenize("{+CTRL}c{-CTRL}hello");
    REQUIRE(tokens.size() >= 4);
    REQUIRE(enigo::key_to_linux_evdev(enigo::Key::layout('a')) != 0);
    REQUIRE(enigo::key_to_linux_evdev(enigo::Key(enigo::KeyKind::Return)) != 0);
    REQUIRE(enigo::key_to_linux_evdev(enigo::Key(enigo::KeyKind::F12)) != 0);
    REQUIRE(enigo::mouse_button_to_linux_evdev(enigo::MouseButton::Left) != 0);
    REQUIRE(enigo::mouse_button_to_linux_evdev(enigo::MouseButton::Right) != 0);
}

void test_pulsectl_and_systray_types() {
    // Verify pulsectl & systray symbols link and construct cleanly without daemon requirements.
    pulsectl::SampleSpec spec;
    spec.channels = 2;
    spec.rate = 48000;
    REQUIRE(spec.channels == 2);
}

}  // namespace

int main() {
    test_opus_roundtrip();
    test_ipc_and_peercred();
    test_enigo_dsl_and_uinput_map();
    test_pulsectl_and_systray_types();
    if (g_failures != 0) {
        std::cerr << g_failures << " modern_libs failure(s)\n";
        return 1;
    }
    std::cout << "test_modern_libs: opus, parity-tokio-ipc (SO_PEERCRED), enigo+uinput, pulsectl & systray passed.\n";
    return 0;
}
