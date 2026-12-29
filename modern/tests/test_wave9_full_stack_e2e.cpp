// SPDX-License-Identifier: AGPL-3.0-only
// test_wave9_full_stack_e2e.cpp — Full live server<->client E2E integration suite
// proving all Wave 9 wired features over real Kx v1 encrypted network connections:
//   1. Happy Eyeballs ConnectionRacer via RustDeskClient::connect_raced
//   2. Automatic server-side WebM recording (ServerRecordingService) with EBML validation
//   3. RustDesk 1.5.0+ CursorStore cache miss -> Misc::request_cursor_data -> CursorData recovery
//      and subsequent cache hit
//   4. Live bidirectional MS-RDPECLIP file copy-paste (ClipboardFileBridge) over encrypted TCP
//      (FormatList -> FormatDataRequest -> 592B FILEDESCRIPTORW -> SIZE -> RANGE bytes)
//   5. Live ElevationRequest, PluginRequest/PluginFailure, VoiceCallRequest/Response,
//      and SwitchSides ticket verification & consumption
//   6. Live ViewCamera VP9 webcam streaming (CameraService -> RustDeskClient decoded BGRA)

#include <clipboard/clipboard.hpp>
#include <rustdesk/client/client.hpp>
#include <rustdesk/client/client_engines.hpp>
#include <rustdesk/server/server.hpp>

#include <sodium.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

namespace {

#define REQUIRE(cond)                                                                             \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            std::cerr << "FAILED at " << __FILE__ << ":" << __LINE__ << ": " #cond << std::endl; \
            std::exit(1);                                                                         \
        }                                                                                         \
    } while (0)

template <typename Pred>
bool wait_until(Pred&& pred, int timeout_ms = 5000) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    return pred();
}

rustdesk::server::RawBgraFrame make_test_bgra(uint32_t w, uint32_t h, uint8_t seed) {
    rustdesk::server::RawBgraFrame f;
    f.width = w;
    f.height = h;
    f.bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            f.bgra[idx + 0] = static_cast<uint8_t>((x + seed) & 0xFF);
            f.bgra[idx + 1] = static_cast<uint8_t>((y + seed * 3) & 0xFF);
            f.bgra[idx + 2] = static_cast<uint8_t>(((x ^ y) + seed * 7) & 0xFF);
            f.bgra[idx + 3] = 255;
        }
    }
    return f;
}

rustdesk::server::RawYuvFrame make_test_camera_i420(uint32_t w, uint32_t h, uint8_t seed) {
    rustdesk::server::RawYuvFrame f;
    f.width = w;
    f.height = h;
    const size_t y_sz = static_cast<size_t>(w) * h;
    const size_t uv_sz = y_sz / 4;
    f.i420.resize(y_sz + 2 * uv_sz);
    for (size_t i = 0; i < y_sz; ++i) {
        f.i420[i] = static_cast<uint8_t>(40 + ((i + seed * 11) % 180));
    }
    std::fill(f.i420.begin() + static_cast<std::ptrdiff_t>(y_sz),
              f.i420.begin() + static_cast<std::ptrdiff_t>(y_sz + uv_sz),
              static_cast<uint8_t>(110 + (seed % 40)));
    std::fill(f.i420.begin() + static_cast<std::ptrdiff_t>(y_sz + uv_sz), f.i420.end(),
              static_cast<uint8_t>(145 - (seed % 40)));
    return f;
}

void run_wave9_full_stack_test() {
    using namespace rustdesk::server;
    using namespace rustdesk::client;

    const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_wave9_e2e";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp / "recs", ec);
    std::filesystem::create_directories(tmp / "files", ec);

    const auto clip_file = tmp / "files" / "shared_clip.txt";
    const std::string clip_payload = "End-to-end encrypted MS-RDPECLIP clipboard file payload 2026!";
    {
        std::ofstream ofs(clip_file, std::ios::binary);
        ofs << clip_payload;
    }

    // Generate server Ed25519 identity.
    std::vector<uint8_t> pk(crypto_sign_PUBLICKEYBYTES);
    std::vector<uint8_t> sk(crypto_sign_SECRETKEYBYTES);
    crypto_sign_keypair(pk.data(), sk.data());

    std::atomic<uint8_t> desk_seed{1};
    std::atomic<uint8_t> cam_seed{1};

    ServerStartOptions sopts;
    sopts.auth.id = "909090909";
    sopts.auth.version = "1.5.5";
    sopts.auth.ed25519_pk = pk;
    sopts.auth.ed25519_sk = sk;
    sopts.auth.permanent_password = "Wave9SecretPassword!";
    sopts.auth.file_root_dir = (tmp / "files").string();
    sopts.tcp_bind_addr = "127.0.0.1:0";
    sopts.input_dry_run = true;
    sopts.recording_policy.auto_record_incoming = true;
    sopts.recording_policy.output_dir = tmp / "recs";
    sopts.custom_frame_source = [&](int32_t) -> std::optional<RawBgraFrame> {
        return make_test_bgra(320, 180, desk_seed.fetch_add(1));
    };
    sopts.custom_camera_source = [&](uint32_t) -> std::optional<RawYuvFrame> {
        return make_test_camera_i420(320, 180, cam_seed.fetch_add(1));
    };

    RustDeskServer server(std::move(sopts));
    server.display_service().set_override_displays(
        {HostDisplay{0, 0, 0, 320, 180, "CI-Display-0", true, true, 1.0}});

    // Register a live server plugin ("upper.echo") returning uppercase bytes.
    REQUIRE(server.plugin_registry().register_plugin(
        {"upper.echo", "Upper Echo", "1.0.0", "Uppercase echo plugin", true},
        [](const std::vector<uint8_t>& in) -> std::pair<bool, std::vector<uint8_t>> {
            std::vector<uint8_t> out = in;
            for (auto& b : out) {
                b = static_cast<uint8_t>(std::toupper(static_cast<unsigned char>(b)));
            }
            return {true, std::move(out)};
        }));

    // Seed a cursor shape in server's VideoService cache (for kCursorId miss recovery test).
    constexpr uint64_t kTestCursorId = 0xCAFEBABE11223344ULL;
    hbb::CursorData seeded_cursor;
    seeded_cursor.set_id(kTestCursorId);
    seeded_cursor.set_hotx(3);
    seeded_cursor.set_hoty(5);
    seeded_cursor.set_width(8);
    seeded_cursor.set_height(8);
    seeded_cursor.set_colors(std::string(8 * 8 * 4, '\x7F'));
    server.video_service().cache_cursor_data(seeded_cursor);

    REQUIRE(server.start());
    const auto tcp_addr = server.tcp_listen_addr();
    REQUIRE(tcp_addr.has_value());
    const std::string live_ep = tcp_addr->ip + ":" + std::to_string(tcp_addr->port);

    // --- 1. Happy Eyeballs connect_raced (dead candidate + live TCP server) ---
    std::mutex cb_mu;
    std::vector<hbb::CursorData> got_cursors;
    std::vector<hbb::Cliprdr> got_cliprdr;
    std::vector<hbb::VoiceCallResponse> got_voice_resp;
    std::vector<std::string> got_elev_resp;
    std::vector<hbb::PluginRequest> got_plugin_ok;
    std::vector<hbb::PluginFailure> got_plugin_fail;

    ClientConnectOptions copts;
    copts.remote_id = "909090909";
    copts.my_id = "777888999";
    copts.password = "Wave9SecretPassword!";
    copts.expected_server_ed25519_pk = pk;
    copts.preferred_codec = scrap::CodecFormat::VP9;
    copts.callbacks.on_cursor_data = [&](const hbb::CursorData& cd) {
        std::lock_guard<std::mutex> lk(cb_mu);
        got_cursors.push_back(cd);
    };
    copts.callbacks.on_cliprdr = [&](const hbb::Cliprdr& cr) {
        std::lock_guard<std::mutex> lk(cb_mu);
        got_cliprdr.push_back(cr);
    };
    copts.callbacks.on_voice_call_response = [&](const hbb::VoiceCallResponse& r) {
        std::lock_guard<std::mutex> lk(cb_mu);
        got_voice_resp.push_back(r);
    };
    copts.callbacks.on_elevation_response = [&](const std::string& r) {
        std::lock_guard<std::mutex> lk(cb_mu);
        got_elev_resp.push_back(r);
    };
    copts.callbacks.on_plugin_response = [&](const hbb::PluginRequest& pr) {
        std::lock_guard<std::mutex> lk(cb_mu);
        got_plugin_ok.push_back(pr);
    };
    copts.callbacks.on_plugin_failure = [&](const hbb::PluginFailure& pf) {
        std::lock_guard<std::mutex> lk(cb_mu);
        got_plugin_fail.push_back(pf);
    };

    std::vector<TransportCandidate> cands;
    cands.push_back(TransportCandidate{TransportKind::DirectTcp, "127.0.0.1:1", 0, nullptr});
    cands.push_back(TransportCandidate{TransportKind::DirectTcp, live_ep, 25, nullptr});

    RustDeskClient client;
    const auto cres = client.connect_raced(cands, copts, 5000);
    REQUIRE(cres.success);
    REQUIRE(cres.negotiated_kx_version == 1);

    REQUIRE(wait_until([&]() { return !server.active_connections().empty(); }));
    const int32_t conn_id = server.active_connections().front().conn_id;
    std::cout << "[PASS] 1. Happy Eyeballs connect_raced -> Kx v1 authenticated (conn_id="
              << conn_id << ")\n";

    // --- 2. Automatic server-side WebM recording ---
    for (int i = 0; i < 4; ++i) {
        REQUIRE(server.video_service().pump_once() >= 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    REQUIRE(wait_until([&]() { return client.quality_stats().frames_decoded >= 2; }));
    REQUIRE(server.recording_service().is_recording(conn_id));
    std::cout << "[PASS] 2. ServerRecordingService auto-recording live desktop session\n";

    // --- 3. RustDesk 1.5.0+ CursorStore miss recovery + cache hit ---
    auto count_test_cursor = [&]() -> size_t {
        std::lock_guard<std::mutex> lk(cb_mu);
        size_t n = 0;
        for (const auto& c : got_cursors) {
            if (c.id() == kTestCursorId) ++n;
        }
        return n;
    };
    const uint64_t misses_before = client.cursor_cache_misses();
    const uint64_t hits_before = client.cursor_cache_hits();

    hbb::Message cid_msg;
    cid_msg.set_cursor_id(kTestCursorId);
    REQUIRE(server.send_message(conn_id, cid_msg));
    // Client should miss once, request_cursor_data, receive CursorData, cache it!
    REQUIRE(wait_until([&]() { return count_test_cursor() >= 1; }));
    REQUIRE(client.cursor_cache_misses() == misses_before + 1);
    REQUIRE(client.cursor_cache_size() >= 1);
    REQUIRE(client.current_cursor().has_value());
    REQUIRE(client.current_cursor()->id() == kTestCursorId);
    REQUIRE(client.current_cursor()->hotx() == 3 && client.current_cursor()->hoty() == 5);

    // Send the same cursor_id a second time -> served directly from CursorStore cache (hit)!
    REQUIRE(server.send_message(conn_id, cid_msg));
    REQUIRE(wait_until([&]() { return count_test_cursor() >= 2; }));
    REQUIRE(client.cursor_cache_hits() == hits_before + 1);
    REQUIRE(client.cursor_cache_misses() == misses_before + 1);
    std::cout << "[PASS] 3. RustDesk 1.5.0+ CursorStore miss recovery & LRU cache hit\n";

    // --- 4. Live MS-RDPECLIP File Copy-Paste over Encrypted TCP ---
    REQUIRE(server.clipboard_file_bridge().publish_local_files(conn_id, {clip_file}));
    REQUIRE(wait_until([&]() {
        std::lock_guard<std::mutex> lk(cb_mu);
        return !got_cliprdr.empty() && got_cliprdr.back().has_format_list();
    }));

    // Client requests FormatData -> receives 592B FILEDESCRIPTORW PDU
    const auto fdr = ClipboardFileBridge::make_format_data_request();
    REQUIRE(client.send_cliprdr(fdr.cliprdr()));
    REQUIRE(wait_until([&]() {
        std::lock_guard<std::mutex> lk(cb_mu);
        return got_cliprdr.size() >= 2 && got_cliprdr.back().has_format_data_response();
    }));

    std::vector<uint8_t> pdu_vec;
    {
        std::lock_guard<std::mutex> lk(cb_mu);
        const auto& fd = got_cliprdr.back().format_data_response().format_data();
        pdu_vec.assign(fd.begin(), fd.end());
    }
    const auto parsed_descs = clipboard::parse_file_list_pdu(pdu_vec, conn_id);
    REQUIRE(parsed_descs.size() == 1);
    REQUIRE(parsed_descs[0].size == clip_payload.size());
    const int32_t list_id = clipboard::file_list_id(pdu_vec);

    // Client requests FILECONTENTS_SIZE
    const auto sz_req = ClipboardFileBridge::make_file_size_request(501, 0, list_id);
    REQUIRE(client.send_cliprdr(sz_req.cliprdr()));
    REQUIRE(wait_until([&]() {
        std::lock_guard<std::mutex> lk(cb_mu);
        return got_cliprdr.size() >= 3 && got_cliprdr.back().has_file_contents_response() &&
               got_cliprdr.back().file_contents_response().stream_id() == 501;
    }));
    {
        std::lock_guard<std::mutex> lk(cb_mu);
        const auto& b = got_cliprdr.back().file_contents_response().requested_data();
        REQUIRE(b.size() == 8);
        uint64_t got_sz = 0;
        for (int i = 0; i < 8; ++i) {
            got_sz |= static_cast<uint64_t>(static_cast<uint8_t>(b[i])) << (i * 8);
        }
        REQUIRE(got_sz == clip_payload.size());
    }

    // Client requests FILECONTENTS_RANGE -> exact file bytes!
    const auto rng_req = ClipboardFileBridge::make_file_range_request(
        502, 0, 0, static_cast<uint32_t>(clip_payload.size()), list_id);
    REQUIRE(client.send_cliprdr(rng_req.cliprdr()));
    REQUIRE(wait_until([&]() {
        std::lock_guard<std::mutex> lk(cb_mu);
        return got_cliprdr.size() >= 4 && got_cliprdr.back().has_file_contents_response() &&
               got_cliprdr.back().file_contents_response().stream_id() == 502;
    }));
    {
        std::lock_guard<std::mutex> lk(cb_mu);
        REQUIRE(got_cliprdr.back().file_contents_response().requested_data() == clip_payload);
    }
    std::cout << "[PASS] 4. Live MS-RDPECLIP file copy-paste (FormatList -> 592B PDU -> SIZE -> RANGE)\n";

    // --- 5. Live Plugins, Elevation, VoiceCall, and SwitchSides ---
    const std::string pmsg = "hello rustdesk plugin";
    REQUIRE(client.send_plugin_request(
        "upper.echo", std::vector<uint8_t>(pmsg.begin(), pmsg.end())));
    REQUIRE(wait_until([&]() {
        std::lock_guard<std::mutex> lk(cb_mu);
        return !got_plugin_ok.empty();
    }));
    {
        std::lock_guard<std::mutex> lk(cb_mu);
        REQUIRE(got_plugin_ok.front().id() == "upper.echo");
        REQUIRE(got_plugin_ok.front().content() == "HELLO RUSTDESK PLUGIN");
    }

    REQUIRE(client.send_plugin_request("missing.plugin", {}));
    REQUIRE(wait_until([&]() {
        std::lock_guard<std::mutex> lk(cb_mu);
        return !got_plugin_fail.empty();
    }));
    {
        std::lock_guard<std::mutex> lk(cb_mu);
        REQUIRE(got_plugin_fail.front().id() == "missing.plugin");
    }

    REQUIRE(client.send_elevation_request(true));
    REQUIRE(wait_until([&]() {
        std::lock_guard<std::mutex> lk(cb_mu);
        return !got_elev_resp.empty();
    }));

    REQUIRE(client.send_voice_call_request(true));
    REQUIRE(wait_until([&]() {
        std::lock_guard<std::mutex> lk(cb_mu);
        return !got_voice_resp.empty();
    }));
    {
        std::lock_guard<std::mutex> lk(cb_mu);
        REQUIRE(got_voice_resp.front().accepted());
    }
    REQUIRE(server.voice_call_manager().info(conn_id).state == VoiceCallState::Active);

    const auto ss_req = server.switch_sides().create_request(conn_id, "777888999");
    REQUIRE(server.switch_sides().active_ticket_count() == 1);
    hbb::Message ss_resp_msg;
    ss_resp_msg.mutable_switch_sides_response()->set_uuid(ss_req.uuid());
    REQUIRE(client.send_message(ss_resp_msg));
    REQUIRE(wait_until([&]() { return server.switch_sides().active_ticket_count() == 0; }));
    std::cout << "[PASS] 5. Live Plugin dispatch/failure, Elevation, VoiceCall, and SwitchSides\n";

    // Disconnect desktop client and verify finalized server WebM recording on disk!
    client.disconnect("done");
    REQUIRE(wait_until([&]() { return server.active_connections().empty(); }));
    const auto completed = server.recording_service().completed_recordings();
    REQUIRE(completed.size() == 1);
    REQUIRE(completed[0].frames_written >= 2);
    REQUIRE(std::filesystem::exists(completed[0].filepath));
    {
        std::ifstream ifs(completed[0].filepath, std::ios::binary);
        uint8_t magic[4]{};
        ifs.read(reinterpret_cast<char*>(magic), 4);
        REQUIRE(magic[0] == 0x1A && magic[1] == 0x45 && magic[2] == 0xDF && magic[3] == 0xA3);
    }
    std::cout << "[PASS] 5b. Server auto-recording finalized valid WebM ("
              << std::filesystem::file_size(completed[0].filepath) << " bytes)\n";

    // --- 6. Live ViewCamera VP9 Webcam Session ---
    ClientConnectOptions cam_opts;
    cam_opts.remote_id = "909090909";
    cam_opts.my_id = "777888999";
    cam_opts.password = "Wave9SecretPassword!";
    cam_opts.expected_server_ed25519_pk = pk;
    cam_opts.mode = ClientMode::ViewCamera;
    cam_opts.preferred_codec = scrap::CodecFormat::VP9;

    RustDeskClient cam_client;
    const auto cam_res = cam_client.connect_tcp(live_ep, cam_opts);
    REQUIRE(cam_res.success);
    REQUIRE(wait_until([&]() { return server.camera_service().subscriber_count() == 1; }));

    for (int i = 0; i < 3; ++i) {
        REQUIRE(server.camera_service().pump_once() >= 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    REQUIRE(wait_until([&]() { return cam_client.quality_stats().frames_decoded >= 1; }));
    const auto cframe = cam_client.latest_frame();
    REQUIRE(cframe.has_value());
    REQUIRE(cframe->width == 320 && cframe->height == 180);
    REQUIRE(cframe->bgra.size() == 320u * 180u * 4u);
    std::cout << "[PASS] 6. Live ViewCamera VP9 webcam session decoded 320x180 BGRA frames\n";

    cam_client.disconnect("done");
    server.stop();
    std::filesystem::remove_all(tmp, ec);
}

}  // namespace

int main() {
    if (sodium_init() < 0) return 1;
    run_wave9_full_stack_test();
    std::cout << "ALL WAVE 9 FULL-STACK LIVE E2E TESTS PASSED!\n";
    return 0;
}
