// SPDX-License-Identifier: AGPL-3.0-only
// test_fingerprint.cpp — M04 fingerprint: AES helpers, info fields, caching.
#include <hbb_common/fingerprint.hpp>

#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

#define REQUIRE(cond)                                                            \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::fflush(stderr);                                                 \
            throw std::runtime_error(#cond);                                     \
        }                                                                        \
    } while (0)

void test_aes_helpers() {
    using hbb_common::add_round_key;
    using hbb_common::expand_key;
    using hbb_common::gf_mul;
    REQUIRE(gf_mul(0x57, 0x83) == 0xc1);
    REQUIRE(gf_mul(0x00, 0x83) == 0x00);
    REQUIRE(gf_mul(0x01, 0x83) == 0x83);

    std::array<uint8_t, 16> key = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                                   0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
    const auto round_keys = expand_key(key);
    REQUIRE(round_keys.size() == 11);
    // AES-128 key schedule for the 000102...0f key (FIPS-197 C.1 vector),
    // last round key.
    const std::array<uint8_t, 16> last = {0x13, 0x11, 0x1d, 0x7f, 0xe3, 0x94, 0x4a, 0x17,
                                          0xf3, 0x07, 0xa7, 0x8b, 0x4d, 0x2b, 0x30, 0xc5};
    REQUIRE(round_keys[10] == last);

    std::array<uint8_t, 16> state = {0};
    add_round_key(state, last);
    REQUIRE(state == last);
}

void test_info_and_fingerprint() {
    using namespace hbb_common;
    const auto info = get_fingerprinting_info();
    REQUIRE(info.eol == "\n");
    REQUIRE(info.endianness == "LE");
    REQUIRE(info.platform == "linux");
    REQUIRE(!info.arch.empty());
    REQUIRE(info.id.size() == 16);
    REQUIRE(info.addr.size() == 16);
    REQUIRE(!info.cores.empty());
    REQUIRE(!info.physical_cores.empty());
    REQUIRE(!info.mem_total.empty());

    const auto all = get_fingerprint();
    REQUIRE(all.size() == 64 + 32);  // SHA-512 + two encrypted blocks
    const auto again = get_fingerprint();
    REQUIRE(all == again);  // cached and deterministic

    const auto only_id = get_fingerprint(std::vector<std::string>{"id"}, std::nullopt);
    REQUIRE(only_id.size() == 64 + 32);
    const auto only_id2 = get_fingerprint(std::vector<std::string>{"id"});
    REQUIRE(only_id == only_id2);

    const auto empty = get_fingerprint(std::vector<std::string>{}, std::nullopt);
    REQUIRE(empty.size() == 64);  // empty buffer -> no AES blocks

    const auto except_addr =
        get_fingerprint(std::nullopt, std::vector<std::string>{"addr"});
    REQUIRE(except_addr.size() == 64 + 32);
    REQUIRE(except_addr != all);
}

}  // namespace

int main() {
    try {
        test_aes_helpers();
        test_info_and_fingerprint();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_fingerprint exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_fingerprint: all checks passed\n");
    return 0;
}
