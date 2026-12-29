// SPDX-License-Identifier: AGPL-3.0-only
// test_wave7_parity.cpp — Deep Parity Test Suite for Wave 7 modules:
//   1. WaylandPortalService (D-Bus probe, restore-token persistence, evdev mapping)
//   2. CameraService (YUYV/RGB24->I420 conversion, live VP9 & AV1 camera streaming)
//   3. ServerRecordingService (WebM recording + max_files/max_storage retention)
//   4. SwitchSidesCoordinator + VoiceCallManager (full Opus VoIP duplex!) + ElevationManager
//   5. ConnectionRacer (parallel Happy Eyeballs TCP + WS race!)
//   6. CursorStore (RustDesk 1.5.0+ bounded LRU cache + miss recovery request)
//   7. FileTransferManager (queue, overwrite policy, pause/resume/cancel, telemetry)
//   8. InputTranslator (Legacy/Map/Translate + Cmd/Ctrl swap + Touch pinch/pan)
//   9. TrayController, AccountAndAuditClient, PluginRegistry, XRandR query_display_modes

#include <hbb_common/tcp.hpp>
#include <rustdesk/client/client_engines.hpp>
#include <rustdesk/server/camera_service.hpp>
#include <rustdesk/server/recording_service.hpp>
#include <rustdesk/server/switch_sides_and_voice.hpp>
#include <rustdesk/server/wayland_service.hpp>
#include <rustdesk/tray_and_account.hpp>

#include <sodium.h>

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

namespace {

#define REQUIRE(cond)                                                                             \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            std::cerr << "FAILED at " << __FILE__ << ":" << __LINE__ << ": " #cond << std::endl; \
            std::exit(1);                                                                         \
        }                                                                                         \
    } while (0)

void test_wayland_camera_recording() {
    using namespace rustdesk::server;

    const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_wave7_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);
    ::setenv("HOME", tmp.c_str(), 1);
    ::setenv("XDG_CONFIG_HOME", (tmp / ".config").c_str(), 1);

    // 1. WaylandPortalService
    {
        WaylandPortalService wp;
        const auto st = wp.probe();
        (void)st;
        WaylandPortalService::save_restore_token("restore-tok-xyz");
        REQUIRE(WaylandPortalService::load_restore_token() == "restore-tok-xyz");
        WaylandPortalService::clear_restore_token();
        REQUIRE(WaylandPortalService::load_restore_token().empty());
        REQUIRE(WaylandPortalService::control_key_to_evdev(hbb::ControlKey::Return).has_value());
        REQUIRE(WaylandPortalService::mouse_mask_to_linux_btn(2 << 3) !=
                WaylandPortalService::mouse_mask_to_linux_btn(1 << 3));
    }

    // 2. CameraService (YUYV + RGB24 -> I420 + live VP9 & AV1 encoding!)
    {
        std::vector<uint8_t> yuyv(160 * 120 * 2, 128);
        std::vector<uint8_t> i420_a;
        yuyv_to_i420(160, 120, yuyv.data(), yuyv.size(), i420_a);
        REQUIRE(i420_a.size() == 160 * 120 * 3 / 2);

        std::vector<uint8_t> rgb(160 * 120 * 3, 200);
        std::vector<uint8_t> i420_b;
        rgb24_to_i420(160, 120, rgb.data(), rgb.size(), i420_b);
        REQUIRE(i420_b.size() == 160 * 120 * 3 / 2);

        CameraService cam([&](uint32_t) -> std::optional<RawYuvFrame> {
            return RawYuvFrame{160, 120, i420_b};
        });
        REQUIRE(!cam.list_cameras().empty());

        std::atomic<int> vp9_rx{0};
        std::atomic<int> av1_rx{0};
        cam.add_subscriber(1, 0, scrap::CodecFormat::VP9, [&](int32_t, const hbb::Message& m) {
            if (m.has_video_frame() && m.video_frame().has_vp9s()) ++vp9_rx;
        });
        cam.add_subscriber(2, 0, scrap::CodecFormat::AV1, [&](int32_t, const hbb::Message& m) {
            if (m.has_video_frame() && m.video_frame().has_av1s()) ++av1_rx;
        });
        REQUIRE(cam.pump_once() == 2);
        REQUIRE(vp9_rx.load() == 1 && av1_rx.load() == 1);
        cam.remove_subscriber(1);
        cam.remove_subscriber(2);
    }

    // 3. ServerRecordingService + retention policy
    {
        RecordingPolicy pol;
        pol.auto_record_incoming = true;
        pol.output_dir = tmp / "recs";
        pol.max_files = 2;
        ServerRecordingService rec(pol);

        for (int i = 1; i <= 3; ++i) {
            const auto p = rec.start_recording(i, "peer" + std::to_string(i), 160, 120,
                                               scrap::CodecFormat::VP9);
            REQUIRE(p.has_value());
            const std::vector<uint8_t> fake_pkt(128, static_cast<uint8_t>(i));
            REQUIRE(rec.write_frame(i, fake_pkt.data(), fake_pkt.size(), true));
            const auto done = rec.stop_recording(i);
            REQUIRE(done.has_value() && done->frames_written == 1);
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        REQUIRE(rec.completed_recordings().size() == 3);
        REQUIRE(rec.enforce_retention() >= 1);
    }

    std::filesystem::remove_all(tmp, ec);
}

void test_switch_sides_voice_elevation() {
    using namespace rustdesk::server;

    // 4a. Switch Sides single-use token verification
    SwitchSidesCoordinator ssc;
    const auto req = ssc.create_request(10, "peer-42", 60);
    REQUIRE(req.uuid().size() == 16);
    REQUIRE(ssc.active_ticket_count() == 1);
    hbb::SwitchSidesResponse resp;
    resp.set_uuid(req.uuid());
    const auto ticket = ssc.verify_and_consume(resp);
    REQUIRE(ticket.has_value() && ticket->remote_peer_id == "peer-42");
    // Replay must fail!
    REQUIRE(!ssc.verify_and_consume(resp).has_value());

    // 4b. Duplex Opus VoIP VoiceCallManager
    VoiceCallManager caller(48000, 1);
    VoiceCallManager callee(48000, 1);
    std::vector<hbb::AudioFrame> wire_frames;
    caller.set_audio_callbacks(
        [&](const hbb::AudioFrame& f) {
            wire_frames.push_back(f);
            return true;
        },
        nullptr);

    const auto vreq = caller.start_outgoing_call(1);
    const auto vresp = callee.on_incoming_request(1, vreq, /*accept=*/true);
    REQUIRE(vresp.accepted());
    REQUIRE(caller.on_incoming_response(1, vresp));
    REQUIRE(caller.info(1).state == VoiceCallState::Active);

    std::vector<float> mic(960);
    for (size_t i = 0; i < 960; ++i) {
        mic[i] = 0.4f * std::sin(2.0f * 3.14159265f * 880.0f * static_cast<float>(i) / 48000.0f);
    }
    REQUIRE(caller.push_mic_pcm(1, mic.data(), 960));
    REQUIRE(wire_frames.size() == 1);
    const auto decoded = callee.on_remote_audio_frame(1, wire_frames[0]);
    REQUIRE(decoded.size() == 960);

    // Muted call must not emit audio
    caller.set_muted(1, true);
    REQUIRE(!caller.push_mic_pcm(1, mic.data(), 960));

    // 4c. ElevationManager
    ElevationManager elev([](const std::string& u, const std::string& p) {
        return u == "admin" && p == "s3cr3t";
    });
    hbb::ElevationRequest er;
    er.mutable_logon()->set_username("admin");
    er.mutable_logon()->set_password("s3cr3t");
    REQUIRE(elev.handle_request(er).granted);
    er.mutable_logon()->set_password("wrong");
    REQUIRE(!elev.handle_request(er).granted);
}

void test_client_engines_and_tray_plugins() {
    using namespace rustdesk;
    using namespace rustdesk::client;

    // 5. ConnectionRacer (dead port + live TCP loopback listener -> live TCP wins!)
    {
        auto listener = hbb_common::TcpListener::bind(
            hbb_common::to_socket_addr("127.0.0.1:0"), true);
        REQUIRE(listener.has_value());
        const uint16_t port = listener->local_addr()->port;
        std::thread acc([&]() { (void)listener->accept(3000); });

        std::vector<TransportCandidate> cands;
        TransportCandidate dead;
        dead.kind = TransportKind::DirectTcp;
        dead.endpoint = "127.0.0.1:1";  // ECONNREFUSED fast fail
        cands.push_back(dead);

        TransportCandidate live;
        live.kind = TransportKind::DirectTcp;
        live.endpoint = "127.0.0.1:" + std::to_string(port);
        live.stagger_delay_ms = 20;
        cands.push_back(live);

        const auto race = ConnectionRacer::race(cands, 3000);
        acc.join();
        REQUIRE(race.connected);
        REQUIRE(race.winning_endpoint == live.endpoint);
    }

    // 6. Bounded LRU CursorStore (RustDesk 1.5.0+ protocol)
    {
        CursorStore store(2);
        hbb::CursorData c1, c2, c3;
        c1.set_id(1001);
        c2.set_id(1002);
        c3.set_id(1003);
        store.put(c1);
        store.put(c2);
        REQUIRE(store.get(1001).has_value());  // promotes 1001 -> 1002 is LRU
        store.put(c3);                         // evicts 1002
        REQUIRE(store.size() == 2);
        REQUIRE(store.get(1001).has_value());
        hbb::Message miss_req;
        REQUIRE(!store.select_cursor(1002, miss_req));
        REQUIRE(miss_req.has_misc() && miss_req.misc().request_cursor_data() == 1002);
    }

    // 7. FileTransferManager overwrite policy + job lifecycle
    {
        FileTransferManager ftm;
        const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_ftm_test.bin";
        {
            std::ofstream ofs(tmp, std::ios::binary);
            ofs << "existing content";
        }
        hbb::FileTransferDigest dig;
        dig.set_file_size(999);
        ftm.set_confirm_callback([](int32_t, const std::string&, const hbb::FileTransferDigest&) {
            return OverwriteDecision::SkipAll;
        });
        REQUIRE(ftm.evaluate_overwrite(1, tmp, dig) == OverwriteDecision::Skip);
        // Sticky SkipAll applies automatically without re-prompting!
        REQUIRE(ftm.evaluate_overwrite(2, tmp, dig) == OverwriteDecision::Skip);
        std::error_code ec;
        std::filesystem::remove(tmp, ec);

        const int32_t jid = ftm.enqueue_download("/remote/a", "/tmp/a");
        REQUIRE(ftm.pause_job(jid));
        REQUIRE(ftm.job(jid)->state == JobState::Paused);
        REQUIRE(ftm.resume_job(jid));
        REQUIRE(ftm.cancel_job(jid));
        REQUIRE(ftm.job(jid)->state == JobState::Cancelled);
    }

    // 8. InputTranslator + Touch gestures
    {
        InputTranslator it(keyboard::KeyboardMode::Translate);
        it.set_swap_cmd_ctrl(true);
        const auto ke = it.translate_char('x', true, false, {hbb::ControlKey::Control});
        REQUIRE(ke.has_unicode() && ke.unicode() == 'x');
        REQUIRE(ke.modifiers_size() == 1 && ke.modifiers(0) == hbb::ControlKey::Meta);
        const auto kc = it.translate_control(hbb::ControlKey::Meta, true, false);
        REQUIRE(kc.control_key() == hbb::ControlKey::Control);
        const auto scale = InputTranslator::make_touch_scale(1250);
        REQUIRE(scale.touch_event().scale_update().scale() == 1250);
    }

    // 9. TrayController, AccountAndAuditClient, PluginRegistry, XRandR modes
    {
        TrayController tray("CppDesk");
        tray.set_id_label("123456789");
        tray.set_service_running(true);
        REQUIRE(tray.start());
        REQUIRE(tray.menu_items().size() == 5);
        tray.stop();

        AccountAndAuditClient acc;
        AuditEvent ev;
        ev.kind = AuditEventKind::FileTransfer;
        ev.id = "123456789";
        ev.peer_id = "987654321";
        ev.detail = "sent report.pdf";
        acc.record_audit(ev);
        REQUIRE(acc.pending_audits().size() == 1);
        REQUIRE(ev.to_json().find("\"action\":\"file\"") != std::string::npos);

        PluginRegistry reg;
        REQUIRE(reg.register_plugin({"echo.plugin", "Echo", "1.0.0", "Test", true},
                                    [](const std::vector<uint8_t>& in) {
                                        return std::make_pair(true, in);
                                    }));
        hbb::PluginRequest preq;
        preq.set_id("echo.plugin");
        preq.set_content("ping");
        const auto [ok_bytes, fail] = reg.dispatch(preq);
        REQUIRE(ok_bytes.has_value() && !fail.has_value());
        REQUIRE(std::string(ok_bytes->begin(), ok_bytes->end()) == "ping");

        REQUIRE(reg.set_enabled("echo.plugin", false));
        const auto [ok2, fail2] = reg.dispatch(preq);
        REQUIRE(!ok2.has_value() && fail2.has_value());

        // Live XRandR mode query under Xvfb
        const auto modes = platform::query_display_modes(0);
        (void)modes;
    }
}

}  // namespace

int main() {
    if (sodium_init() < 0) return 1;
    test_wayland_camera_recording();
    std::cout << "[PASS] WaylandPortalService, CameraService (VP9/AV1), ServerRecordingService\n";
    test_switch_sides_voice_elevation();
    std::cout << "[PASS] SwitchSidesCoordinator, Duplex Opus VoiceCallManager, ElevationManager\n";
    test_client_engines_and_tray_plugins();
    std::cout << "[PASS] ConnectionRacer, CursorStore, FileTransferManager, InputTranslator, Tray/Audit/Plugins\n";
    std::cout << "ALL WAVE 7 DEEP PARITY TESTS PASSED!\n";
    return 0;
}
