// SPDX-License-Identifier: AGPL-3.0-only
// test_hbb_common.cpp — upstream-derived tests for the first modern slice:
// lib.rs helpers, bytes_codec, compress, mem, sh, log_throttle, rx_probe.
#include <hbb_common/bytes_codec.hpp>
#include <hbb_common/compress.hpp>
#include <hbb_common/lib.hpp>
#include <hbb_common/log_throttle.hpp>
#include <hbb_common/mem.hpp>
#include <hbb_common/rx_probe.hpp>
#include <hbb_common/sh.hpp>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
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

void test_codec() {
    using hbb_common::BytesCodec;
    // test_codec1
    {
        BytesCodec codec;
        std::vector<uint8_t> buf;
        std::vector<uint8_t> bytes(0x3F, 1);
        codec.encode(bytes, buf);
        REQUIRE(buf.size() == 0x3F + 1);
        const auto buf_saved = buf;
        auto res = codec.decode(buf);
        REQUIRE(res.has_value());
        REQUIRE(res->size() == 0x3F);
        REQUIRE((*res)[0] == 1);

        BytesCodec codec2;
        std::vector<uint8_t> buf2;
        REQUIRE(!codec2.decode(buf2).has_value());
        buf2.insert(buf2.end(), buf_saved.begin(), buf_saved.begin() + 1);
        REQUIRE(!codec2.decode(buf2).has_value());
        buf2.insert(buf2.end(), buf_saved.begin() + 1, buf_saved.end());
        auto res2 = codec2.decode(buf2);
        REQUIRE(res2.has_value());
        REQUIRE(res2->size() == 0x3F);
    }
    // test_codec2
    {
        BytesCodec codec;
        std::vector<uint8_t> buf;
        codec.encode(nullptr, 0, buf);
        REQUIRE(buf.size() == 1);
        std::vector<uint8_t> bytes(0x3F + 1, 2);
        codec.encode(bytes, buf);
        REQUIRE(buf.size() == 0x3F + 2 + 2);
        auto r1 = codec.decode(buf);
        REQUIRE(r1.has_value() && r1->empty());
        auto r2 = codec.decode(buf);
        REQUIRE(r2.has_value());
        REQUIRE(r2->size() == 0x3F + 1);
        REQUIRE((*r2)[0] == 2);
    }
    // test_codec4
    {
        BytesCodec codec;
        std::vector<uint8_t> buf;
        std::vector<uint8_t> bytes(0x3FFF, 4);
        codec.encode(bytes, buf);
        REQUIRE(buf.size() == 0x3FFF + 2);
        auto res = codec.decode(buf);
        REQUIRE(res.has_value() && res->size() == 0x3FFF && (*res)[0] == 4);
    }
    // test_codec5
    {
        BytesCodec codec;
        std::vector<uint8_t> buf;
        std::vector<uint8_t> bytes(0x3FFFFF, 5);
        codec.encode(bytes, buf);
        REQUIRE(buf.size() == 0x3FFFFF + 3);
        auto res = codec.decode(buf);
        REQUIRE(res.has_value() && res->size() == 0x3FFFFF && (*res)[0] == 5);
    }
    // test_codec6
    {
        BytesCodec codec;
        std::vector<uint8_t> buf;
        std::vector<uint8_t> bytes(0x3FFFFF + 1, 6);
        codec.encode(bytes, buf);
        REQUIRE(buf.size() == 0x3FFFFF + 4 + 1);
        const auto buf_saved = buf;
        auto res = codec.decode(buf);
        REQUIRE(res.has_value() && res->size() == 0x3FFFFF + 1 && (*res)[0] == 6);

        // Partial delivery: header byte, five more header/payload bytes, then the rest.
        BytesCodec codec2;
        std::vector<uint8_t> buf2;
        buf2.insert(buf2.end(), buf_saved.begin(), buf_saved.begin() + 1);
        REQUIRE(!codec2.decode(buf2).has_value());
        buf2.insert(buf2.end(), buf_saved.begin() + 1, buf_saved.begin() + 6);
        REQUIRE(!codec2.decode(buf2).has_value());
        buf2.insert(buf2.end(), buf_saved.begin() + 6, buf_saved.end());
        auto res2 = codec2.decode(buf2);
        REQUIRE(res2.has_value() && res2->size() == 0x3FFFFF + 1 && (*res2)[0] == 6);
    }
    // max_packet_length_refuses_on_the_header
    {
        const size_t cap = 128 * 1024;
        auto header = [](size_t n) {
            std::vector<uint8_t> buf;
            const uint32_t h = static_cast<uint32_t>((n << 2) | 0x3);
            buf.push_back(static_cast<uint8_t>(h & 0xFF));
            buf.push_back(static_cast<uint8_t>((h >> 8) & 0xFF));
            buf.push_back(static_cast<uint8_t>((h >> 16) & 0xFF));
            buf.push_back(static_cast<uint8_t>(h >> 24));
            return buf;
        };
        BytesCodec at_cap;
        at_cap.set_max_packet_length(cap);
        auto buf = header(cap);
        REQUIRE(!at_cap.decode(buf).has_value());

        BytesCodec over;
        over.set_max_packet_length(cap);
        auto buf2 = header(cap + 1);
        bool threw = false;
        try {
            (void)over.decode(buf2);
        } catch (const std::length_error&) {
            threw = true;
        }
        REQUIRE(threw);
    }
}

void test_addr_mangle() {
    using hbb_common::AddrMangle;
    using hbb_common::parse_socket_addr;
    using hbb_common::to_string;
    for (const char* s : {"192.168.16.32:21116", "127.0.0.1:8080", "0.0.0.0:1"}) {
        auto a = parse_socket_addr(s);
        REQUIRE(a.has_value());
        const auto bytes = AddrMangle::encode(*a);
        const auto b = AddrMangle::decode(bytes);
        REQUIRE(to_string(*a) == to_string(b));
    }
    // IPv6 and IPv4-mapped forms from upstream tests.
    const char* v6[] = {"[2001:db8::1]:8080", "[2001:db8:ff::1111]:80", "[ef::fe]:8080",
                        "[::1]:8080"};
    for (const char* s : v6) {
        auto a = parse_socket_addr(s);
        REQUIRE(a.has_value());
        auto b = AddrMangle::decode(AddrMangle::encode(*a));
        REQUIRE(to_string(*a) == to_string(b));
    }
    for (const char* s : {"[::ffff:127.0.0.1]:8080", "[::127.0.0.1]:8080"}) {
        auto a = parse_socket_addr(s);
        REQUIRE(a.has_value());
        auto b = AddrMangle::decode(AddrMangle::encode(*a));
        REQUIRE(to_string(b) == "127.0.0.1:8080");
    }
}

void test_versions_and_ids() {
    using hbb_common::get_version_from_url;
    using hbb_common::get_version_number;
    REQUIRE(get_version_number("1.1.10") == 1001100);
    REQUIRE(get_version_number("1.1.10-1") == 1001101);
    REQUIRE(get_version_number("1.1.11-1") == 1001111);
    REQUIRE(get_version_number("1.2.3") == 1002030);
    REQUIRE(get_version_from_url("https://x/rustdesk-1.2.3") == "1.2.3");
    // Literal upstream behaviour: when the last '-' is closer to the end than
    // the last '.', the suffix after that '-' is returned ("...-beta" -> "beta").
    REQUIRE(get_version_from_url("https://x/rustdesk-1.2.3-beta") == "beta");
    REQUIRE(hbb_common::is_valid_custom_id("abc-def"));
    REQUIRE(!hbb_common::is_valid_custom_id("1abc-def"));
    REQUIRE(!hbb_common::is_valid_custom_id("abc"));
}

void test_ip_predicates() {
    using namespace hbb_common;
    REQUIRE(is_ipv6_str("1:2:3"));
    REQUIRE(is_ipv6_str("[ab:2:3]:12"));
    REQUIRE(is_ipv6_str("[ABEF:2a:3]:12"));
    REQUIRE(!is_ipv6_str("[ABEG:2a:3]:12"));
    REQUIRE(!is_ipv6_str("1[ab:2:3]:12"));
    REQUIRE(!is_ipv6_str("1.1.1.1"));
    REQUIRE(is_ip_str("1.1.1.1"));
    REQUIRE(!is_ipv6_str("1:2:"));
    REQUIRE(is_ipv6_str("1:2::0"));
    REQUIRE(is_ipv6_str("[1:2::0]:1"));
    REQUIRE(!is_ipv6_str("[1:2::0]:"));

    REQUIRE(is_ipv4_str("1.2.3.4"));
    REQUIRE(is_ipv4_str("1.2.3.4:90"));
    REQUIRE(is_ipv4_str("0.0.0.0"));
    REQUIRE(is_ipv4_str("255.255.255.255"));
    REQUIRE(!is_ipv4_str("256.0.0.0"));
    REQUIRE(!is_ipv4_str("192.168.0.1/24"));
    REQUIRE(!is_ipv4_str("192.168..1"));

    REQUIRE(!is_domain_port_str("a:12"));
    REQUIRE(!is_domain_port_str("a.b.c:12"));
    REQUIRE(is_domain_port_str("test.com:12"));
    REQUIRE(is_domain_port_str("test-UPPER.com:12"));
    REQUIRE(!is_domain_port_str("under_score:12"));
    REQUIRE(!is_domain_port_str("1.1.1.1:12"));
    REQUIRE(!is_domain_port_str("a.b.c:123456"));
}

void test_compress() {
    std::vector<uint8_t> data(1024, 0);
    const auto compressed = hbb_common::compress(data);
    REQUIRE(!compressed.empty());
    const auto back = hbb_common::decompress(compressed);
    REQUIRE(back == data);

    std::vector<uint8_t> out;
    REQUIRE(hbb_common::decompress_with_limit(compressed.data(), compressed.size(), 1024, out));
    REQUIRE(out == data);
    REQUIRE(!hbb_common::decompress_with_limit(compressed.data(), compressed.size(), 1023, out));
    REQUIRE(out.empty());
    REQUIRE(hbb_common::decompress(nullptr, 0).empty());
}

void test_mem() {
    auto data = hbb_common::aligned_u8_vec(10, 4096);
    data.extend_from_slice(reinterpret_cast<const uint8_t*>("\x01\x02\x03\x04"), 4);
    REQUIRE(reinterpret_cast<uintptr_t>(data.data()) % 4096 == 0);
    REQUIRE(data.size() == 4);
    REQUIRE(data[0] == 1 && data[3] == 4);
    bool threw = false;
    try {
        data.extend_from_slice(reinterpret_cast<const uint8_t*>("\x05\x06\x07\x08\x09\x0A\x0B"),
                               7);
    } catch (const std::length_error&) {
        threw = true;
    }
    REQUIRE(threw);

    auto zero = hbb_common::aligned_u8_vec(0, 4);
    bool threw_zero = false;
    try {
        zero.extend_from_slice(reinterpret_cast<const uint8_t*>("\x01"), 1);
    } catch (const std::length_error&) {
        threw_zero = true;
    }
    REQUIRE(threw_zero);
}

void test_sh() {
    using hbb_common::sh::run_cmds_trim_newline;
    REQUIRE(run_cmds_trim_newline("printf 123") == "123");
    REQUIRE(run_cmds_trim_newline("echo 123") == "123");
    REQUIRE(run_cmds_trim_newline("printf '1\\n\\n'") == "1\n");
    REQUIRE(run_cmds_trim_newline("printf ''") == "");
}

void test_log_throttle() {
    using namespace std::chrono;
    hbb_common::LogThrottle t(milliseconds(30));
    REQUIRE(t.due() == std::optional<uint64_t>(1));
    REQUIRE(!t.due().has_value());
    REQUIRE(!t.due().has_value());
    std::this_thread::sleep_for(milliseconds(40));
    REQUIRE(t.due() == std::optional<uint64_t>(3));

    hbb_common::LogThrottle zero(milliseconds(0));
    REQUIRE(zero.due() == std::optional<uint64_t>(1));
    REQUIRE(zero.due() == std::optional<uint64_t>(1));
}

void test_rx_probe() {
    hbb_common::RxProbe probe;
    auto cloned = probe;
    REQUIRE(probe.get() == 0);
    cloned.add(7);
    REQUIRE(probe.get() == 7);
    probe.add(3);
    REQUIRE(cloned.get() == 10);
}

}  // namespace

int main() {
    try {
        test_codec();
        test_addr_mangle();
        test_versions_and_ids();
        test_ip_predicates();
        test_compress();
        test_mem();
        test_sh();
        test_log_throttle();
        test_rx_probe();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_hbb_common_modern exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_hbb_common_modern: all checks passed\n");
    return 0;
}
