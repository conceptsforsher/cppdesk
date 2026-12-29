// SPDX-License-Identifier: AGPL-3.0-only
// test_custom_server.cpp — M07c custom server parsing (upstream cases).
#include <rustdesk/custom_server.hpp>

#include <cstdio>
#include <stdexcept>

namespace {

#define REQUIRE(cond) \
    do { if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d\n", __FILE__, __LINE__); \
         throw std::runtime_error("check"); } } while (0)

rustdesk::CustomServer cs(const char* key, const char* host, const char* api, const char* relay) {
    return rustdesk::CustomServer{key, host, api, relay};
}

void test_host_forms() {
    using rustdesk::get_custom_server_from_string;
    REQUIRE(get_custom_server_from_string(
                "rustdesk-host=server.example.net,key=Zm9vYmFyLiwyCg==,api=abc.exe") ==
            cs("Zm9vYmFyLiwyCg==", "server.example.net", "abc", ""));
    REQUIRE(get_custom_server_from_string(
                "rustdesk-Host=server.example.net,Key=Zm9vYmFyLiwyCg==,RELAY=server.example.net.exe") ==
            cs("Zm9vYmFyLiwyCg==", "server.example.net", "", "server.example.net"));
    REQUIRE(get_custom_server_from_string(
                "C:\\Users\\İsmail\\Downloads\\rustdesk-host=server.example.net,key=Zm9vYmFyLiwyCg==.exe") ==
            cs("Zm9vYmFyLiwyCg==", "server.example.net", "", ""));
}

const char* kLic =
    "0nI900VsFHZVBVdIlncwpHS4V0bOZ0dtVldrpVO4JHdCp0YV5WdzUGZzdnYRVjI6ISeltmIsISMuEjLx4SMiojI0N3boJye";

void test_licensed_forms() {
    using rustdesk::get_custom_server_from_string;
    const auto want = cs("5Qbwsde3unUcJBtrx9ZkvUmwFNoExHzpryHuPUdqlWM=", "1.1.1.1", "", "");
    const std::string base = kLic;
    for (const std::string& form : {
             "rustdesk-licensed-" + base,
             "rustdesk-licensed-" + base + "(1).exe",
             "rustdesk--" + base + "(1).exe",
             "rustdesk-licensed-" + base + " (1).exe",
             "rustdesk-licensed-" + base + " (1) (2).exe",
             "rustdesk-licensed-" + base + "--abc.exe",
             "rustdesk-licensed--" + base + "--.exe",
             "rustdesk-licensed---" + base + "--.exe",
             "rustdesk-licensed-=" + base + ".exe",
             "=" + base + ".exe",
         }) {
        REQUIRE(get_custom_server_from_string(form) == want);
    }
    bool threw = false;
    try {
        get_custom_server_from_string("rustdesk-licensed-==" + base + ".exe");
    } catch (const std::runtime_error&) {
        threw = true;
    }
    REQUIRE(threw);
}

}  // namespace

int main() {
    try {
        test_host_forms();
        test_licensed_forms();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_custom_server exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_custom_server: all checks passed\n");
    return 0;
}
