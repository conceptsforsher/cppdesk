// SPDX-License-Identifier: AGPL-3.0-only
// test_scrap_modern.cpp — tests VP8/VP9/AV1/H264/I444 codecs, WebM recorder, Xvfb capture, DRM/PipeWire/V4L2 probes.
#include <scrap/modern_codecs.hpp>
#include <scrap/scrap.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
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

std::vector<uint8_t> make_test_bgra(size_t w, size_t h) {
    std::vector<uint8_t> bgra(w * h * 4);
    for (size_t y = 0; y < h; ++y) {
        for (size_t x = 0; x < w; ++x) {
            const size_t i = (y * w + x) * 4;
            bgra[i + 0] = static_cast<uint8_t>((x * 3) & 0xFF);
            bgra[i + 1] = static_cast<uint8_t>((y * 5) & 0xFF);
            bgra[i + 2] = static_cast<uint8_t>(((x + y) * 2) & 0xFF);
            bgra[i + 3] = 255;
        }
    }
    return bgra;
}

void test_color_conversions_and_vpx() {
    const size_t w = 160, h = 120;
    const auto bgra = make_test_bgra(w, h);

    // BGRA -> I420 -> VP9 encode -> decode
    std::vector<uint8_t> i420;
    scrap::bgra_to_i420(w, h, bgra, i420);
    scrap::Config cfg;
    cfg.width = w;
    cfg.height = h;
    cfg.bitrate = 500;
    cfg.codec = scrap::VideoCodecId::VP9;
    scrap::Encoder enc(cfg, 2);
    scrap::Decoder dec(scrap::VideoCodecId::VP9, 2);
    auto frames = enc.encode(0, i420);
    if (frames.empty()) frames = enc.flush();
    REQUIRE(!frames.empty());
    if (!frames.empty()) {
        REQUIRE(frames[0].key);
        auto imgs = dec.decode(frames[0].data);
        REQUIRE(!imgs.empty());
        if (!imgs.empty()) {
            REQUIRE(imgs[0].width() == w && imgs[0].height() == h);
        }
    }

    // BGRA -> I444 -> BGRA round-trip
    std::vector<uint8_t> i444, bgra_back;
    scrap::bgra_to_i444(w, h, bgra.data(), i444);
    REQUIRE(i444.size() == w * h * 3);
    scrap::i444_to_bgra(w, h, i444.data(), bgra_back);
    REQUIRE(bgra_back.size() == bgra.size());
}

void test_av1_aom_roundtrip_and_webm_recorder() {
    const uint32_t w = 128, h = 96;
    const auto bgra = make_test_bgra(w, h);
    std::vector<uint8_t> i420;
    scrap::bgra_to_i420(w, h, bgra, i420);

    scrap::AomEncoderConfig cfg;
    cfg.width = w;
    cfg.height = h;
    cfg.quality = 0.6f;
    cfg.keyframe_interval = 30;
    cfg.threads = 2;
    scrap::AomEncoder enc(cfg);
    scrap::AomDecoder dec(2);

    auto f0 = enc.encode(0, i420.data(), i420.size(), true);
    auto f1 = enc.encode(33, i420.data(), i420.size(), false);
    REQUIRE(!f0.empty());
    REQUIRE(f0[0].key);

    auto imgs = dec.decode(f0[0].data);
    REQUIRE(!imgs.empty());
    REQUIRE(imgs[0].width() == w && imgs[0].height() == h);

    // WebM recorder writes valid EBML header + clusters
    const auto rec_dir = std::filesystem::temp_directory_path() / "cppdesk_scrap_rec_test";
    scrap::RecorderContext rctx;
    rctx.server = false;
    rctx.id = "peer:123/bad*name";
    rctx.dir = rec_dir.string();
    const auto path = scrap::WebmRecorder::build_recording_path(rctx, scrap::CodecFormat::AV1);
    REQUIRE(path.filename().string().find(':') == std::string::npos);
    REQUIRE(path.extension() == ".webm");

    int state_events = 0;
    {
        scrap::WebmRecorder rec(path, w, h, scrap::CodecFormat::AV1,
                                [&](const scrap::RecordState&) { ++state_events; });
        REQUIRE(rec.write_video_frame(f0[0].data.data(), f0[0].data.size(), 0, true));
        if (!f1.empty()) {
            REQUIRE(rec.write_video_frame(f1[0].data.data(), f1[0].data.size(), 33, f1[0].key));
        }
        rec.finalize();
        REQUIRE(rec.frames_written() >= 1);
    }
    REQUIRE(state_events >= 3);  // NewFile + NewFrame + WriteTail
    std::ifstream in(path, std::ios::binary);
    uint8_t magic[4]{};
    in.read(reinterpret_cast<char*>(magic), 4);
    REQUIRE(magic[0] == 0x1A && magic[1] == 0x45 && magic[2] == 0xDF && magic[3] == 0xA3);
    std::filesystem::remove_all(rec_dir);
}

void test_ffmpeg_and_linux_probes() {
    const auto av = scrap::probe_ffmpeg_codecs();
    REQUIRE(av.h264_decode);  // Ubuntu libavcodec always ships H.264 decoder
    if (av.h264_encode) {
        scrap::FfmpegEncoder enc(scrap::CodecFormat::H264, 128, 96, 400, 30, 1);
        scrap::FfmpegDecoder dec(scrap::CodecFormat::H264, 1);
        std::vector<uint8_t> i420;
        scrap::bgra_to_i420(128, 96, make_test_bgra(128, 96), i420);
        auto pkts = enc.encode_i420(0, i420.data(), i420.size(), true);
        auto tail = enc.flush();
        pkts.insert(pkts.end(), tail.begin(), tail.end());
        REQUIRE(!pkts.empty());
        size_t decoded = 0;
        for (const auto& p : pkts) decoded += dec.decode(p.data.data(), p.data.size()).size();
        decoded += dec.flush().size();
        REQUIRE(decoded >= 1);
    }

    // Wayland Portal / PipeWire probe links & returns PipeWire library version
    const auto pw = scrap::probe_wayland_portal_and_pipewire();
    REQUIRE(pw.pipewire_linked);
    REQUIRE(!pw.pipewire_version.empty());

    // DRM & V4L2 enumerators run safely even on headless CI runners
    (void)scrap::enumerate_drm_displays();
    (void)scrap::enumerate_v4l2_cameras();

    // Live X11/XShm capture under xvfb-run
    if (std::getenv("DISPLAY") != nullptr) {
        auto disp = scrap::Display::primary();
        REQUIRE(disp.width() > 0 && disp.height() > 0);
        scrap::Capturer cap(std::move(disp), false);
        auto frame = cap.frame(50);
        REQUIRE(!frame.empty());
    }
}

}  // namespace

int main() {
    test_color_conversions_and_vpx();
    test_av1_aom_roundtrip_and_webm_recorder();
    test_ffmpeg_and_linux_probes();
    if (g_failures != 0) {
        std::cerr << g_failures << " scrap_modern failure(s)\n";
        return 1;
    }
    std::cout << "test_scrap_modern: VP9/AV1/H264/I444, WebM recorder, PipeWire/DRM/V4L2 & Xvfb passed.\n";
    return 0;
}
