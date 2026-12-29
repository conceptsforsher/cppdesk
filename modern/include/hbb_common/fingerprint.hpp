// SPDX-License-Identifier: AGPL-3.0-only
// fingerprint.hpp — translation of modern libs/hbb_common/src/fingerprint.rs.
//
// SHA-512 over selected machine attributes, with the last 32 bytes additionally
// transformed by an AES-128 block function. The selection/caching rules mirror
// upstream.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace hbb_common {

struct FingerprintingInfo {
    std::string eol;
    std::string endianness;
    std::string brand;
    std::string speed_max;
    std::string cores;
    std::string physical_cores;
    std::string mem_total;
    std::string platform;
    std::string arch;
    std::string id;
    std::string addr;
};

FingerprintingInfo get_fingerprinting_info();

// only: use exactly these parameters; except: use all but these; neither: all.
std::vector<uint8_t> get_fingerprint(
    std::optional<std::vector<std::string>> only = std::nullopt,
    std::optional<std::vector<std::string>> except = std::nullopt);

// AES helpers exposed upstream.
std::vector<std::array<uint8_t, 16>> expand_key(const std::array<uint8_t, 16>& key);
uint8_t gf_mul(uint8_t a, uint8_t b);
void add_round_key(std::array<uint8_t, 16>& state, const std::array<uint8_t, 16>& round_key);

}  // namespace hbb_common
