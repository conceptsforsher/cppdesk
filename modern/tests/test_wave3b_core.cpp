// SPDX-License-Identifier: AGPL-3.0-only
// test_wave3b_core.cpp — comprehensive live integration tests for Wave 3B
// modern core subsystems: keyboard/shortcuts, port_forward + PortForwardMux
// over real loopback TCP, privacy_mode, IPC + Linux SO_PEERCRED, MCP stdio
// JSON-RPC 2.0 server, and RendezvousMediator (AddrMangle, Ed25519 IdPk/KxParams,
// live UDP registration/punch-hole/online query & live TCP TestNat).
#include <hbb_common/config.hpp>
#include <hbb_common/tcp.hpp>
#include <hbb_common/udp.hpp>
#include <rustdesk/ipc.hpp>
#include <rustdesk/keyboard.hpp>
#include <rustdesk/mcp_stdio.hpp>
#include <rustdesk/port_forward.hpp>
#include <rustdesk/privacy_mode.hpp>
#include <rustdesk/rendezvous_mediator.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sodium.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define REQUIRE(cond) check((cond), #cond, __LINE__)

// ============================================================================
// 1. Keyboard & Shortcuts
// ============================================================================

void test_keyboard_and_shortcuts() {
    using namespace rustdesk::keyboard;

    REQUIRE(all_key_mappings().size() >= 100);
    REQUIRE(parse_keyboard_mode("map") == KeyboardMode::Map);
    REQUIRE(parse_keyboard_mode("translate") == KeyboardMode::Translate);
    REQUIRE(keyboard_mode_to_string(KeyboardMode::Auto) == "auto");

    const auto a_map = lookup_by_x11_keysym('A');
    REQUIRE(a_map.has_value() && a_map->usb_hid == 0x04 && a_map->linux_evdev == 30);
    const auto f12 = lookup_by_control_key(hbb::ControlKey::F12);
    REQUIRE(f12.has_value() && f12->win_vk == 0x7B);
    REQUIRE(lookup_by_name("NumpadEnter").has_value());

    // ModifierState + stuck-key release
    ModifierState ms;
    auto ctrl_down = build_key_event(KeyboardMode::Map, 0xFFE3, 29, 0, true, false, {}, 0);
    auto a_down = build_key_event(KeyboardMode::Map, 'a', 30, 'a', true, false,
                                  {hbb::ControlKey::Control}, 0);
    ms.on_key_event(ctrl_down);
    ms.on_key_event(a_down);
    REQUIRE(ms.is_ctrl_down());
    REQUIRE(ms.pressed_count() == 2);

    const auto releases = ms.release_all();
    REQUIRE(releases.size() == 2);
    REQUIRE(ms.pressed_count() == 0);
    for (const auto& r : releases) REQUIRE(!r.down());

    // macOS <-> Linux Cmd/Ctrl swap
    const auto swapped = apply_key_swap(ctrl_down, PlatformOs::MacOS, PlatformOs::Linux, true);
    REQUIRE(swapped.has_control_key() && swapped.control_key() == hbb::ControlKey::Meta);

    // Shortcuts & Registry
    const auto combo = ShortcutCombo::parse("Ctrl+Alt+F");
    REQUIRE(combo.has_value() && combo->ctrl && combo->alt && combo->chr == 'f');
    REQUIRE(combo->to_string() == "Ctrl+Alt+F");

    ShortcutRegistry reg;
    REQUIRE(reg.match(*combo) == std::optional<std::string>("toggle_fullscreen"));

    const auto cad_win = build_system_shortcut_events(SystemShortcut::CtrlAltDel, PlatformOs::Windows);
    REQUIRE(cad_win.size() == 1 && cad_win[0].control_key() == hbb::ControlKey::CtrlAltDel);
    const auto cad_lin = build_system_shortcut_events(SystemShortcut::CtrlAltDel, PlatformOs::Linux);
    REQUIRE(cad_lin.size() == 6);
}

// ============================================================================
// 2. Port Forwarding & Multiplexed TCP Tunneling
// ============================================================================

void test_port_forward_and_mux_live_tcp() {
    using namespace rustdesk::port_forward;

    const auto rule = PortForwardRule::parse("13389:127.0.0.1:3389");
    REQUIRE(rule.has_value() && rule->local_port == 13389 && rule->remote_port == 3389 && rule->is_rdp);
    REQUIRE(rule->to_string() == "13389:127.0.0.1:3389");

    // Start a real loopback TCP echo target server.
    auto echo_listener = hbb_common::TcpListener::bind(hbb_common::to_socket_addr("127.0.0.1:0"), true);
    REQUIRE(echo_listener.has_value());
    const uint16_t echo_port = echo_listener->local_addr()->port;
    std::jthread echo_srv([&]() {
        auto conn = echo_listener->accept(5000);
        if (!conn.has_value()) return;
        uint8_t buf[4096];
        while (true) {
            const ssize_t n = ::recv(conn->fd(), buf, sizeof(buf), 0);
            if (n <= 0) break;
            (void)::send(conn->fd(), buf, static_cast<size_t>(n), MSG_NOSIGNAL);
        }
    });

    // Wire client PortForwardMux <-> server PortForwardMux in memory + real TCP endpoints on both ends!
    std::unique_ptr<PortForwardMux> client_mux;
    std::unique_ptr<PortForwardMux> server_mux;
    client_mux = std::make_unique<PortForwardMux>(
        [&](const std::vector<uint8_t>& frame) {
            if (server_mux) server_mux->feed_bytes(frame);
            return true;
        },
        /*is_client=*/true);
    server_mux = std::make_unique<PortForwardMux>(
        [&](const std::vector<uint8_t>& frame) {
            if (client_mux) client_mux->feed_bytes(frame);
            return true;
        },
        /*is_client=*/false);

    MuxTcpTargetBridge target_bridge(*server_mux);
    target_bridge.attach();

    TcpPortForwarder forwarder;
    REQUIRE(forwarder.start_via_mux("127.0.0.1", 0, "127.0.0.1", echo_port, *client_mux));
    const uint16_t local_port = forwarder.bound_port();
    REQUIRE(local_port != 0);

    // Connect a real TCP client to `local_port`, send data through the mux to echo_srv, read reply!
    auto tcp_client =
        hbb_common::TcpFramedStream::connect_host("127.0.0.1:" + std::to_string(local_port), 3000);
    REQUIRE(tcp_client.has_value());
    const std::string payload = "hello-multiplexed-rustdesk-tunnel-1234567890";
    REQUIRE(::send(tcp_client->fd(), payload.data(), payload.size(), MSG_NOSIGNAL) ==
            static_cast<ssize_t>(payload.size()));

    std::string echoed(payload.size(), '\0');
    size_t got = 0;
    while (got < payload.size()) {
        const ssize_t n = ::recv(tcp_client->fd(), echoed.data() + got, payload.size() - got, 0);
        if (n <= 0) break;
        got += static_cast<size_t>(n);
    }
    REQUIRE(got == payload.size());
    REQUIRE(echoed == payload);

    tcp_client.reset();
    forwarder.stop();
    target_bridge.stop_all();
    REQUIRE(client_mux->stats().bytes_tx >= payload.size());
    REQUIRE(server_mux->stats().bytes_rx >= payload.size());
}

// ============================================================================
// 3. Privacy Mode (exclusive ownership, disconnect cleanup, RAII guard, Xvfb)
// ============================================================================

void test_privacy_mode() {
    using namespace rustdesk::privacy_mode;

    auto backend = std::make_shared<InMemoryPrivacyBackend>(true);
    PrivacyModeManager mgr(backend);
    REQUIRE(mgr.supported_impls().size() == 1);
    REQUIRE(mgr.state_for(1) == PrivacyModeState::Off);

    std::string err;
    REQUIRE(mgr.turn_on(1, "", err));
    REQUIRE(mgr.state_for(1) == PrivacyModeState::OnByMe);
    REQUIRE(mgr.state_for(2) == PrivacyModeState::OnByOther);
    REQUIRE(backend->is_on() && backend->input_blocked());

    // Connection 2 cannot steal or disable connection 1's privacy mode.
    REQUIRE(!mgr.turn_on(2, "", err));
    REQUIRE(!mgr.turn_off(2, false));
    REQUIRE(mgr.status().active);

    // Closing connection 1 automatically restores display.
    mgr.on_connection_closed(1);
    REQUIRE(!mgr.status().active);
    REQUIRE(!backend->is_on());

    // ScopedPrivacyMode RAII auto-restores on scope exit.
    {
        ScopedPrivacyMode guard(mgr, 99);
        REQUIRE(guard.enable("", err));
        REQUIRE(mgr.status().active && mgr.status().owner_conn_id == 99);
    }
    REQUIRE(!mgr.status().active);

    // Probe real Linux X11 XRandR backend safely under xvfb-run.
    if (std::getenv("DISPLAY") != nullptr) {
        LinuxX11PrivacyBackend x11;
        (void)x11.is_supported();
    }
}

// ============================================================================
// 4. IPC (real Unix domain socket + Linux SO_PEERCRED + default handler)
// ============================================================================

void test_ipc_and_peercred() {
    using namespace rustdesk::ipc;

    const auto sock_path = std::filesystem::temp_directory_path() /
                           ("cppdesk_ipc_test_" + std::to_string(::getpid()) + ".sock");

    IpcServer srv(PeerAuthPolicy::SameExecutableOrRoot);
    REQUIRE(srv.start(sock_path.string(), make_default_service_ipc_handler()));
    REQUIRE(srv.is_running());

    const auto pong = IpcClient::request(sock_path.string(), IpcData::make_test("hello"), 3000);
    REQUIRE(pong.has_value());
    REQUIRE(pong->kind == DataKind::Test && pong->str_val == "pong:hello");

    const auto id_resp = IpcClient::request(sock_path.string(), IpcData::make_id(), 3000);
    REQUIRE(id_resp.has_value() && id_resp->kind == DataKind::Id && !id_resp->str_val.empty());

    REQUIRE(srv.handled_requests() >= 2);
    REQUIRE(srv.rejected_peers() == 0);
    srv.stop();
}

// ============================================================================
// 5. MCP Stdio JSON-RPC 2.0 Server
// ============================================================================

void test_mcp_stdio() {
    using namespace rustdesk::mcp;

    McpServer mcp("cppdesk-mcp", "1.5.5");
    mcp.register_default_tools();
    REQUIRE(mcp.tool_count() >= 7);

    std::istringstream in(
        R"({"jsonrpc":"2.0","id":1,"method":"initialize"})" "\n"
        R"({"jsonrpc":"2.0","id":2,"method":"tools/list"})" "\n"
        R"({"jsonrpc":"2.0","id":3,"method":"tools/call","params":{"name":"parse_port_forward","arguments":{"spec":"8080:10.0.0.5:3389"}}})" "\n"
        R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"get_status","arguments":{}}})" "\n");
    std::ostringstream out;
    const size_t n = mcp.serve_stdio(in, out);
    REQUIRE(n == 4);
    const std::string res = out.str();
    REQUIRE(res.find("2024-11-05") != std::string::npos);
    REQUIRE(res.find("parse_port_forward") != std::string::npos);
    REQUIRE(res.find("10.0.0.5") != std::string::npos);
    REQUIRE(res.find("rendezvous_server") != std::string::npos);
}

// ============================================================================
// 6. RendezvousMediator (AddrMangle, Ed25519 IdPk & KxParams, Live UDP & TCP)
// ============================================================================

void test_rendezvous_mediator() {
    using namespace rustdesk::rendezvous;

    // AddrMangle IPv4 + IPv6 roundtrip
    {
        const hbb_common::ResolvedAddr a4{AF_INET, "198.51.100.99", 21116};
        const auto m4 = mangle_addr(a4);
        const auto u4 = unmangle_addr(m4.data(), m4.size());
        REQUIRE(u4.has_value() && u4->ip == a4.ip && u4->port == a4.port);

        const hbb_common::ResolvedAddr a6{AF_INET6, "2001:db8::cafe", 21118};
        const auto m6 = mangle_addr(a6);
        const auto u6 = unmangle_addr(m6.data(), m6.size());
        REQUIRE(u6.has_value() && u6->ip == a6.ip && u6->port == a6.port);
    }

    // Ed25519 signed IdPk (with DTLS fingerprint & kx_version) and KxParams
    {
        std::vector<uint8_t> pk(crypto_sign_PUBLICKEYBYTES);
        std::vector<uint8_t> sk(crypto_sign_SECRETKEYBYTES);
        crypto_sign_keypair(pk.data(), sk.data());

        hbb::IdPk idpk;
        idpk.set_id("987654321");
        idpk.set_pk("ephemeral-x25519-key");
        idpk.set_dtls_fingerprint("AA:BB:CC:DD");
        idpk.set_kx_version(1);
        const auto signed_idpk = sign_id_pk(idpk, sk);
        const auto verified = verify_and_parse_id_pk(signed_idpk, pk);
        REQUIRE(verified.has_value());
        REQUIRE(verified->id() == "987654321");
        REQUIRE(verified->dtls_fingerprint() == "AA:BB:CC:DD");
        REQUIRE(verified->kx_version() == 1);

        hbb::KxParams kxp;
        kxp.set_pk(std::string(32, 'K'));
        kxp.set_version(1);
        const auto signed_kxp = sign_kx_params(kxp, sk);
        const auto verified_kxp = verify_and_parse_kx_params(signed_kxp, pk);
        REQUIRE(verified_kxp.has_value() && verified_kxp->version() == 1);

        // Domain separation: IdPk signature cannot verify as KxParams!
        REQUIRE(!verify_and_parse_kx_params(signed_idpk, pk).has_value());
    }

    // OnlineResponse bitfield roundtrip
    {
        const std::vector<bool> flags = {true, false, true, true, false, false, true, false, true};
        const std::string enc = encode_online_states(flags);
        REQUIRE(decode_online_states(enc, flags.size()) == flags);
    }

    // ControlPermissions bitmask
    {
        auto perms = all_control_permissions();
        REQUIRE(has_control_permission(perms, hbb::ControlPermissions::keyboard));
        REQUIRE(has_control_permission(perms, hbb::ControlPermissions::privacy_mode));
        set_control_permission(perms, hbb::ControlPermissions::privacy_mode, false);
        REQUIRE(!has_control_permission(perms, hbb::ControlPermissions::privacy_mode));
    }

    // Live UDP loopback mock hbbs testing RegisterPeer -> RegisterPk -> OK + PunchHole!
    {
        auto mock_hbbs = hbb_common::UdpSocket::bind_host("127.0.0.1:0");
        const uint16_t hbbs_port = mock_hbbs.local_addr()->port;

        std::atomic<bool> saw_punch_sent{false};
        std::jthread hbbs_thread([&]() {
            auto send_pb = [&](const hbb::RendezvousMessage& m, const hbb_common::SocketAddr& to) {
                const std::string raw = m.SerializeAsString();
                mock_hbbs.send_to(reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), to);
            };
            for (int step = 0; step < 4; ++step) {
                hbb_common::SocketAddr from{};
                auto pkt = mock_hbbs.recv_from(from, 3000);
                if (!pkt.has_value()) break;
                hbb::RendezvousMessage in_msg;
                if (!in_msg.ParseFromArray(pkt->data(), static_cast<int>(pkt->size()))) {
                    continue;
                }
                if (in_msg.has_register_peer()) {
                    hbb::RendezvousMessage resp;
                    resp.mutable_register_peer_response()->set_request_pk(true);
                    send_pb(resp, from);
                } else if (in_msg.has_register_pk()) {
                    hbb::RendezvousMessage resp;
                    resp.mutable_register_pk_response()->set_result(hbb::RegisterPkResponse::OK);
                    send_pb(resp, from);
                    // Now send a PunchHole with WebRTC offer to the registered peer!
                    hbb::RendezvousMessage ph;
                    ph.mutable_punch_hole()->set_webrtc_sdp_offer("webrtc://mock-offer");
                    send_pb(ph, from);
                } else if (in_msg.has_punch_hole_sent()) {
                    if (in_msg.punch_hole_sent().webrtc_sdp_answer() == "webrtc://mock-answer") {
                        saw_punch_sent = true;
                        break;
                    }
                }
            }
        });

        MediatorConfig mcfg;
        mcfg.host = "127.0.0.1:" + std::to_string(hbbs_port);
        mcfg.id = "112233445";
        mcfg.uuid = "uuid-test-1";
        mcfg.ed25519_pk.assign(32, 0x55);
        RendezvousMediator med(mcfg);
        med.set_punch_hole_handler([](const hbb::PunchHole& ph) -> std::optional<hbb::PunchHoleSent> {
            hbb::PunchHoleSent s;
            s.set_id("112233445");
            if (!ph.webrtc_sdp_offer().empty()) {
                s.set_webrtc_sdp_answer("webrtc://mock-answer");
            }
            return s;
        });
        REQUIRE(med.start());
        for (int i = 0; i < 60 && !saw_punch_sent.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        med.stop();
        REQUIRE(saw_punch_sent.load());
        const auto st = med.stats();
        REQUIRE(st.key_confirmed);
        REQUIRE(st.punch_holes_handled >= 1);
        REQUIRE(st.webrtc_offers_handled >= 1);
    }

    // Live TCP TestNatRequest probe
    {
        auto tcp_srv = hbb_common::TcpListener::bind(hbb_common::to_socket_addr("127.0.0.1:0"), true);
        REQUIRE(tcp_srv.has_value());
        const uint16_t port = tcp_srv->local_addr()->port;
        std::jthread t([&]() {
            auto conn = tcp_srv->accept(3000);
            if (!conn.has_value()) return;
            auto raw = conn->next_timeout(3000);
            if (!raw.has_value()) return;
            hbb::RendezvousMessage req;
            if (req.ParseFromArray(raw->data(), static_cast<int>(raw->size())) &&
                req.has_test_nat_request()) {
                hbb::RendezvousMessage resp;
                resp.mutable_test_nat_response()->set_port(51234);
                conn->send(resp);
            }
        });
        const auto nat =
            RendezvousMediator::test_nat_type("127.0.0.1:" + std::to_string(port), 3, 3000);
        REQUIRE(nat.has_value() && nat->port() == 51234);
    }
}

}  // namespace

int main() {
    if (sodium_init() < 0) return 1;
    const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_wave3b_home";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);
    ::setenv("HOME", tmp.c_str(), 1);
    ::setenv("XDG_CONFIG_HOME", (tmp / ".config").c_str(), 1);

    test_keyboard_and_shortcuts();
    test_port_forward_and_mux_live_tcp();
    test_privacy_mode();
    test_ipc_and_peercred();
    test_mcp_stdio();
    test_rendezvous_mediator();

    std::filesystem::remove_all(tmp, ec);
    if (g_failures != 0) {
        std::cerr << g_failures << " Wave 3B failure(s)\n";
        return 1;
    }
    std::cout << "test_wave3b_core: keyboard/shortcuts, PortForwardMux live TCP, privacy_mode, "
                 "IPC/SO_PEERCRED, MCP stdio & RendezvousMediator passed.\n";
    return 0;
}
