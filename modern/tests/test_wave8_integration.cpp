// SPDX-License-Identifier: AGPL-3.0-only
// test_wave8_integration.cpp — Comprehensive tests for:
//   1. Bidirectional MS-RDPECLIP ClipboardFileBridge (proto <-> ClipboardFile,
//      592-byte FILEDESCRIPTORW PDU, FileContentsRequest SIZE & RANGE serving)
//   2. Cross-platform desktop utilities (systemd sessions, XDG .desktop,
//      macOS launchd plist, /etc/os-release, machine hardware UUID, PulseAudio probe)
//   3. Native GTK3 Extras under Xvfb (TabbedRemoteWorkspace, CameraViewerWindow,
//      TrustedDevicesDialog, PeerManagementDialog, AuditAndPluginsDialog)

#include <rustdesk/platform_desktop.hpp>
#include <rustdesk/server/clipboard_file_service.hpp>
#include <rustdesk/ui/gtk_extras.hpp>

#include <sodium.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {

#define REQUIRE(cond)                                                                             \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            std::cerr << "FAILED at " << __FILE__ << ":" << __LINE__ << ": " #cond << std::endl; \
            std::exit(1);                                                                         \
        }                                                                                         \
    } while (0)

void pump_gtk() {
    for (int i = 0; i < 8; ++i) {
        while (gtk_events_pending()) gtk_main_iteration_do(FALSE);
    }
}

void test_cliprdr_file_bridge() {
    using namespace rustdesk::server;

    const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_wave8_clip";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);
    const auto fpath = tmp / "report.txt";
    const std::string payload = "Clipboard file payload served over MS-RDPECLIP!";
    {
        std::ofstream ofs(fpath, std::ios::binary);
        ofs << payload;
    }

    std::vector<hbb::Message> sent;
    ClipboardFileBridge bridge([&](int32_t /*cid*/, const hbb::Message& m) {
        sent.push_back(m);
        return true;
    });

    // 1. Publish local file -> emits FormatList with FileGroupDescriptorW.
    REQUIRE(bridge.publish_local_files(1, {fpath}));
    REQUIRE(sent.size() == 1 && sent[0].has_cliprdr() && sent[0].cliprdr().has_format_list());

    // 2. Roundtrip proto <-> ClipboardFile conversion.
    const auto cf = proto_to_cliprdr(sent[0].cliprdr());
    REQUIRE(cf.has_value());
    const auto proto2 = cliprdr_to_proto(*cf);
    REQUIRE(proto2.has_value() && proto2->has_format_list());

    // 3. Request FormatData -> receives Packed File List PDU (u32 + 592B desc + 16B nonce).
    const auto fdr_req = ClipboardFileBridge::make_format_data_request();
    const auto fdr_replies = bridge.handle_incoming(1, fdr_req.cliprdr());
    REQUIRE(fdr_replies.size() == 1 && fdr_replies[0].has_format_data_response());
    const auto& pdu = fdr_replies[0].format_data_response().format_data();
    REQUIRE(pdu.size() >= 4 + clipboard::kFileDescriptorSize);
    const std::vector<uint8_t> pdu_vec(pdu.begin(), pdu.end());
    const auto parsed = clipboard::parse_file_list_pdu(pdu_vec, 1);
    REQUIRE(parsed.size() == 1 && parsed[0].size == payload.size());
    const int32_t list_id = clipboard::file_list_id(pdu_vec);

    // 4. Request FILECONTENTS_SIZE -> exact 8-byte LE file length!
    const auto sz_req = ClipboardFileBridge::make_file_size_request(10, 0, list_id);
    const auto sz_replies = bridge.handle_incoming(1, sz_req.cliprdr());
    REQUIRE(sz_replies.size() == 1 && sz_replies[0].has_file_contents_response());
    const auto& sz_bytes = sz_replies[0].file_contents_response().requested_data();
    REQUIRE(sz_bytes.size() == 8);
    uint64_t got_size = 0;
    for (int i = 0; i < 8; ++i) {
        got_size |= static_cast<uint64_t>(static_cast<uint8_t>(sz_bytes[i])) << (i * 8);
    }
    REQUIRE(got_size == payload.size());

    // 5. Request FILECONTENTS_RANGE -> exact file bytes!
    const auto rng_req = ClipboardFileBridge::make_file_range_request(
        11, 0, 0, static_cast<uint32_t>(payload.size()), list_id);
    const auto rng_replies = bridge.handle_incoming(1, rng_req.cliprdr());
    REQUIRE(rng_replies.size() == 1 && rng_replies[0].has_file_contents_response());
    REQUIRE(rng_replies[0].file_contents_response().requested_data() == payload);

    bridge.on_connection_closed(1);
    std::filesystem::remove_all(tmp, ec);
}

void test_platform_desktop() {
    using namespace rustdesk::platform;

    REQUIRE(!list_os_sessions().empty());
    REQUIRE(!detect_desktop_environment().empty());
    REQUIRE(!get_machine_hardware_id().empty());
    REQUIRE(!get_os_pretty_name().empty());
    (void)list_audio_capture_devices();

    const std::string desktop = generate_xdg_desktop_entry(DesktopAppEntry{});
    REQUIRE(desktop.find("[Desktop Entry]") != std::string::npos);
    REQUIRE(desktop.find("x-scheme-handler/rustdesk") != std::string::npos);

    const std::string plist =
        generate_macos_launchd_plist("com.cppdesk.service", "/usr/local/bin/cppdesk_modern");
    REQUIRE(plist.find("com.cppdesk.service") != std::string::npos);
    REQUIRE(plist.find("--service") != std::string::npos);
}

void test_gtk_extras_windows() {
    using namespace rustdesk;
    using namespace rustdesk::ui;
    using namespace rustdesk::ui::gtk;

    const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_wave8_gtk";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);
    ::setenv("HOME", tmp.c_str(), 1);
    ::setenv("XDG_CONFIG_HOME", (tmp / ".config").c_str(), 1);

    // 1. TabbedRemoteWorkspace (add 2 tabs, switch, close 1, teardown)
    {
        TabbedRemoteWorkspace ws;
        auto s1 = std::make_shared<SessionController>("peer-100");
        auto s2 = std::make_shared<SessionController>("peer-200");
        REQUIRE(ws.add_session_tab(s1) == 0);
        REQUIRE(ws.add_session_tab(s2) == 1);
        REQUIRE(ws.tab_count() == 2);
        ws.show();
        pump_gtk();
        REQUIRE(ws.close_tab(0));
        REQUIRE(ws.tab_count() == 1);
        ws.close();
        pump_gtk();
    }

    // 2. CameraViewerWindow
    {
        auto sc = std::make_shared<SessionController>("cam-peer");
        CameraViewerWindow cw(sc);
        cw.set_camera_list({"Front Webcam", "USB HDMI Capture"});
        REQUIRE(cw.camera_count() == 2);
        cw.show();
        pump_gtk();
        cw.close();
        pump_gtk();
    }

    // 3. TrustedDevicesDialog
    {
        trusted_devices::Grants grants;
        const auto scope = trusted_devices::sha256_bytes(
            reinterpret_cast<const uint8_t*>("host1"), 5);
        grants.revoke(scope);
        const auto ticket = grants.begin(scope);
        const auto tok = trusted_devices::random_token();
        const auto ver = trusted_devices::token_verifier(
            std::vector<uint8_t>(tok.begin(), tok.end()));
        trusted_devices::DeviceInfo di;
        di.id = "333222111";
        di.name = "MacBook Pro";
        di.platform = "Mac OS";
        di.time = hbb_common::get_time();
        di.expires_at = trusted_devices::policy::expires_at(di.time, 90);
        grants.enroll_digest(ticket, *ver, di);

        TrustedDevicesDialog dlg(nullptr, &grants);
        REQUIRE(dlg.row_count() == 1);
        dlg.show();
        pump_gtk();
        dlg.clear_all();
        REQUIRE(dlg.row_count() == 0);
    }

    // 4. PeerManagementDialog (LAN table + WoL validation)
    {
        UiInterface ui_model;
        hbb_common::LanPeers::store(
            {hbb_common::DiscoveryPeer{"901", "AA:BB:CC:DD:EE:FF", "192.168.1.50", "ops", "lab1",
                                       "Linux"}});
        PeerManagementDialog pdlg(nullptr, &ui_model);
        REQUIRE(pdlg.lan_row_count() == 1);
        REQUIRE(!pdlg.trigger_wol("not-a-mac"));
        pdlg.show();
        pump_gtk();
    }

    // 5. AuditAndPluginsDialog
    {
        AccountAndAuditClient audit;
        AuditEvent ev;
        ev.peer_id = "888";
        ev.peer_ip = "10.0.0.2";
        ev.detail = "session started";
        audit.record_audit(ev);

        PluginRegistry plugins;
        plugins.register_plugin({"demo.ext", "Demo Ext", "1.0.0", "Desc", true},
                                [](const std::vector<uint8_t>& b) { return std::make_pair(true, b); });

        AuditAndPluginsDialog apdlg(nullptr, &audit, &plugins);
        REQUIRE(apdlg.audit_row_count() == 1);
        REQUIRE(apdlg.plugin_row_count() == 1);
        apdlg.show();
        pump_gtk();
    }

    std::filesystem::remove_all(tmp, ec);
}

}  // namespace

int main(int argc, char** argv) {
    if (sodium_init() < 0) return 1;
    if (!gtk_init_check(&argc, &argv)) {
        std::cerr << "GTK3 init failed (run under xvfb-run)\n";
        return 1;
    }

    test_cliprdr_file_bridge();
    std::cout << "[PASS] ClipboardFileBridge MS-RDPECLIP end-to-end SIZE/RANGE serving\n";
    test_platform_desktop();
    std::cout << "[PASS] Cross-platform desktop inspection, XDG .desktop, macOS launchd plist\n";
    test_gtk_extras_windows();
    std::cout << "[PASS] GTK3 Extras (TabbedWorkspace, CameraViewer, TrustedDevices, LAN/WoL, Audit/Plugins)\n";
    std::cout << "ALL WAVE 8 INTEGRATION TESTS PASSED!\n";
    return 0;
}
