// SPDX-License-Identifier: AGPL-3.0-only
// services.cpp — C++20 implementation of modern server services
// (DisplayService, VideoService, AudioService, InputService, ClipboardService, PrinterService).
#include <rustdesk/server/services.hpp>

#include <hbb_common/compress.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>

namespace rustdesk::server {

// --- DisplayService ----------------------------------------------------------

DisplayService::DisplayService() = default;

void DisplayService::set_override_displays(std::vector<HostDisplay> displays) {
    std::lock_guard<std::mutex> lk(mu_);
    override_displays_ = std::move(displays);
}

std::vector<HostDisplay> DisplayService::enumerate_displays() const {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!override_displays_.empty()) return override_displays_;
    }
    std::vector<HostDisplay> out;
    try {
        const auto all = scrap::Display::all();
        for (size_t i = 0; i < all.size(); ++i) {
            HostDisplay d;
            d.index = static_cast<int32_t>(i);
            const auto [ox, oy] = all[i].origin();
            d.x = static_cast<int32_t>(ox);
            d.y = static_cast<int32_t>(oy);
            d.width = static_cast<int32_t>(all[i].width());
            d.height = static_cast<int32_t>(all[i].height());
            d.name = all[i].name();
            d.primary = all[i].is_primary();
            d.online = all[i].is_online();
            d.scale = 1.0;
            out.push_back(std::move(d));
        }
    } catch (...) {
    }
    if (out.empty()) {
        // Check DRM/KMS displays before synthetic fallback.
        const auto drms = scrap::enumerate_drm_displays();
        for (size_t i = 0; i < drms.size(); ++i) {
            HostDisplay d;
            d.index = static_cast<int32_t>(i);
            d.x = drms[i].x;
            d.y = drms[i].y;
            d.width = static_cast<int32_t>(drms[i].width);
            d.height = static_cast<int32_t>(drms[i].height);
            d.name = drms[i].name;
            d.primary = (i == 0);
            d.online = true;
            out.push_back(std::move(d));
        }
    }
    if (out.empty()) {
        HostDisplay fallback;
        fallback.index = 0;
        fallback.width = 1280;
        fallback.height = 720;
        fallback.name = "Virtual-0";
        fallback.primary = true;
        fallback.online = true;
        out.push_back(std::move(fallback));
    }
    return out;
}

hbb::PeerInfo DisplayService::build_peer_info(const std::string& version,
                                              int32_t current_display) const {
    hbb::PeerInfo pi;
    pi.set_username(platform::get_active_username());
    pi.set_hostname(platform::get_hostname());
    pi.set_platform(platform::get_platform_name());
    pi.set_version(version);
    pi.set_current_display(current_display);

    const auto displays = enumerate_displays();
    for (const auto& d : displays) {
        auto* di = pi.add_displays();
        di->set_x(d.x);
        di->set_y(d.y);
        di->set_width(d.width);
        di->set_height(d.height);
        di->set_name(d.name);
        di->set_online(d.online);
        di->set_scale(d.scale);
    }

    auto* feat = pi.mutable_features();
    feat->set_privacy_mode(true);
    feat->set_terminal(true);
    feat->set_port_forward_mux(true);

    const auto ff = scrap::probe_ffmpeg_codecs();
    auto* enc = pi.mutable_encoding();
    enc->set_vp8(true);
    enc->set_av1(true);
    enc->set_h264(ff.h264_encode);
    enc->set_h265(ff.h265_encode);
    auto* i444 = enc->mutable_i444();
    i444->set_vp9(true);
    i444->set_av1(true);
    return pi;
}

std::optional<hbb::SwitchDisplay> DisplayService::build_switch_display(int32_t display_idx) const {
    const auto displays = enumerate_displays();
    if (display_idx < 0 || static_cast<size_t>(display_idx) >= displays.size()) {
        return std::nullopt;
    }
    const auto& d = displays[static_cast<size_t>(display_idx)];
    hbb::SwitchDisplay sd;
    sd.set_display(display_idx);
    sd.set_x(d.x);
    sd.set_y(d.y);
    sd.set_width(d.width);
    sd.set_height(d.height);
    return sd;
}

// --- VideoService ------------------------------------------------------------

struct VideoService::Impl {
    struct Subscriber {
        int32_t conn_id = 0;
        int32_t display_idx = 0;
        scrap::CodecFormat codec = scrap::CodecFormat::VP9;
        VideoFrameSinkFn sink;
        bool need_keyframe = true;
        uint64_t last_cursor_id = 0;
        int32_t last_cursor_x = -1;
        int32_t last_cursor_y = -1;
        // Per-subscriber encoder lazily initialized for (width, height, codec).
        uint32_t enc_w = 0;
        uint32_t enc_h = 0;
        std::unique_ptr<scrap::Encoder> vpx_enc;
        std::unique_ptr<scrap::AomEncoder> aom_enc;
        std::unique_ptr<scrap::FfmpegEncoder> ff_enc;
    };

    FrameSourceFn custom_source;
    mutable std::mutex mu;
    std::unordered_map<int32_t, std::unique_ptr<Subscriber>> subs;
    std::unordered_map<uint64_t, hbb::CursorData> cursor_cache;
    int64_t pts_counter = 0;
    std::atomic<bool> running{false};
    std::thread pump_thread;

    std::optional<RawBgraFrame> grab_frame(int32_t display_idx) const {
        if (custom_source) return custom_source(display_idx);
        try {
            const auto all = scrap::Display::all();
            if (all.empty()) return std::nullopt;
            const size_t idx =
                (display_idx >= 0 && static_cast<size_t>(display_idx) < all.size())
                    ? static_cast<size_t>(display_idx)
                    : 0;
            scrap::Capturer cap(all[idx], /*use_yuv=*/false);
            const auto fv = cap.frame(50);
            if (fv.empty()) return std::nullopt;
            RawBgraFrame f;
            f.width = static_cast<uint32_t>(cap.width());
            f.height = static_cast<uint32_t>(cap.height());
            f.bgra.assign(fv.data, fv.data + fv.size);
            return f;
        } catch (...) {
            return std::nullopt;
        }
    }

    void ensure_encoder(Subscriber& sub, uint32_t w, uint32_t h, uint32_t bitrate_kbps) {
        if (sub.enc_w == w && sub.enc_h == h &&
            (sub.vpx_enc || sub.aom_enc || sub.ff_enc)) {
            return;
        }
        sub.vpx_enc.reset();
        sub.aom_enc.reset();
        sub.ff_enc.reset();
        sub.enc_w = w;
        sub.enc_h = h;
        sub.need_keyframe = true;

        if (sub.codec == scrap::CodecFormat::AV1) {
            scrap::AomEncoderConfig cfg;
            cfg.width = w;
            cfg.height = h;
            cfg.quality = 0.65f;
            cfg.threads = 2;
            sub.aom_enc = std::make_unique<scrap::AomEncoder>(cfg);
        } else if (sub.codec == scrap::CodecFormat::H264 ||
                   sub.codec == scrap::CodecFormat::H265) {
            try {
                sub.ff_enc = std::make_unique<scrap::FfmpegEncoder>(
                    sub.codec, w, h, bitrate_kbps, 30, 2);
            } catch (...) {
                // Fallback to VP9 if H264/H265 encoder unavailable on runner.
                sub.codec = scrap::CodecFormat::VP9;
            }
        }
        if (!sub.aom_enc && !sub.ff_enc) {
            scrap::Config cfg;
            cfg.width = w;
            cfg.height = h;
            cfg.bitrate = bitrate_kbps;
            cfg.codec = (sub.codec == scrap::CodecFormat::VP8) ? scrap::VideoCodecId::VP8
                                                               : scrap::VideoCodecId::VP9;
            sub.vpx_enc = std::make_unique<scrap::Encoder>(cfg, 2);
        }
    }
};

VideoService::VideoService(FrameSourceFn custom_source) : impl_(std::make_unique<Impl>()) {
    impl_->custom_source = std::move(custom_source);
}

VideoService::~VideoService() { stop(); }

void VideoService::add_subscriber(int32_t conn_id, int32_t display_idx, scrap::CodecFormat codec,
                                  ImageQualityPreset quality, uint32_t fps, VideoFrameSinkFn sink) {
    qos_.add_user(conn_id, quality, fps);
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto sub = std::make_unique<Impl::Subscriber>();
    sub->conn_id = conn_id;
    sub->display_idx = display_idx;
    sub->codec = codec;
    sub->sink = std::move(sink);
    sub->need_keyframe = true;
    impl_->subs[conn_id] = std::move(sub);
}

void VideoService::remove_subscriber(int32_t conn_id) {
    qos_.remove_user(conn_id);
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->subs.erase(conn_id);
}

void VideoService::switch_display(int32_t conn_id, int32_t display_idx) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto it = impl_->subs.find(conn_id);
    if (it != impl_->subs.end()) {
        it->second->display_idx = display_idx;
        it->second->enc_w = 0;
        it->second->enc_h = 0;
        it->second->need_keyframe = true;
    }
}

void VideoService::request_keyframe(int32_t conn_id) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto it = impl_->subs.find(conn_id);
    if (it != impl_->subs.end()) {
        it->second->need_keyframe = true;
    }
}

void VideoService::on_delay_sample(int32_t conn_id, uint32_t delay_ms) {
    qos_.on_user_delay_sample(conn_id, delay_ms);
}

void VideoService::on_input_activity() { qos_.on_user_input_activity(); }

size_t VideoService::pump_once() {
    std::vector<std::pair<int32_t, hbb::Message>> to_send;
    std::vector<std::pair<int32_t, VideoFrameSinkFn>> sinks;
    size_t sent_frames = 0;

    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (impl_->subs.empty()) return 0;

        // Grab each referenced display once per tick.
        std::unordered_map<int32_t, RawBgraFrame> grabbed;
        std::unordered_map<int32_t, std::vector<uint8_t>> i420_cache;
        const auto qsnap = qos_.snapshot();
        const int64_t pts = impl_->pts_counter++;

        const auto cur_pos = platform::get_cursor_pos();
        const auto cur_img = platform::get_cursor_data();
        if (cur_img.has_value() && cur_img->id != 0) {
            hbb::CursorData cd;
            cd.set_id(cur_img->id);
            cd.set_hotx(cur_img->hotx);
            cd.set_hoty(cur_img->hoty);
            cd.set_width(cur_img->width);
            cd.set_height(cur_img->height);
            cd.set_colors(cur_img->rgba.data(), cur_img->rgba.size());
            impl_->cursor_cache[cur_img->id] = std::move(cd);
        }

        for (auto& [cid, sub] : impl_->subs) {
            if (!sub->sink) continue;
            auto git = grabbed.find(sub->display_idx);
            if (git == grabbed.end()) {
                auto f = impl_->grab_frame(sub->display_idx);
                if (!f.has_value() || f->width == 0 || f->height == 0) continue;
                git = grabbed.emplace(sub->display_idx, std::move(*f)).first;
                std::vector<uint8_t> i420;
                scrap::bgra_to_i420(git->second.width, git->second.height, git->second.bgra, i420);
                i420_cache.emplace(sub->display_idx, std::move(i420));
            }
            const auto& raw = git->second;
            const auto& i420 = i420_cache.at(sub->display_idx);
            qos_.set_resolution(raw.width, raw.height);
            impl_->ensure_encoder(*sub, raw.width, raw.height, qsnap.effective_bitrate_kbps);

            hbb::Message msg;
            auto* vf = msg.mutable_video_frame();
            vf->set_display(sub->display_idx);
            size_t total_bytes = 0;
            bool got_key = false;

            if (sub->aom_enc) {
                auto pkts = sub->aom_enc->encode(pts, i420.data(), i420.size(), sub->need_keyframe);
                auto* av1s = vf->mutable_av1s();
                for (const auto& p : pkts) {
                    auto* ef = av1s->add_frames();
                    ef->set_data(p.data.data(), p.data.size());
                    ef->set_key(p.key);
                    ef->set_pts(p.pts);
                    total_bytes += p.data.size();
                    got_key = got_key || p.key;
                }
            } else if (sub->ff_enc) {
                auto pkts =
                    sub->ff_enc->encode_i420(pts, i420.data(), i420.size(), sub->need_keyframe);
                auto* list = (sub->codec == scrap::CodecFormat::H265) ? vf->mutable_h265s()
                                                                      : vf->mutable_h264s();
                for (const auto& p : pkts) {
                    auto* ef = list->add_frames();
                    ef->set_data(p.data.data(), p.data.size());
                    ef->set_key(p.key);
                    ef->set_pts(p.pts);
                    total_bytes += p.data.size();
                    got_key = got_key || p.key;
                }
            } else if (sub->vpx_enc) {
                auto pkts = sub->vpx_enc->encode(pts, i420);
                auto* list = (sub->codec == scrap::CodecFormat::VP8) ? vf->mutable_vp8s()
                                                                     : vf->mutable_vp9s();
                for (const auto& p : pkts) {
                    auto* ef = list->add_frames();
                    ef->set_data(p.data.data(), p.data.size());
                    ef->set_key(p.key);
                    ef->set_pts(p.pts);
                    total_bytes += p.data.size();
                    got_key = got_key || p.key;
                }
            }

            if (total_bytes > 0) {
                sub->need_keyframe = false;
                qos_.on_frame_encoded(total_bytes, got_key);
                to_send.emplace_back(cid, std::move(msg));
                sinks.emplace_back(cid, sub->sink);
                ++sent_frames;
            }

            if (cur_pos.has_value() &&
                (cur_pos->x != sub->last_cursor_x || cur_pos->y != sub->last_cursor_y)) {
                sub->last_cursor_x = cur_pos->x;
                sub->last_cursor_y = cur_pos->y;
                hbb::Message cmsg;
                cmsg.mutable_cursor_position()->set_x(cur_pos->x);
                cmsg.mutable_cursor_position()->set_y(cur_pos->y);
                to_send.emplace_back(cid, std::move(cmsg));
                sinks.emplace_back(cid, sub->sink);
            }
            if (cur_img.has_value() && cur_img->id != 0 && cur_img->id != sub->last_cursor_id) {
                sub->last_cursor_id = cur_img->id;
                hbb::Message cmsg;
                *cmsg.mutable_cursor_data() = impl_->cursor_cache[cur_img->id];
                to_send.emplace_back(cid, std::move(cmsg));
                sinks.emplace_back(cid, sub->sink);
            }
        }
    }

    for (size_t i = 0; i < to_send.size(); ++i) {
        if (sinks[i].second) sinks[i].second(to_send[i].first, to_send[i].second);
    }
    return sent_frames;
}

void VideoService::start() {
    if (impl_->running.exchange(true, std::memory_order_acq_rel)) return;
    impl_->pump_thread = std::thread([this]() {
        while (impl_->running.load(std::memory_order_acquire)) {
            (void)pump_once();
            const uint32_t ms = qos_.frame_interval_ms();
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        }
    });
}

void VideoService::stop() {
    impl_->running.store(false, std::memory_order_release);
    if (impl_->pump_thread.joinable()) impl_->pump_thread.join();
}

bool VideoService::is_running() const { return impl_->running.load(std::memory_order_acquire); }

std::optional<RawBgraFrame> VideoService::capture_screenshot(int32_t display_idx) const {
    return impl_->grab_frame(display_idx);
}

std::optional<hbb::CursorData> VideoService::cached_cursor_data(uint64_t id) const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto it = impl_->cursor_cache.find(id);
    if (it == impl_->cursor_cache.end()) return std::nullopt;
    return it->second;
}

void VideoService::cache_cursor_data(const hbb::CursorData& cd) {
    if (cd.id() == 0) return;
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->cursor_cache[cd.id()] = cd;
}

// --- AudioService ------------------------------------------------------------

struct AudioService::Impl {
    uint32_t sample_rate = 48000;
    uint32_t channels = 2;
    std::unique_ptr<magnum_opus::Encoder> encoder;
    std::vector<float> pcm_ring;
    mutable std::mutex mu;
    std::unordered_map<int32_t, AudioFrameSinkFn> subs;

    Impl(uint32_t sr, uint32_t ch) : sample_rate(sr), channels(ch) {
        encoder = std::make_unique<magnum_opus::Encoder>(magnum_opus::Encoder::create(
            sr, ch == 1 ? magnum_opus::Channels::Mono : magnum_opus::Channels::Stereo,
            magnum_opus::Application::LowDelay));
    }
};

AudioService::AudioService(uint32_t sample_rate, uint32_t channels)
    : impl_(std::make_unique<Impl>(sample_rate, channels)) {}

AudioService::~AudioService() = default;

void AudioService::add_subscriber(int32_t conn_id, AudioFrameSinkFn sink) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->subs[conn_id] = std::move(sink);
}

void AudioService::remove_subscriber(int32_t conn_id) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->subs.erase(conn_id);
}

size_t AudioService::push_pcm_float(const float* samples, size_t frames_per_channel,
                                    uint32_t in_rate, uint32_t in_channels) {
    if (!samples || frames_per_channel == 0) return 0;

    std::vector<float> converted(samples, samples + frames_per_channel * in_channels);
    if (in_channels != impl_->channels) {
        converted = rustdesk::audio::audio_rechannel(
            converted, in_rate, in_rate, static_cast<uint16_t>(in_channels),
            static_cast<uint16_t>(impl_->channels));
    }
    if (in_rate != impl_->sample_rate) {
        rustdesk::audio::AudioResampler rs(
            rustdesk::audio::AudioResamplerConfig{in_rate, impl_->sample_rate,
                                                  static_cast<uint16_t>(impl_->channels)});
        converted = rs.process(converted);
    }

    std::vector<std::vector<uint8_t>> encoded_packets;
    std::vector<std::pair<int32_t, AudioFrameSinkFn>> sinks;

    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (impl_->subs.empty()) return 0;
        impl_->pcm_ring.insert(impl_->pcm_ring.end(), converted.begin(), converted.end());

        // 20ms Opus frame size (e.g. 960 samples/ch @ 48 kHz)
        const size_t frame_samples = (impl_->sample_rate / 50u) * impl_->channels;
        while (impl_->pcm_ring.size() >= frame_samples) {
            auto pkt = impl_->encoder->encode_vec_float(impl_->pcm_ring.data(), frame_samples, 4000);
            impl_->pcm_ring.erase(impl_->pcm_ring.begin(),
                                  impl_->pcm_ring.begin() +
                                      static_cast<std::ptrdiff_t>(frame_samples));
            if (!pkt.empty()) encoded_packets.push_back(std::move(pkt));
        }
        for (const auto& [cid, fn] : impl_->subs) sinks.emplace_back(cid, fn);
    }

    for (const auto& pkt : encoded_packets) {
        hbb::Message msg;
        msg.mutable_audio_frame()->set_data(pkt.data(), pkt.size());
        for (const auto& [cid, fn] : sinks) {
            if (fn) fn(cid, msg);
        }
    }
    return encoded_packets.size();
}

hbb::AudioFormat AudioService::format_proto() const {
    hbb::AudioFormat fmt;
    fmt.set_sample_rate(impl_->sample_rate);
    fmt.set_channels(impl_->channels);
    return fmt;
}

size_t AudioService::subscriber_count() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->subs.size();
}

// --- InputService ------------------------------------------------------------

struct InputService::Impl {
    mutable std::mutex mu;
    bool dry_run = false;
    bool input_blocked = false;
    std::unique_ptr<enigo::Enigo> enigo;
    std::unordered_map<int32_t, keyboard::ModifierState> mod_states;
    std::atomic<uint64_t> mouse_count{0};
    std::atomic<uint64_t> key_count{0};

    enigo::Enigo* ensure_enigo_locked() {
        if (dry_run) return nullptr;
        if (!enigo) {
            try {
                enigo = std::make_unique<enigo::Enigo>();
            } catch (...) {
                dry_run = true;
                return nullptr;
            }
        }
        return enigo.get();
    }
};

InputService::InputService() : impl_(std::make_unique<Impl>()) {}
InputService::~InputService() = default;

void InputService::set_dry_run(bool dry_run) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->dry_run = dry_run;
}

void InputService::set_input_blocked(bool blocked) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->input_blocked = blocked;
}

bool InputService::is_input_blocked() const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    return impl_->input_blocked;
}

bool InputService::handle_mouse_event(int32_t /*conn_id*/, const hbb::MouseEvent& ev,
                                      bool allowed) {
    if (!allowed) return false;
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->input_blocked) return false;
    ++impl_->mouse_count;

    enigo::Enigo* e = impl_->ensure_enigo_locked();
    if (!e) return true;

    const int32_t type = ev.mask() & 0x07;
    const int32_t btn_bits = (ev.mask() >> 3) & 0x1F;
    auto map_btn = [](int32_t b) -> enigo::MouseButton {
        switch (b) {
            case 2: return enigo::MouseButton::Right;
            case 4: return enigo::MouseButton::Middle;
            case 8: return enigo::MouseButton::Back;
            case 16: return enigo::MouseButton::Forward;
            default: return enigo::MouseButton::Left;
        }
    };

    if (type == 0) {
        e->mouse_move_to(ev.x(), ev.y());
    } else if (type == 1) {
        e->mouse_down(map_btn(btn_bits));
    } else if (type == 2) {
        e->mouse_up(map_btn(btn_bits));
    } else if (type == 3) {
        if (ev.x() != 0) e->mouse_scroll_x(ev.x());
        if (ev.y() != 0) e->mouse_scroll_y(ev.y());
    }
    return true;
}

bool InputService::handle_key_event(int32_t conn_id, const hbb::KeyEvent& ev, bool allowed) {
    if (!allowed) return false;
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (impl_->input_blocked) return false;
    ++impl_->key_count;
    impl_->mod_states[conn_id].on_key_event(ev);

    enigo::Enigo* e = impl_->ensure_enigo_locked();
    if (!e) return true;

    if (ev.has_chr() && ev.chr() < 128) {
        const auto k = enigo::Key::layout(static_cast<char>(ev.chr()));
        if (ev.press()) e->key_click(k);
        else if (ev.down()) e->key_down(k);
        else e->key_up(k);
    } else if (ev.has_control_key()) {
        enigo::Key k(enigo::KeyKind::Space);
        switch (ev.control_key()) {
            case hbb::ControlKey::Return: k = enigo::Key(enigo::KeyKind::Return); break;
            case hbb::ControlKey::Tab: k = enigo::Key(enigo::KeyKind::Tab); break;
            case hbb::ControlKey::Escape: k = enigo::Key(enigo::KeyKind::Escape); break;
            case hbb::ControlKey::Backspace: k = enigo::Key(enigo::KeyKind::Backspace); break;
            case hbb::ControlKey::Shift: k = enigo::Key(enigo::KeyKind::Shift); break;
            case hbb::ControlKey::Control: k = enigo::Key(enigo::KeyKind::Control); break;
            case hbb::ControlKey::Alt: k = enigo::Key(enigo::KeyKind::Alt); break;
            case hbb::ControlKey::Meta: k = enigo::Key(enigo::KeyKind::Meta); break;
            case hbb::ControlKey::Delete: k = enigo::Key(enigo::KeyKind::Delete); break;
            case hbb::ControlKey::Home: k = enigo::Key(enigo::KeyKind::Home); break;
            case hbb::ControlKey::End: k = enigo::Key(enigo::KeyKind::End); break;
            case hbb::ControlKey::PageUp: k = enigo::Key(enigo::KeyKind::PageUp); break;
            case hbb::ControlKey::PageDown: k = enigo::Key(enigo::KeyKind::PageDown); break;
            case hbb::ControlKey::UpArrow: k = enigo::Key(enigo::KeyKind::UpArrow); break;
            case hbb::ControlKey::DownArrow: k = enigo::Key(enigo::KeyKind::DownArrow); break;
            case hbb::ControlKey::LeftArrow: k = enigo::Key(enigo::KeyKind::LeftArrow); break;
            case hbb::ControlKey::RightArrow: k = enigo::Key(enigo::KeyKind::RightArrow); break;
            case hbb::ControlKey::CapsLock: k = enigo::Key(enigo::KeyKind::CapsLock); break;
            case hbb::ControlKey::F1: k = enigo::Key(enigo::KeyKind::F1); break;
            case hbb::ControlKey::F2: k = enigo::Key(enigo::KeyKind::F2); break;
            case hbb::ControlKey::F3: k = enigo::Key(enigo::KeyKind::F3); break;
            case hbb::ControlKey::F4: k = enigo::Key(enigo::KeyKind::F4); break;
            case hbb::ControlKey::F5: k = enigo::Key(enigo::KeyKind::F5); break;
            case hbb::ControlKey::F6: k = enigo::Key(enigo::KeyKind::F6); break;
            case hbb::ControlKey::F7: k = enigo::Key(enigo::KeyKind::F7); break;
            case hbb::ControlKey::F8: k = enigo::Key(enigo::KeyKind::F8); break;
            case hbb::ControlKey::F9: k = enigo::Key(enigo::KeyKind::F9); break;
            case hbb::ControlKey::F10: k = enigo::Key(enigo::KeyKind::F10); break;
            case hbb::ControlKey::F11: k = enigo::Key(enigo::KeyKind::F11); break;
            case hbb::ControlKey::F12: k = enigo::Key(enigo::KeyKind::F12); break;
            default: break;
        }
        if (ev.press()) e->key_click(k);
        else if (ev.down()) e->key_down(k);
        else e->key_up(k);
    }
    return true;
}

void InputService::on_connection_closed(int32_t conn_id) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    auto it = impl_->mod_states.find(conn_id);
    if (it == impl_->mod_states.end()) return;
    const auto releases = it->second.release_all();
    impl_->mod_states.erase(it);
    enigo::Enigo* e = impl_->ensure_enigo_locked();
    if (!e) return;
    for (const auto& r : releases) {
        if (r.has_chr() && r.chr() < 128) {
            e->key_up(enigo::Key::layout(static_cast<char>(r.chr())));
        }
    }
}

uint64_t InputService::mouse_events_processed() const {
    return impl_->mouse_count.load(std::memory_order_acquire);
}

uint64_t InputService::key_events_processed() const {
    return impl_->key_count.load(std::memory_order_acquire);
}

// --- ClipboardService --------------------------------------------------------

ClipboardService::ClipboardService() = default;
ClipboardService::~ClipboardService() = default;

bool ClipboardService::apply_remote_clipboard(int32_t /*from_conn_id*/, const hbb::Clipboard& cb) {
    std::vector<uint8_t> raw(cb.content().begin(), cb.content().end());
    if (cb.compress() && !raw.empty()) {
        raw = hbb_common::decompress(raw);
    }
    clipboard::ClipboardContent item;
    item.data = std::move(raw);
    item.width = static_cast<uint32_t>(std::max(0, cb.width()));
    item.height = static_cast<uint32_t>(std::max(0, cb.height()));
    item.special_name = cb.special_name();
    switch (cb.format()) {
        case hbb::ClipboardFormat::Text: item.format = clipboard::ClipboardFormat::Text; break;
        case hbb::ClipboardFormat::Rtf: item.format = clipboard::ClipboardFormat::Rtf; break;
        case hbb::ClipboardFormat::Html: item.format = clipboard::ClipboardFormat::Html; break;
        case hbb::ClipboardFormat::ImageRgba:
            item.format = clipboard::ClipboardFormat::ImageRgba;
            break;
        case hbb::ClipboardFormat::ImagePng:
            item.format = clipboard::ClipboardFormat::ImagePng;
            break;
        default: item.format = clipboard::ClipboardFormat::Special; break;
    }
    std::lock_guard<std::mutex> lk(mu_);
    last_applied_hash_.assign(item.data.begin(), item.data.end());
    return sys_.set_contents({item});
}

bool ClipboardService::apply_remote_multi_clipboard(int32_t from_conn_id,
                                                    const hbb::MultiClipboards& multi) {
    bool ok = false;
    for (int i = 0; i < multi.clipboards_size(); ++i) {
        ok = apply_remote_clipboard(from_conn_id, multi.clipboards(i)) || ok;
    }
    return ok;
}

std::optional<hbb::Clipboard> ClipboardService::read_local_clipboard(bool compress_large) const {
    std::lock_guard<std::mutex> lk(mu_);
    const auto items = sys_.get_contents();
    if (items.empty()) return std::nullopt;
    const auto& first = items.front();
    hbb::Clipboard cb;
    switch (first.format) {
        case clipboard::ClipboardFormat::Text: cb.set_format(hbb::ClipboardFormat::Text); break;
        case clipboard::ClipboardFormat::Rtf: cb.set_format(hbb::ClipboardFormat::Rtf); break;
        case clipboard::ClipboardFormat::Html: cb.set_format(hbb::ClipboardFormat::Html); break;
        case clipboard::ClipboardFormat::ImageRgba:
            cb.set_format(hbb::ClipboardFormat::ImageRgba);
            break;
        case clipboard::ClipboardFormat::ImagePng:
            cb.set_format(hbb::ClipboardFormat::ImagePng);
            break;
        default:
            cb.set_format(hbb::ClipboardFormat::Special);
            cb.set_special_name(first.special_name);
            break;
    }
    cb.set_width(static_cast<int32_t>(first.width));
    cb.set_height(static_cast<int32_t>(first.height));
    if (compress_large && first.data.size() >= 512) {
        const auto compressed = hbb_common::compress(first.data);
        cb.set_compress(true);
        cb.set_content(compressed.data(), compressed.size());
    } else {
        cb.set_compress(false);
        cb.set_content(first.data.data(), first.data.size());
    }
    return cb;
}

void ClipboardService::handle_cliprdr(int32_t conn_id, const clipboard::ClipboardFile& msg) {
    std::lock_guard<std::mutex> lk(mu_);
    file_ctx_.server_clip_file(conn_id, msg);
}

// --- PrinterService ----------------------------------------------------------

PrinterService::PrinterService(const std::filesystem::path& spool_dir) : spooler_(spool_dir) {}

std::optional<remote_printer::SpooledJob> PrinterService::handle_print_data(
    const std::string& job_name, const std::string& target_printer,
    const std::vector<uint8_t>& pdf_bytes, bool dry_run) {
    if (pdf_bytes.empty()) return std::nullopt;
    auto job = spooler_.spool_pdf(target_printer, job_name, pdf_bytes);
    if (!dry_run) {
        remote_printer::CupsCommandSubmitter submitter(/*execute_enabled=*/true);
        const auto res = submitter.submit(job);
        if (res.success) {
            spooler_.mark_submitted(job.job_id, res.cups_job_uri);
            job.submitted = true;
            job.cups_job_uri = res.cups_job_uri;
            job.status = "submitted";
        }
    }
    return job;
}

}  // namespace rustdesk::server
