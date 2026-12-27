// test_port_forward.cpp — тесты для src/port_forward.cpp и src/cli.cpp (step 16).
#include <rustdesk/cli.hpp>
#include <rustdesk/connection.hpp>
#include <rustdesk/port_forward.hpp>
#include <rustdesk/server.hpp>

#include <hbb_common/config.hpp>
#include <hbb_common/mpsc.hpp>
#include <hbb_common/tcp.hpp>
#include <hbb_common/util.hpp>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <future>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

namespace fs = std::filesystem;

namespace {

struct TempHome {
    fs::path dir;
    std::string old_home;
    std::string old_xdg;
    bool had_home = false;
    bool had_xdg = false;

    TempHome() {
        if (const char* h = std::getenv("HOME")) {
            had_home = true;
            old_home = h;
        }
        if (const char* x = std::getenv("XDG_CONFIG_HOME")) {
            had_xdg = true;
            old_xdg = x;
        }
        dir = fs::temp_directory_path() /
              ("cppdesk_test_pf_" + std::to_string(static_cast<long>(::getpid())));
        fs::remove_all(dir);
        fs::create_directories(dir);
        ::setenv("HOME", dir.c_str(), 1);
        ::setenv("XDG_CONFIG_HOME", dir.c_str(), 1);
    }

    ~TempHome() {
        if (had_home) {
            ::setenv("HOME", old_home.c_str(), 1);
        } else {
            ::unsetenv("HOME");
        }
        if (had_xdg) {
            ::setenv("XDG_CONFIG_HOME", old_xdg.c_str(), 1);
        } else {
            ::unsetenv("XDG_CONFIG_HOME");
        }
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

void test_parse_port_forward_arg() {
    std::string err;

    auto opt1 = rustdesk::cli::parse_port_forward_arg("123456789:8080:80", &err);
    assert(opt1.has_value());
    assert(opt1->remote_id == "123456789");
    assert(opt1->local_port == 8080);
    assert(opt1->remote_port == 80);
    assert(opt1->remote_host == "localhost");

    auto opt2 = rustdesk::cli::parse_port_forward_arg("987654:15432:5432:10.0.0.5", &err);
    assert(opt2.has_value());
    assert(opt2->remote_id == "987654");
    assert(opt2->local_port == 15432);
    assert(opt2->remote_port == 5432);
    assert(opt2->remote_host == "10.0.0.5");

    assert(!rustdesk::cli::parse_port_forward_arg("only:two", &err).has_value());
    assert(err == "Wrong port-forward options");

    assert(!rustdesk::cli::parse_port_forward_arg("id:abc:80", &err).has_value());
    assert(err == "Wrong local-port");

    assert(!rustdesk::cli::parse_port_forward_arg("id:8080:xyz", &err).has_value());
    assert(err == "Wrong remote-port");
}

void test_cli_session_password_flow() {
    auto [tx, rx] = hbb_common::mpsc::unbounded_channel<rustdesk::Data>();
    int prompt_calls = 0;
    auto session = rustdesk::cli::Session::create(
        "peer-cli-1", tx, [&](const std::string& prompt) {
            assert(prompt == "Enter password: ");
            ++prompt_calls;
            return prompt_calls == 1 ? "first-pass" : "second-pass";
        });
    assert(prompt_calls == 1);

    session->msgbox("input-password", "Password Required", "");
    auto d1 = rx.recv(1000);
    assert(d1.has_value());
    auto* login1 = std::get_if<rustdesk::DataLogin>(&*d1);
    assert(login1 != nullptr);
    assert(login1->password == "first-pass");
    assert(login1->remember == true);

    session->msgbox("re-input-password", "Wrong Password", "Try again");
    assert(prompt_calls == 2);
    auto d2 = rx.recv(1000);
    assert(d2.has_value());
    auto* login2 = std::get_if<rustdesk::DataLogin>(&*d2);
    assert(login2 != nullptr);
    assert(login2->password == "second-pass");
    assert(login2->remember == true);
}

void test_run_forward_bidirectional() {
    // Создаем два loopback-соединения: client <-> [forward | stream] <-> echo.
    auto echo_listener =
        hbb_common::TcpListener::bind(hbb_common::to_socket_addr("127.0.0.1:0"), false);
    assert(echo_listener.has_value());
    const uint16_t echo_port = echo_listener->local_addr()->port;

    auto front_listener =
        hbb_common::TcpListener::bind(hbb_common::to_socket_addr("127.0.0.1:0"), false);
    assert(front_listener.has_value());
    const uint16_t front_port = front_listener->local_addr()->port;

    std::thread echo_thread([&] {
        auto s = echo_listener->accept(3000);
        assert(s.has_value());
        s->set_raw();
        while (auto data = s->next_timeout(2000)) {
            if (!data->empty()) {
                s->send_bytes(*data);
            }
        }
    });

    std::thread fwd_thread([&] {
        auto front = front_listener->accept(3000);
        assert(front.has_value());
        auto back = hbb_common::TcpFramedStream::connect_host(
            "127.0.0.1:" + std::to_string(echo_port), 3000);
        assert(back.has_value());
        rustdesk::port_forward::run_forward(std::move(*front), std::move(*back));
    });

    auto cli = hbb_common::TcpFramedStream::connect_host(
        "127.0.0.1:" + std::to_string(front_port), 3000);
    assert(cli.has_value());
    cli->set_raw();

    const std::string payload(64 * 1024, 'R');
    assert(cli->send_bytes(std::vector<uint8_t>(payload.begin(), payload.end())));

    std::string received;
    received.reserve(payload.size());
    while (received.size() < payload.size()) {
        auto chunk = cli->next_timeout(3000);
        assert(chunk.has_value());
        received.append(reinterpret_cast<const char*>(chunk->data()), chunk->size());
    }
    assert(received == payload);

    cli.reset();
    fwd_thread.join();
    echo_thread.join();
}

void test_end_to_end_port_forward_with_server() {
    // 1. Настраиваем пароль сервера в изолированном HOME.
    hbb_common::set_password("tunnel-secret-42");
    hbb_common::set_option("custom-rendezvous-server", "127.0.0.1:1");

    // 2. Запускаем целевой TCP echo-сервер.
    auto target_listener =
        hbb_common::TcpListener::bind(hbb_common::to_socket_addr("127.0.0.1:0"), false);
    assert(target_listener.has_value());
    const uint16_t target_port = target_listener->local_addr()->port;

    std::atomic<bool> target_stop{false};
    std::thread target_thread([&] {
        auto s = target_listener->accept(5000);
        if (!s) {
            return;
        }
        s->set_raw();
        while (!target_stop.load()) {
            auto data = s->next_timeout(1000);
            if (!data) {
                if (s->peer_closed()) {
                    break;
                }
                continue;
            }
            if (!data->empty()) {
                s->send_bytes(*data);
            }
        }
    });

    // 3. Запускаем реальный rustdesk::Server + Connection::start на loopback.
    auto srv_listener =
        hbb_common::TcpListener::bind(hbb_common::to_socket_addr("127.0.0.1:0"), false);
    assert(srv_listener.has_value());
    const uint16_t srv_port = srv_listener->local_addr()->port;
    auto server = rustdesk::Server::create();

    std::thread server_thread([&] {
        auto conn = srv_listener->accept(5000);
        if (!conn) {
            return;
        }
        const auto peer = conn->peer_addr().value_or(hbb_common::to_socket_addr("127.0.0.1:1"));
        rustdesk::Connection::start(peer, std::move(*conn), server->next_id(), server);
    });

    // 4. Запускаем port_forward::listen_with_connector с cli::Session (port=0 -> режим RDP).
    auto [tx, rx] = hbb_common::mpsc::unbounded_channel<rustdesk::Data>();
    auto session = rustdesk::cli::Session::create(
        "target-peer-id", tx, [](const std::string&) { return "tunnel-secret-42"; });
    {
        std::lock_guard<std::mutex> lock(session->login_config()->mutex);
        session->login_config()->handler.port_forward = {"127.0.0.1", target_port};
    }

    std::promise<uint16_t> port_promise;
    auto port_future = port_promise.get_future();
    std::atomic<int> rdp_triggers{0};

    std::thread listen_thread([&] {
        rustdesk::port_forward::listen_with_connector(
            session->id(), 0, session, rx,
            [srv_port](const std::string&) {
                auto st = hbb_common::TcpFramedStream::connect_host(
                    "127.0.0.1:" + std::to_string(srv_port), 3000);
                if (!st) {
                    throw std::runtime_error("connect to loopback server failed");
                }
                return std::move(*st);
            },
            [&](uint16_t p) { port_promise.set_value(p); },
            [&](uint16_t) { ++rdp_triggers; });
    });

    const uint16_t listen_port = port_future.get();
    assert(listen_port > 0);
    // При port == 0 должен сработать первоначальный запуск RDP.
    assert(rdp_triggers.load() == 1);

    // 5. Подключаемся как локальный клиент, шлем байты до завершения логина и после.
    auto local_client = hbb_common::TcpFramedStream::connect_host(
        "127.0.0.1:" + std::to_string(listen_port), 3000);
    assert(local_client.has_value());
    local_client->set_raw();

    const std::string msg1 = "early-bytes-before-login|";
    assert(local_client->send_bytes(std::vector<uint8_t>(msg1.begin(), msg1.end())));

    std::string got1;
    while (got1.size() < msg1.size()) {
        auto chunk = local_client->next_timeout(5000);
        assert(chunk.has_value());
        got1.append(reinterpret_cast<const char*>(chunk->data()), chunk->size());
    }
    assert(got1 == msg1);

    const std::string msg2 = "steady-state-tunnel-data-1234567890";
    assert(local_client->send_bytes(std::vector<uint8_t>(msg2.begin(), msg2.end())));
    std::string got2;
    while (got2.size() < msg2.size()) {
        auto chunk = local_client->next_timeout(5000);
        assert(chunk.has_value());
        got2.append(reinterpret_cast<const char*>(chunk->data()), chunk->size());
    }
    assert(got2 == msg2);

    // Проверяем DataNewRdp и завершение по DataClose.
    tx.send(rustdesk::DataNewRdp{});
    for (int i = 0; i < 50 && rdp_triggers.load() < 2; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(rdp_triggers.load() == 2);

    local_client.reset();
    tx.send(rustdesk::DataClose{});
    listen_thread.join();

    target_stop.store(true);
    server_thread.join();
    target_thread.join();
}

}  // namespace

int main(int argc, char** argv) {
    // start_ipc может перезапустить текущий бинарь с --cm; дочерний процесс
    // сразу завершается, не запускает тесты повторно.
    if (argc > 1 && std::string(argv[1]) == "--cm") {
        return 0;
    }
    TempHome home;
    test_parse_port_forward_arg();
    test_cli_session_password_flow();
    test_run_forward_bidirectional();
    test_end_to_end_port_forward_with_server();
    std::cout << "test_port_forward: all checks passed\n";
    return 0;
}
