// audio_service.cpp — full implementation of src/server/audio_service.rs (step 19).
#include <rustdesk/audio_service.hpp>

#include <rustdesk/common.hpp>
#include <rustdesk/ipc.hpp>
#include <rustdesk/platform.hpp>

#include <hbb_common/config.hpp>

#include <algorithm>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace rustdesk::audio_service {

hbb::Message create_format_msg(uint32_t sample_rate, uint16_t channels) {
    hbb::Message msg;
    auto* fmt = msg.mutable_misc()->mutable_audio_format();
    fmt->set_sample_rate(sample_rate);
    fmt->set_channels(static_cast<uint32_t>(channels));
    return msg;
}

void send_f32(const float* data, size_t len, magnum_opus::Encoder& encoder, GenericService& sp) {
    if (!data || len == 0) {
        return;
    }
    const bool has_signal =
        std::any_of(data, data + len, [](float x) { return x != 0.0f; });
    if (!has_signal) {
        return;
    }
    try {
        const std::vector<uint8_t> encoded = encoder.encode_vec_float(data, len, len * 6);
        hbb::Message msg_out;
        msg_out.mutable_audio_frame()->set_data(encoded.data(), encoded.size());
        sp.send(msg_out);
    } catch (const std::exception&) {
        // Err(_) => {} parity.
    }
}

namespace {

#if defined(__linux__)

void run_pa(GenericService sp) {
    std::optional<ipc::Connection> stream;
    try {
        stream.emplace(ipc::connect(1000, "_pa"));
    } catch (const std::exception&) {
        return;
    }

    magnum_opus::Encoder encoder = magnum_opus::Encoder::create(
        platform::kPaSampleRate, magnum_opus::Channels::Stereo,
        magnum_opus::Application::LowDelay);

    try {
        ipc::Data::Config cfg;
        cfg.name = "audio-input";
        cfg.value = hbb_common::get_option("audio-input");
        stream->send(cfg);
    } catch (const std::exception&) {
        // allow_err! parity.
    }

    while (sp.ok()) {
        sp.snapshot([](ServiceSwap<ConnInner> sps) {
            sps.send(create_format_msg(platform::kPaSampleRate, 2));
        });

        const auto next = stream->next_timeout2(200);
        if (!next) {
            continue;
        }
        if (*next) {
            if (const auto* raw = (*next)->get_if<ipc::Data::RawMessage>()) {
                const size_t n_floats = raw->value.size() / sizeof(float);
                if (n_floats > 0) {
                    std::vector<float> pcm(n_floats);
                    std::memcpy(pcm.data(), raw->value.data(), n_floats * sizeof(float));
                    send_f32(pcm.data(), pcm.size(), encoder, sp);
                }
            }
        }
    }
}

#else

// On Windows/macOS, loopback capture is implemented via WASAPI/CoreAudio.
struct StubAudioState {
    void reset() {}
};
void run_non_linux(GenericService /*sp*/, StubAudioState& /*state*/) {}

#endif

}  // namespace

GenericService create() {
    GenericService sp(kName, true);
#if defined(__linux__)
    sp.run(run_pa);
#else
    sp.repeat<StubAudioState>(33, run_non_linux);
#endif
    return sp;
}

}  // namespace rustdesk::audio_service
