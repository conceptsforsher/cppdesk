// SPDX-License-Identifier: AGPL-3.0-only
// test_config.cpp — M03 config subset: paths, options, ID/key pair, peers.
#include <hbb_common/config.hpp>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>

#include <unistd.h>

namespace fs = std::filesystem;

namespace {

#define REQUIRE(cond)                                                            \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::fflush(stderr);                                                 \
            throw std::runtime_error(#cond);                                     \
        }                                                                        \
    } while (0)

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
              ("cppdesk_modern_cfg_" + std::to_string(static_cast<long>(::getpid())));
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

void test_paths() {
    using hbb_common::Config;
    REQUIRE(Config::get_home() != fs::path());
    REQUIRE(Config::file().filename() == "RustDesk.toml");
    REQUIRE(hbb_common::Config2::file().filename() == "RustDesk2.toml");
    const auto ipc = Config::ipc_path("");
    REQUIRE(ipc.find("/tmp/RustDesk-") == 0);
    REQUIRE(ipc.find("ipc") != std::string::npos);
    REQUIRE(Config::ipc_path("_service").find("/tmp/RustDesk-service/") == 0);
    REQUIRE(Config::icon_path().filename() == "icons");
    REQUIRE(Config::log_path().filename() == "RustDesk");
}

void test_options() {
    using hbb_common::Config2;
    using hbb_common::option2bool;
    Config2::set_option("custom-rendezvous-server", "1.2.3.4");
    REQUIRE(Config2::get_option("custom-rendezvous-server") == "1.2.3.4");
    REQUIRE(Config2::get_option("missing") == "");

    Config2::set_option("enable-webrtc", "N");
    REQUIRE(!Config2::get_bool_option("enable-webrtc"));
    Config2::set_option("enable-webrtc", "Y");
    REQUIRE(Config2::get_bool_option("enable-webrtc"));
    Config2::set_option("allow-websocket", "N");
    REQUIRE(!Config2::get_bool_option("allow-websocket"));
    Config2::set_option("allow-websocket", "Y");
    REQUIRE(Config2::get_bool_option("allow-websocket"));

    REQUIRE(option2bool("enable-x", ""));
    REQUIRE(!option2bool("allow-x", ""));
    REQUIRE(option2bool("allow-x", "Y"));
    REQUIRE(!option2bool("other", "N"));

    Config2::set_nat_type(2);
    REQUIRE(Config2::get_nat_type() == 2);
    Config2::set_serial(7);
    REQUIRE(Config2::get_serial() == 7);
    Config2::set_unlock_pin("1234");
    REQUIRE(Config2::get_unlock_pin() == "1234");

    REQUIRE(!Config2::is_proxy());
    Config2::set_socks(hbb_common::Socks5Server{"socks5://127.0.0.1:1080", "u", "p"});
    REQUIRE(Config2::is_proxy());
    REQUIRE(Config2::get_network_type() == hbb_common::NetworkType::ProxySocks);
    // Round-trip through disk.
    const auto loaded = Config2::load();
    REQUIRE(loaded.options.at("custom-rendezvous-server") == "1.2.3.4");
    REQUIRE(loaded.nat_type == 2);
    REQUIRE(loaded.unlock_pin == "1234");
    REQUIRE(loaded.socks.has_value());
    REQUIRE(loaded.socks->proxy == "socks5://127.0.0.1:1080");
}

void test_identity() {
    using hbb_common::Config;
    const std::string auto_id = Config::get_auto_id();
    REQUIRE(!auto_id.empty());
    Config::set_id("123456789");
    REQUIRE(Config::get_id() == "123456789");
    REQUIRE(Config::load().id == "123456789");

    Config::set_key_confirmed(true);
    REQUIRE(Config::get_key_confirmed());
    Config::set_salt("salt-value");
    REQUIRE(Config::get_salt() == "salt-value");
    Config::set_password("pw-value");
    REQUIRE(Config::get_password() == "pw-value");

    const auto kp = Config::get_key_pair();
    REQUIRE(kp.first.size() == 64);  // crypto_sign_SECRETKEYBYTES
    REQUIRE(kp.second.size() == 32); // crypto_sign_PUBLICKEYBYTES
    const auto kp2 = Config::get_key_pair();
    REQUIRE(kp.first == kp2.first);
    REQUIRE(kp.second == kp2.second);
    REQUIRE(Config::load().key_pair.first == kp.first);
}

void test_peer_config() {
    using hbb_common::PeerConfig;
    PeerConfig c;
    c.size = {10, 20, 1280, 720};
    c.size_ft = {1, 2, 800, 600};
    c.view_style = "adaptive";
    c.image_quality = "best";
    c.custom_image_quality = {1000, 30};
    c.show_remote_cursor = true;
    c.disable_audio = true;
    c.port_forwards = {{8080, "10.0.0.5", 80}, {15432, "localhost", 5432}};
    c.options["remote_dir"] = "/tmp";
    c.options["rdp_password"] = "secret";
    c.info = {"alice", "workstation", "Linux"};
    c.transfer.write_jobs = {"job-a", "job-b"};
    c.transfer.read_jobs = {"job-c"};
    c.store("peer1");

    const auto d = PeerConfig::load("peer1");
    REQUIRE(d.size == c.size);
    REQUIRE(d.size_ft == c.size_ft);
    REQUIRE(d.view_style == c.view_style);
    REQUIRE(d.image_quality == c.image_quality);
    REQUIRE(d.custom_image_quality == c.custom_image_quality);
    REQUIRE(d.show_remote_cursor);
    REQUIRE(d.disable_audio);
    REQUIRE(d.port_forwards == c.port_forwards);
    REQUIRE(d.options.at("rdp_password") == "secret");
    REQUIRE(d.info == c.info);
    REQUIRE(d.transfer == c.transfer);

    const auto all = PeerConfig::peers();
    bool found = false;
    for (const auto& [id, tp, cfg] : all) {
        if (id == "peer1") {
            found = true;
            REQUIRE(cfg.info.username == "alice");
            REQUIRE(tp != std::chrono::system_clock::time_point{});
        }
    }
    REQUIRE(found);

    PeerConfig::remove("peer1");
    REQUIRE((PeerConfig::load("peer1").size == hbb_common::Size{0, 0, 0, 0}));
}

}  // namespace

int main() {
    try {
        TempHome home;
        test_paths();
        test_options();
        test_identity();
        test_peer_config();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_config exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_config: all checks passed\n");
    return 0;
}
