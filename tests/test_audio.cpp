// test_audio.cpp — tests for libs/magnum-opus, libs/pulsectl, resample_channels,
// audio_service, and client::AudioHandler (step 19).
#include <rustdesk/audio_service.hpp>
#include <rustdesk/client.hpp>
#include <rustdesk/common.hpp>
#include <rustdesk/connection.hpp>
#include <rustdesk/ipc.hpp>
#include <rustdesk/platform.hpp>

#include <hbb_common/config.hpp>
#include <magnum_opus/opus.hpp>
#include <pulsectl/pulsectl.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <poll.h>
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

constexpr size_t kMono20ms = 48000 * 1 * 20 / 1000;

void test_opus_strings_ascii() {
    auto check_ascii = [](const char* s) {
        REQUIRE(s != nullptr && s[0] != '\0');
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
            REQUIRE(*p < 0x80);
        }
    };
    check_ascii(magnum_opus::version());
    using magnum_opus::ErrorCode;
    const ErrorCode codes[] = {ErrorCode::BadArg,      ErrorCode::BufferTooSmall,
                               ErrorCode::InternalError, ErrorCode::InvalidPacket,
                               ErrorCode::Unimplemented, ErrorCode::InvalidState,
                               ErrorCode::AllocFail,    ErrorCode::Unknown};
    for (ErrorCode c : codes) {
        check_ascii(magnum_opus::error_description(c));
    }
}

void test_opus_encode_decode_and_ctls() {
    using namespace magnum_opus;

    // 1. Upstream encode_mono parity (verify zero frame BEFORE changing CTL, as in tests.rs)
    {
        Encoder enc = Encoder::create(48000, Channels::Mono, Application::Audio);
        REQUIRE(enc.get_sample_rate() == 48000);

        std::vector<int16_t> zeros(kMono20ms, 0);
        uint8_t out[256] = {};
        const size_t n0 = enc.encode(zeros.data(), zeros.size(), out, sizeof out);
        REQUIRE(n0 == 3 && out[0] == 248 && out[1] == 255 && out[2] == 254);

        enc.set_vbr(true);
        REQUIRE(enc.get_vbr());
        enc.set_inband_fec(true);
        REQUIRE(enc.get_inband_fec());
        enc.set_packet_loss_perc(10);
        REQUIRE(enc.get_packet_loss_perc() == 10);
        enc.set_bitrate(Bitrate::make_bits(64000));
        REQUIRE(enc.get_bitrate() == Bitrate::make_bits(64000));

        std::vector<int16_t> ones(kMono20ms, 1);
        const auto v = enc.encode_vec(ones.data(), ones.size(), 256);
        REQUIRE(v.size() > 10 && v.size() <= 256);
    }

    // 2. Upstream encode_stereo + SoftClip + Decoder + packet::*
    {
        Encoder enc = Encoder::create(48000, Channels::Stereo, Application::LowDelay);
        Decoder dec = Decoder::create(48000, Channels::Stereo);
        REQUIRE(dec.get_sample_rate() == 48000);
        dec.set_gain(256);
        REQUIRE(dec.get_gain() == 256);
        dec.set_gain(0);

        // Generate a 20 ms 440 Hz stereo sine wave with clipping and pass it through SoftClip.
        std::vector<float> pcm(kMono20ms * 2);
        for (size_t i = 0; i < kMono20ms; ++i) {
            const float s = 1.5f * std::sin(2.0f * 3.14159265f * 440.0f *
                                            static_cast<float>(i) / 48000.0f);
            pcm[i * 2 + 0] = s;
            pcm[i * 2 + 1] = -s;
        }
        SoftClip clip(Channels::Stereo);
        clip.apply(pcm.data(), pcm.size());
        for (float v : pcm) {
            REQUIRE(v >= -1.001f && v <= 1.001f);
        }

        const auto pkt = enc.encode_vec_float(pcm.data(), pcm.size(), 512);
        REQUIRE(!pkt.empty());
        REQUIRE(packet::get_nb_channels(pkt.data(), pkt.size()) == Channels::Stereo);
        REQUIRE(packet::get_nb_frames(pkt.data(), pkt.size()) == 1);
        REQUIRE(packet::get_nb_samples(pkt.data(), pkt.size(), 48000) == kMono20ms);
        REQUIRE(dec.get_nb_samples(pkt.data(), pkt.size()) == kMono20ms);
        const auto parsed = packet::parse(pkt.data(), pkt.size());
        REQUIRE(parsed.frames.size() == 1);

        // Pad & unpad round-trip
        std::vector<uint8_t> padded(pkt.size() + 16, 0);
        std::memcpy(padded.data(), pkt.data(), pkt.size());
        packet::pad(padded.data(), padded.size(), pkt.size());
        const size_t unpadded = packet::unpad(padded.data(), padded.size());
        REQUIRE(unpadded == pkt.size());

        std::vector<float> decoded(kMono20ms * 2, 0.0f);
        const size_t n_dec = dec.decode_float(pkt.data(), pkt.size(), decoded.data(),
                                              decoded.size(), false);
        REQUIRE(n_dec == kMono20ms);
        REQUIRE(dec.get_last_packet_duration() == kMono20ms);
        double energy = 0.0;
        for (float v : decoded) energy += static_cast<double>(v) * v;
        REQUIRE(energy > 1.0);
    }

    // 3. Upstream encode_bad_rate & encode_bad_buffer
    {
        bool ok = false;
        try {
            (void)Encoder::create(48001, Channels::Mono, Application::Audio);
        } catch (const Error& e) {
            ok = (e.code() == ErrorCode::BadArg);
        }
        REQUIRE(ok);
    }
    {
        Encoder enc = Encoder::create(48000, Channels::Stereo, Application::Audio);
        std::vector<int16_t> data(2 * kMono20ms, 1);
        uint8_t dummy = 0;
        bool ok = false;
        try {
            (void)enc.encode(data.data(), data.size(), &dummy, 0);
        } catch (const Error& e) {
            ok = (e.code() == ErrorCode::BadArg);
        }
        REQUIRE(ok);
    }
}

void test_opus_repacketizer() {
    using namespace magnum_opus;
    Repacketizer rp = Repacketizer::create();
    uint8_t out[256] = {};
    const uint8_t p1[] = {249, 255, 254, 255, 254};
    const uint8_t p2[] = {248, 255, 254};
    const uint8_t expected[] = {251, 3, 255, 254, 255, 254, 255, 254};

    auto st = rp.begin();
    st.cat(p1, sizeof p1).cat(p2, sizeof p2);
    REQUIRE(st.get_nb_frames() == 3);
    const size_t n1 = st.out(out, sizeof out);
    REQUIRE(n1 == sizeof expected && std::memcmp(out, expected, sizeof expected) == 0);

    const size_t n2 = rp.combine({{p1, sizeof p1}, {p2, sizeof p2}}, out, sizeof out);
    REQUIRE(n2 == sizeof expected && std::memcmp(out, expected, sizeof expected) == 0);
}

void test_resample_channels() {
    // 1. Mono upsampling 24k -> 48k: linear ramp 0..1 preserves length and boundaries.
    std::vector<float> mono(240);
    for (size_t i = 0; i < mono.size(); ++i) {
        mono[i] = static_cast<float>(i) / 240.0f;
    }
    const auto up = rustdesk::resample_channels(mono.data(), mono.size(), 24000, 48000, 1);
    REQUIRE(up.size() == 480);
    REQUIRE(std::fabs(up[0] - 0.0f) < 1e-5f);
    REQUIRE(std::fabs(up[1] - (0.5f / 240.0f)) < 1e-5f);
    REQUIRE(std::fabs(up[2] - (1.0f / 240.0f)) < 1e-5f);

    // 2. Stereo downsampling 48k -> 24k: channels are not mixed together.
    std::vector<float> stereo(480 * 2);
    for (size_t i = 0; i < 480; ++i) {
        stereo[i * 2 + 0] = 0.25f;
        stereo[i * 2 + 1] = -0.75f;
    }
    const auto down = rustdesk::resample_channels(stereo.data(), stereo.size(), 48000, 24000, 2);
    REQUIRE(down.size() == 240 * 2);
    for (size_t i = 0; i < 240; ++i) {
        REQUIRE(std::fabs(down[i * 2 + 0] - 0.25f) < 1e-5f);
        REQUIRE(std::fabs(down[i * 2 + 1] - (-0.75f)) < 1e-5f);
    }

    // 3. Same rate returns exact copy.
    const auto same = rustdesk::resample_channels(mono.data(), mono.size(), 24000, 24000, 1);
    REQUIRE(same == mono);
}

void test_pulsectl_headless_safe() {
    // In a headless container without PulseAudio, get_pa_sources/monitor must safely return empty.
    const auto sources = rustdesk::platform::get_pa_sources();
    (void)sources;
    const auto mon = rustdesk::platform::get_pa_monitor();
    (void)mon;
    const auto nm = rustdesk::platform::get_pa_source_name("non-existent-device");
    REQUIRE(nm.empty());
}

void test_end_to_end_audio_pipeline() {
    // Isolated XDG_CONFIG_HOME / HOME for the "_pa" IPC socket.
    namespace fs = std::filesystem;
    const fs::path tmp = fs::temp_directory_path() / "cppdesk_test_audio_ipc";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // Clean up old socket/pid files for "_pa".
    const std::string sock_path = hbb_common::ipc_path("_pa");
    fs::remove(sock_path, ec);
#if !defined(_WIN32)
    fs::remove(rustdesk::ipc::get_pid_file("_pa"), ec);
#endif

    // 1. Start a fake "_pa" IPC server (like start_pa() in ui/cm.rs) that
    //    accepts an audio client, reads Config("audio-input"), and sends 3 frames of 20 ms
    //    (24 kHz stereo = 480 frames = 960 floats = 3840 bytes) of a 440 Hz sine wave.
    auto listener = rustdesk::ipc::new_listener("_pa");
    std::atomic<bool> stop_pa{false};
    std::atomic<bool> saw_config{false};
    std::thread pa_server([&]() {
        try {
#if !defined(_WIN32)
            struct pollfd pfd{};
            pfd.fd = listener.fd();
            pfd.events = POLLIN;
            if (::poll(&pfd, 1, 5000) <= 0) {
                return;
            }
#endif
            rustdesk::ipc::Connection conn(listener.next());
            if (auto cfg = conn.next_timeout2(2000); cfg && *cfg) {
                if (const auto* c = (*cfg)->get_if<rustdesk::ipc::Data::Config>()) {
                    if (c->name == "audio-input") {
                        saw_config.store(true);
                    }
                }
            }
            // Generate 20 ms of stereo PCM at 24000 Hz (480 samples/channel * 2 = 960 floats).
            constexpr size_t kFrames = 480;
            std::vector<float> pcm(kFrames * 2);
            for (int f = 0; f < 4; ++f) {
                for (size_t i = 0; i < kFrames; ++i) {
                    const size_t idx = static_cast<size_t>(f) * kFrames + i;
                    const float s = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f *
                                                    static_cast<float>(idx) / 24000.0f);
                    pcm[i * 2 + 0] = s;
                    pcm[i * 2 + 1] = s;
                }
                rustdesk::ipc::Data::RawMessage rm;
                rm.value.resize(pcm.size() * sizeof(float));
                std::memcpy(rm.value.data(), pcm.data(), rm.value.size());
                conn.send(rm);
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
            for (int i = 0; i < 200 && !stop_pa.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        } catch (const std::exception&) {
        }
    });

    // 2. Subscribe to the real audio_service::create() and feed the received
    //    AudioFormat + AudioFrame through the client::AudioHandler!
    auto svc = rustdesk::audio_service::create();
    auto q = std::make_shared<rustdesk::ConnQueue>();
    svc.on_subscribe(rustdesk::ConnInner{7, q});

    rustdesk::AudioHandler client_audio;
    bool got_format = false;
    int got_frames = 0;
    for (int i = 0; i < 60 && (!got_format || got_frames < 3); ++i) {
        auto msg = q->wait_receive(100);
        if (!msg || !*msg) continue;
        if ((*msg)->union_case() == hbb::Message::kMisc &&
            (*msg)->misc().union_case() == hbb::Misc::kAudioFormat) {
            const auto& fmt = (*msg)->misc().audio_format();
            REQUIRE(fmt.sample_rate() == rustdesk::platform::kPaSampleRate);
            REQUIRE(fmt.channels() == 2);
            client_audio.handle_format(fmt);
            got_format = true;
        } else if ((*msg)->union_case() == hbb::Message::kAudioFrame) {
            REQUIRE(!(*msg)->audio_frame().data().empty());
            client_audio.handle_frame((*msg)->audio_frame(), true);
            ++got_frames;
        }
    }

    svc.on_unsubscribe(7);
    stop_pa.store(true);
    svc.join();
    if (pa_server.joinable()) pa_server.join();
    client_audio.stop();

    fs::remove(sock_path, ec);
#if !defined(_WIN32)
    fs::remove(rustdesk::ipc::get_pid_file("_pa"), ec);
#endif
    fs::remove_all(tmp, ec);

    REQUIRE(saw_config.load());
    REQUIRE(got_format);
    REQUIRE(got_frames >= 3);

    // If there is no live PulseAudio daemon (headless CI), the decoded PCM remains in the buffer —
    // verify that the audio signal was actually decoded with non-zero energy!
    if (!client_audio.playback_active()) {
        const auto decoded = client_audio.take_decoded_pcm();
        REQUIRE(decoded.size() >= 480 * 2 * 3);
        double energy = 0.0;
        for (float v : decoded) energy += static_cast<double>(v) * v;
        REQUIRE(energy > 1.0);
    }
}

}  // namespace

int main() {
    try {
        test_opus_strings_ascii();
        test_opus_encode_decode_and_ctls();
        test_opus_repacketizer();
        test_resample_channels();
        test_pulsectl_headless_safe();
        test_end_to_end_audio_pipeline();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_audio exception: %s\n", e.what());
        return 1;
    }
    std::cout << "test_audio: all checks passed\n";
    return 0;
}
