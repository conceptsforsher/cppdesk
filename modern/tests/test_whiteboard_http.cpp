// SPDX-License-Identifier: AGPL-3.0-only
// test_whiteboard_http.cpp — tests for whiteboard coalescing/Cairo rendering & hbbs_http client/downloader/uploader/sync.
#include <rustdesk/hbbs_http.hpp>
#include <rustdesk/whiteboard.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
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

void test_whiteboard() {
    using namespace rustdesk::whiteboard;

    // ARGB -> RGBA unpack
    const auto [r, g, b, a] = argb_to_rgba(0x80112233);
    REQUIRE(r == 0x11 && g == 0x22 && b == 0x33 && a == 0x80);

    // Event JSON roundtrip
    Cursor c{120.5f, 240.25f, 0xFFFF0000, 1, "Alice"};
    const auto ev = CustomEvent::make_cursor(c);
    const auto parsed = CustomEvent::from_json(ev.to_json());
    REQUIRE(parsed.kind == CustomEventKind::Cursor);
    REQUIRE(parsed.cursor.text == "Alice");
    REQUIRE(parsed.cursor.argb == 0xFFFF0000);
    REQUIRE(parsed.cursor.btns == 1);
    REQUIRE(CustomEvent::from_json(CustomEvent::make_clear().to_json()).kind == CustomEventKind::Clear);
    REQUIRE(CustomEvent::from_json(CustomEvent::make_exit().to_json()).kind == CustomEventKind::Exit);

    // Coalescing: 1-in-4 move forwarding + click flush
    std::vector<std::pair<std::string, CustomEvent>> received;
    WhiteboardClient client([&](const std::string& k, const CustomEvent& e) { received.emplace_back(k, e); });
    const std::string key = get_key_cursor(7);
    client.register_key(key);
    REQUIRE(client.active_connections() == 1);
    for (int i = 1; i <= 3; ++i) {
        client.update(key, CustomEvent::make_cursor({static_cast<float>(i * 10), 20.0f, 0xFF00FF00, 0, "Bob"}));
    }
    REQUIRE(received.empty());  // 3 moves buffered
    client.update(key, CustomEvent::make_cursor({40.0f, 20.0f, 0xFF00FF00, 0, "Bob"}));
    REQUIRE(received.size() == 1);  // 4th move emitted
    client.update(key, CustomEvent::make_cursor({0.0f, 0.0f, 0xFF00FF00, 1, "Bob"}));
    REQUIRE(received.size() == 2);  // click uses last cursor pos (40, 20)
    REQUIRE(received.back().second.cursor.x == 40.0f);
    client.unregister_key(key);
    REQUIRE(client.active_connections() == 0);
    REQUIRE(received.size() == 4);  // Clear + Exit

    // Cairo offscreen rendering draws non-zero pixels for cursor + ripple
    std::vector<Ripple> ripples{Ripple{100.0f, 100.0f, std::chrono::steady_clock::now() - std::chrono::milliseconds(100)}};
    const auto frame = render_whiteboard_frame(200, 200, {c}, ripples);
    REQUIRE(frame.argb32.size() == 200 * 200 * 4);
    bool any_nonzero = false;
    for (uint8_t px : frame.argb32) {
        if (px != 0) {
            any_nonzero = true;
            break;
        }
    }
    REQUIRE(any_nonzero);
}

void test_hbbs_http() {
    using namespace rustdesk::hbbs_http;

    // TLS URL proxy resolution
    hbb_common::Socks5Server https_proxy{"https://proxy.example:8443", "", ""};
    REQUIRE(get_url_for_tls("http://api.example/v1", https_proxy) == "https://proxy.example:8443");
    REQUIRE(get_url_for_tls("https://api.example/v1", https_proxy) == "https://api.example/v1");

    // OIDC URL safety check
    REQUIRE(is_safe_oidc_redirect_url("https://idp.example/auth"));
    REQUIRE(is_safe_oidc_redirect_url("http://127.0.0.1:8080/auth"));
    REQUIRE(!is_safe_oidc_redirect_url("file:///etc/passwd"));
    REQUIRE(!is_safe_oidc_redirect_url("javascript:alert(1)"));

    // StrategyOptions JSON roundtrip
    StrategyOptions st;
    st.config_options["verification-method"] = "use-permanent-password";
    st.extra["custom"] = "1";
    const auto st2 = StrategyOptions::from_json(st.to_json());
    REQUIRE(st2.config_options.at("verification-method") == "use-permanent-password");
    REQUIRE(st2.extra.at("custom") == "1");

    // Strict HTTPS rejects plain http://
    bool strict_rejected = false;
    try {
        (void)request_strict_https("GET", "http://127.0.0.1:1/test");
    } catch (...) {
        strict_rejected = true;
    }
    REQUIRE(strict_rejected);

    // Live loopback HTTP server testing request(), DownloadManager, and RecordUploader!
    const int srv = ::socket(AF_INET, SOCK_STREAM, 0);
    REQUIRE(srv >= 0);
    int one = 1;
    ::setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    REQUIRE(::bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    REQUIRE(::listen(srv, 16) == 0);
    socklen_t alen = sizeof(addr);
    REQUIRE(::getsockname(srv, reinterpret_cast<sockaddr*>(&addr), &alen) == 0);
    const uint16_t port = ntohs(addr.sin_port);

    std::atomic<int> req_count{0};
    std::atomic<bool> stop{false};
    std::thread server_thread([&]() {
        timeval tv{0, 100'000};
        ::setsockopt(srv, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        while (!stop.load()) {
            const int c = ::accept(srv, nullptr, nullptr);
            if (c < 0) continue;
            req_count.fetch_add(1);
            char buf[2048]{};
            const ssize_t n = ::recv(c, buf, sizeof(buf) - 1, 0);
            const std::string req_str(buf, n > 0 ? static_cast<size_t>(n) : 0);
            std::string body = (req_str.find("/download") != std::string::npos) ? "hello-dl" : R"({"ok":true})";
            const std::string resp = "HTTP/1.1 200 OK\r\nContent-Length: " +
                                     std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            (void)::send(c, resp.data(), resp.size(), 0);
            ::close(c);
        }
    });

    const std::string base_url = "http://127.0.0.1:" + std::to_string(port);
    const auto r = request("GET", base_url + "/ping");
    REQUIRE(r.is_success());
    REQUIRE(r.body == R"({"ok":true})");

    // DownloadManager loopback download
    DownloadOptions dl_opts{8, "", true};
    const std::string dl_id = DownloadManager::download_file(base_url + "/download", std::nullopt, dl_opts);
    for (int i = 0; i < 50; ++i) {
        auto dd = DownloadManager::get_download_data(dl_id);
        if (dd.finished || dd.error.has_value()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    const auto dd = DownloadManager::get_download_data(dl_id);
    REQUIRE(dd.finished && !dd.error.has_value());
    REQUIRE(std::string(dd.data.begin(), dd.data.end()) == "hello-dl");
    DownloadManager::remove(dl_id);

    // RecordUploader loopback NewFile -> WriteTail -> RemoveFile
    const auto rec_path = std::filesystem::temp_directory_path() / "cppdesk_rec_test.webm";
    {
        std::ofstream f(rec_path, std::ios::binary | std::ios::trunc);
        f << "WEBM-MOCK-STREAM-DATA";
    }
    RecordUploader uploader(base_url, false);
    uploader.handle_event({RecordEventKind::NewFile, rec_path.string()});
    REQUIRE(uploader.running());
    uploader.handle_event({RecordEventKind::WriteTail, {}});
    REQUIRE(uploader.uploaded_bytes() == 21);
    uploader.handle_event({RecordEventKind::RemoveFile, {}});
    REQUIRE(!uploader.running());
    std::filesystem::remove(rec_path);

    stop.store(true);
    ::close(srv);
    server_thread.join();
    REQUIRE(req_count.load() >= 5);
}

}  // namespace

int main() {
    test_whiteboard();
    test_hbbs_http();
    if (g_failures != 0) {
        std::cerr << g_failures << " whiteboard/http failure(s)\n";
        return 1;
    }
    std::cout << "test_whiteboard_http_modern: whiteboard Cairo rendering & hbbs_http loopback tests passed.\n";
    return 0;
}
