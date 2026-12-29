// SPDX-License-Identifier: AGPL-3.0-only
// audio_playback.cpp — C++20 implementation of modern src/client/audio_handler.rs
// (Opus decoding, soft-clipping, RMS metering, and playback state recovery).
#include <rustdesk/client/client.hpp>

#include <magnum_opus/opus.hpp>

#include <atomic>
#include <cmath>
#include <mutex>

namespace rustdesk::client {

struct ClientAudioHandler::Impl {
    mutable std::mutex mu;
    uint32_t sample_rate = 48000;
    uint32_t channels = 2;
    std::unique_ptr<magnum_opus::Decoder> decoder;
    std::unique_ptr<magnum_opus::SoftClip> soft_clip;
    std::atomic<uint64_t> frames_decoded{0};
    std::atomic<double> last_rms{0.0};

    void init_locked() {
        const auto ch =
            (channels == 1) ? magnum_opus::Channels::Mono : magnum_opus::Channels::Stereo;
        decoder = std::make_unique<magnum_opus::Decoder>(
            magnum_opus::Decoder::create(sample_rate, ch));
        soft_clip = std::make_unique<magnum_opus::SoftClip>(ch);
    }
};

ClientAudioHandler::ClientAudioHandler() : impl_(std::make_unique<Impl>()) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->init_locked();
}

ClientAudioHandler::~ClientAudioHandler() = default;

void ClientAudioHandler::configure(uint32_t sample_rate, uint32_t channels) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    const uint32_t sr = (sample_rate == 0) ? 48000u : sample_rate;
    const uint32_t ch = (channels == 1) ? 1u : 2u;
    if (impl_->sample_rate == sr && impl_->channels == ch && impl_->decoder) return;
    impl_->sample_rate = sr;
    impl_->channels = ch;
    impl_->init_locked();
}

std::vector<float> ClientAudioHandler::decode_packet(const uint8_t* data, size_t len) {
    if (!data || len == 0) return {};
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (!impl_->decoder) impl_->init_locked();

    // Maximum Opus frame duration is 120ms (5760 samples/ch @ 48 kHz).
    const size_t max_frames = (impl_->sample_rate * 120u) / 1000u;
    std::vector<float> pcm(max_frames * impl_->channels, 0.0f);
    try {
        const size_t decoded_frames =
            impl_->decoder->decode_float(data, len, pcm.data(), pcm.size(), /*fec=*/false);
        pcm.resize(decoded_frames * impl_->channels);
        if (!pcm.empty() && impl_->soft_clip) {
            impl_->soft_clip->apply(pcm.data(), decoded_frames);
        }
        double sum_sq = 0.0;
        for (float s : pcm) sum_sq += static_cast<double>(s) * static_cast<double>(s);
        const double rms = pcm.empty() ? 0.0 : std::sqrt(sum_sq / static_cast<double>(pcm.size()));
        impl_->last_rms.store(rms, std::memory_order_release);
        impl_->frames_decoded.fetch_add(1, std::memory_order_acq_rel);
        return pcm;
    } catch (...) {
        return {};
    }
}

uint32_t ClientAudioHandler::sample_rate() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->sample_rate;
}

uint32_t ClientAudioHandler::channels() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->channels;
}

uint64_t ClientAudioHandler::frames_decoded() const {
    return impl_->frames_decoded.load(std::memory_order_acquire);
}

double ClientAudioHandler::last_rms() const {
    return impl_->last_rms.load(std::memory_order_acquire);
}

}  // namespace rustdesk::client
