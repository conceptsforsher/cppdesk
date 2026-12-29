// video_service.cpp — full implementation of src/server/video_service.rs (see video_service.hpp).
#include <rustdesk/video_service.hpp>

#include <scrap/scrap.hpp>

#include <array>
#include <chrono>
#include <climits>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace rustdesk::video_service {
namespace {

using Clock = std::chrono::steady_clock;

inline constexpr int32_t kWaitBaseMs = 17;

std::mutex& current_display_lock() {
    static std::mutex m;
    return m;
}
size_t& current_display_value() {
    static size_t v = SIZE_MAX;  // usize::MAX
    return v;
}
std::mutex& last_active_lock() {
    static std::mutex m;
    return m;
}
Clock::time_point& last_active_value() {
    static Clock::time_point v = Clock::now();
    return v;
}
std::mutex& switch_lock() {
    static std::mutex m;
    return m;
}
bool& switch_value() {
    static bool v = false;
    return v;
}
std::mutex& internal_latencies_lock() {
    static std::mutex m;
    return m;
}
std::unordered_map<int32_t, int64_t>& internal_latencies() {
    static std::unordered_map<int32_t, int64_t> m;
    return m;
}
std::mutex& test_latencies_lock() {
    static std::mutex m;
    return m;
}
std::unordered_map<int32_t, int64_t>& test_latencies() {
    static std::unordered_map<int32_t, int64_t> m;
    return m;
}
std::mutex& image_qualities_lock() {
    static std::mutex m;
    return m;
}
std::unordered_map<int32_t, int32_t>& image_qualities() {
    static std::unordered_map<int32_t, int32_t> m;
    return m;
}

// Standard IEEE 802.3 CRC-32 (crc32fast::Hasher equivalent).
uint32_t crc32_ieee(const uint8_t* data, size_t len) {
    static const std::array<uint32_t, 256> kTable = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc = kTable[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFFu;
}

size_t get_primary() {
    try {
        const auto all = scrap::Display::all();
        for (size_t i = 0; i < all.size(); ++i) {
            if (all[i].is_primary()) {
                return i;
            }
        }
    } catch (const std::exception&) {
    }
    return 0;
}

std::tuple<size_t, size_t, scrap::Display> get_current_display() {
    size_t current = SIZE_MAX;
    {
        std::lock_guard<std::mutex> l(current_display_lock());
        current = current_display_value();
    }
    auto displays = scrap::Display::all();
    if (displays.empty()) {
        throw std::runtime_error("No displays");
    }
    const size_t n = displays.size();
    if (current >= n) {
        current = 0;
        for (size_t i = 0; i < n; ++i) {
            if (displays[i].is_primary()) {
                current = i;
                break;
            }
        }
        std::lock_guard<std::mutex> l(current_display_lock());
        current_display_value() = current;
    }
    scrap::Display chosen = std::move(displays[current]);
    return {n, current, std::move(chosen)};
}

void update_latency(int32_t id, int64_t latency, std::unordered_map<int32_t, int64_t>& latencies) {
    if (latency <= 0) {
        latencies.erase(id);
    } else {
        latencies[id] = latency;
    }
}

hbb::VP9 create_frame(const scrap::EncodeFrame& frame) {
    hbb::VP9 vp9;
    vp9.set_data(frame.data.data(), frame.data.size());
    vp9.set_key(frame.key);
    vp9.set_pts(frame.pts);
    return vp9;
}

hbb::Message create_msg(std::vector<hbb::VP9> vp9s) {
    hbb::Message msg_out;
    hbb::VP9s* batch = msg_out.mutable_video_frame()->mutable_vp9s();
    for (auto& f : vp9s) {
        *batch->add_frames() = std::move(f);
    }
    return msg_out;
}

void handle_one_frame(GenericService& sp, const uint8_t* frame_data, size_t frame_len, int64_t ms,
                      std::pair<uint32_t, uint32_t>& crc, scrap::Encoder& vpx) {
    sp.snapshot([](ServiceSwap<ConnInner> sps) {
        // A new subscriber requires restarting the encoder (keyframe) if there are already others.
        if (sps.has_subscribes()) {
            throw std::runtime_error("SWITCH");
        }
    });
    const uint32_t checksum = crc32_ieee(frame_data, frame_len);
    if (checksum != crc.first) {
        crc.first = checksum;
        crc.second = 0;
    } else {
        crc.second += 1;
    }
    if (crc.second <= 180 && (crc.second % 5) == 0) {
        std::vector<hbb::VP9> frames;
        for (const auto& ef : vpx.encode(ms, frame_data, frame_len, scrap::kStrideAlign)) {
            frames.push_back(create_frame(ef));
        }
        for (const auto& ef : vpx.flush()) {
            frames.push_back(create_frame(ef));
        }
        if (!frames.empty()) {
            sp.send(create_msg(std::move(frames)));
        }
    }
}

void run(GenericService sp) {
    constexpr int fps = 30;
    const auto spf = std::chrono::microseconds(1'000'000 / fps);
    auto [n, current, display] = get_current_display();
    (void)n;
    const auto origin = display.origin();
    const size_t width = display.width();
    const size_t height = display.height();

    scrap::Capturer c(std::move(display), true);

    const int32_t q = get_image_quality();
    const auto [bitrate, rc_min_quantizer, rc_max_quantizer, speed] = get_quality(width, height, q);
    int32_t wait = kWaitBaseMs;
    scrap::Config cfg;
    cfg.width = static_cast<unsigned int>(width);
    cfg.height = static_cast<unsigned int>(height);
    cfg.timebase[0] = 1;
    cfg.timebase[1] = 1000;
    cfg.bitrate = bitrate;
    cfg.codec = scrap::VideoCodecId::VP9;
    cfg.rc_min_quantizer = rc_min_quantizer;
    cfg.rc_max_quantizer = rc_max_quantizer;
    cfg.speed = speed;

    scrap::Encoder vpx(cfg, 1);

    {
        std::lock_guard<std::mutex> l(switch_lock());
        if (switch_value()) {
            hbb::Message msg_out;
            hbb::SwitchDisplay* sd = msg_out.mutable_misc()->mutable_switch_display();
            sd->set_display(static_cast<int32_t>(current));
            sd->set_x(static_cast<int32_t>(origin.first));
            sd->set_y(static_cast<int32_t>(origin.second));
            sd->set_width(static_cast<int32_t>(width));
            sd->set_height(static_cast<int32_t>(height));
            switch_value() = false;
            sp.send(msg_out);
        }
    }

#ifdef _WIN32
    if (!c.is_gdi()) {
        c.set_gdi();
    }
#endif

    const auto start = Clock::now();
    std::pair<uint32_t, uint32_t> crc{0, 0};
    auto last_sent = Clock::now();

    while (sp.ok()) {
        {
            std::lock_guard<std::mutex> l(switch_lock());
            if (switch_value()) {
                throw std::runtime_error("SWITCH");
            }
        }
        {
            std::lock_guard<std::mutex> l(current_display_lock());
            if (current != current_display_value()) {
                std::lock_guard<std::mutex> sl(switch_lock());
                switch_value() = true;
                throw std::runtime_error("SWITCH");
            }
        }
        if (get_image_quality() != q) {
            throw std::runtime_error("SWITCH");
        }

        const auto now = Clock::now();
        {
            std::lock_guard<std::mutex> l(last_active_lock());
            last_active_value() = now;
        }
        const auto since_last_sent =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - last_sent).count();
        if (get_latency() < 1000 || since_last_sent > 1000) {
            try {
                const scrap::FrameView fv = c.frame(static_cast<uint32_t>(wait));
                const int64_t ms =
                    std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count();
                handle_one_frame(sp, fv.data, fv.size, ms, crc, vpx);
                last_sent = now;
            } catch (const scrap::WouldBlockError&) {
                const int32_t elapsed_ms = static_cast<int32_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - now)
                        .count());
                wait = kWaitBaseMs - elapsed_ms;
                if (wait < 0) {
                    wait = 0;
                }
                continue;
            }
        }

        const auto elapsed = Clock::now() - now;
        if (elapsed < spf) {
            std::this_thread::sleep_for(spf - elapsed);
        }
    }
}

}  // namespace

GenericService create() {
    GenericService sp(kName, true);
    sp.run(run);
    return sp;
}

std::pair<size_t, std::vector<hbb::DisplayInfo>> get_displays() {
    // Switch to the primary display after 30 seconds of inactivity.
    {
        std::lock_guard<std::mutex> l(last_active_lock());
        if (Clock::now() - last_active_value() >= std::chrono::seconds(30)) {
            std::lock_guard<std::mutex> c(current_display_lock());
            current_display_value() = SIZE_MAX;
        }
    }
    std::vector<hbb::DisplayInfo> displays;
    size_t primary = 0;
    const auto all = scrap::Display::all();
    for (size_t i = 0; i < all.size(); ++i) {
        const auto& d = all[i];
        if (d.is_primary()) {
            primary = i;
        }
        const auto org = d.origin();
        hbb::DisplayInfo info;
        info.set_x(static_cast<int32_t>(org.first));
        info.set_y(static_cast<int32_t>(org.second));
        info.set_width(static_cast<int32_t>(d.width()));
        info.set_height(static_cast<int32_t>(d.height()));
        info.set_name(d.name());
        info.set_online(d.is_online());
        displays.push_back(std::move(info));
    }
    std::lock_guard<std::mutex> l(current_display_lock());
    size_t& current = current_display_value();
    if (current >= displays.size()) {
        current = primary;
    }
    return {current, std::move(displays)};
}

void switch_display(int32_t i) {
    const auto index = static_cast<size_t>(static_cast<int64_t>(i));
    try {
        const auto displays = get_displays().second;
        if (index < displays.size()) {
            std::lock_guard<std::mutex> l(current_display_lock());
            current_display_value() = index;
        }
    } catch (const std::exception&) {
    }
}

void refresh() {
    std::lock_guard<std::mutex> l(switch_lock());
    switch_value() = true;
}

void switch_to_primary() {
    switch_display(static_cast<int32_t>(get_primary()));
}

void update_test_latency(int32_t id, int64_t latency) {
    std::lock_guard<std::mutex> l(test_latencies_lock());
    update_latency(id, latency, test_latencies());
}

void update_internal_latency(int32_t id, int64_t latency) {
    std::lock_guard<std::mutex> l(internal_latencies_lock());
    update_latency(id, latency, internal_latencies());
}

int64_t get_latency() {
    std::lock_guard<std::mutex> l(internal_latencies_lock());
    int64_t max = 0;
    bool any = false;
    for (const auto& [id, latency] : internal_latencies()) {
        (void)id;
        if (!any || latency > max) {
            max = latency;
            any = true;
        }
    }
    return any ? max : 0;
}

int32_t convert_quality(int32_t q) {
    int32_t bitrate = 0;
    int32_t quantizer = 0;
    if (q == hbb::Balanced) {
        bitrate = 100 * 2 / 3;
        quantizer = 12;
    } else if (q == hbb::Low) {
        bitrate = 100 / 2;
        quantizer = 18;
    } else if (q == hbb::Best) {
        bitrate = 100;
        quantizer = 12;
    } else {
        const int32_t b = (q >> 8) & 0xFF;
        const int32_t qz = q & 0xFF;
        bitrate = b * 2;
        quantizer = (100 - qz) * 36 / 100;
    }
    if (bitrate <= 0) {
        return 0;
    }
    return (bitrate << 8) | quantizer;
}

void update_image_quality(int32_t id, std::optional<int32_t> q) {
    std::lock_guard<std::mutex> l(image_qualities_lock());
    if (q) {
        const int32_t converted = convert_quality(*q);
        if (converted > 0) {
            image_qualities()[id] = converted;
        } else {
            image_qualities().erase(id);
        }
    } else {
        image_qualities().erase(id);
    }
}

int32_t get_image_quality() {
    std::lock_guard<std::mutex> l(image_qualities_lock());
    if (image_qualities().empty()) {
        return convert_quality(hbb::Balanced);
    }
    int32_t min = INT32_MAX;
    for (const auto& [id, q] : image_qualities()) {
        (void)id;
        if (q < min) {
            min = q;
        }
    }
    return min;
}

std::tuple<uint32_t, uint32_t, uint32_t, int32_t> get_quality(size_t w, size_t h, int32_t q) {
    const int32_t bitrate = (q >> 8) & 0xFF;
    const int32_t quantizer = q & 0xFF;
    const uint32_t b = static_cast<uint32_t>((w * h) / 1000);
    return {static_cast<uint32_t>(bitrate) * b / 100, static_cast<uint32_t>(quantizer), 56u, 7};
}

size_t current_display() {
    std::lock_guard<std::mutex> l(current_display_lock());
    return current_display_value();
}

bool switch_pending() {
    std::lock_guard<std::mutex> l(switch_lock());
    return switch_value();
}

}  // namespace rustdesk::video_service
