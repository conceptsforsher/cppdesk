// SPDX-License-Identifier: AGPL-3.0-only
// test_base.cpp — tests for libs/base: generated option keys and KeyboardMode.
#include <base/config/keys.hpp>
#include <base/keyboard.hpp>
#include <hbb_common/config_keys.hpp>

#include <cstdio>
#include <stdexcept>
#include <string>

namespace {

#define REQUIRE(cond)                                                            \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::fflush(stderr);                                                 \
            throw std::runtime_error(#cond);                                     \
        }                                                                        \
    } while (0)

void test_keys() {
    using namespace base::config::keys;
    REQUIRE(std::string(OPTION_VIEW_STYLE) == "view_style");
    REQUIRE(std::string(OPTION_VIEW_ONLY) == "view_only");
    REQUIRE(std::string(OPTION_ENABLE_WEBRTC) == "enable-webrtc");
    // The hbb_common key is re-exported through `using namespace`.
    REQUIRE(std::string(hbb_common::config::keys::OPTION_LANGUAGE) == "lang");
    REQUIRE(std::string(OPTION_LANGUAGE) == "lang");
    REQUIRE(KEYS_DISPLAY_SETTINGS_COUNT == 30);
    REQUIRE(KEYS_LOCAL_SETTINGS_COUNT == 50);
    REQUIRE(KEYS_SETTINGS_COUNT == 65);
    REQUIRE(KEYS_BUILDIN_SETTINGS_COUNT == 51);
    REQUIRE(std::string(KEYS_SETTINGS[0]) == "access-mode");
    REQUIRE(std::string(KEYS_BUILDIN_SETTINGS[KEYS_BUILDIN_SETTINGS_COUNT - 1]) ==
            "quit-button-text");
}

void test_keyboard_mode() {
    using base::keyboard::from_str;
    using base::keyboard::modes;
    using base::keyboard::to_string;
    REQUIRE(to_string(hbb::Legacy) == "legacy");
    REQUIRE(to_string(hbb::Map) == "map");
    REQUIRE(to_string(hbb::Translate) == "translate");
    REQUIRE(to_string(hbb::Auto) == "auto");
    for (const auto m : modes()) {
        REQUIRE(from_str(to_string(m)) == std::optional<hbb::KeyboardMode>(m));
    }
    REQUIRE(!from_str("bogus").has_value());
    REQUIRE(modes().size() == 4);
}

}  // namespace

int main() {
    try {
        test_keys();
        test_keyboard_mode();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_base exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_base: all checks passed\n");
    return 0;
}
