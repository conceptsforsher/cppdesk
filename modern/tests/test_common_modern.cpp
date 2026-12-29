// SPDX-License-Identifier: AGPL-3.0-only
// test_common_modern.cpp — M07 src/common capability gates.
#include <rustdesk/common.hpp>

#include <hbb_common/lib.hpp>

#include <cstdio>
#include <stdexcept>

namespace {

#define REQUIRE(cond) \
    do { if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d\n", __FILE__, __LINE__); \
        throw std::runtime_error(#cond); } } while (0)

void test_version_gates() {
    using namespace rustdesk;
    REQUIRE(is_support_multi_ui_session("1.2.3") == false);
    REQUIRE(is_support_multi_ui_session("1.2.4") == true);
    REQUIRE(is_peer_naming_cursors_by_content(hbb_common::get_version_number("1.5.0")));
    REQUIRE(!is_peer_naming_cursors_by_content(hbb_common::get_version_number("1.4.9")));
    REQUIRE(is_support_screenshot("1.4.0"));
    REQUIRE(!is_support_screenshot("1.3.9"));
    REQUIRE(is_support_file_transfer_resume("1.4.2"));
    REQUIRE(!is_support_file_transfer_resume("1.4.1"));
    REQUIRE(is_support_relative_mouse_mode("1.4.5"));
    REQUIRE(!is_support_relative_mouse_mode("1.4.4"));
}

void test_numlock() {
    hbb::KeyEvent e;
    e.set_control_key(hbb::Numpad5);
    REQUIRE(rustdesk::valid_for_numlock(e));

    hbb::KeyEvent d;
    d.set_control_key(hbb::Decimal);
    REQUIRE(rustdesk::valid_for_numlock(d));

    hbb::KeyEvent x;
    x.set_control_key(hbb::Alt);
    REQUIRE(!rustdesk::valid_for_numlock(x));
}

void test_identity() {
    REQUIRE(!rustdesk::whoami_hostname().empty());
    REQUIRE(rustdesk::hostname() == rustdesk::whoami_hostname());
    REQUIRE(rustdesk::username().find('\0') == std::string::npos);
}

}  // namespace

int main() {
    try {
        test_version_gates();
        test_numlock();
        test_identity();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_common_modern exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_common_modern: all checks passed\n");
    return 0;
}
