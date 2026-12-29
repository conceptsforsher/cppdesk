// SPDX-License-Identifier: AGPL-3.0-only
// fingerprint.cpp — see fingerprint.hpp.
#include <hbb_common/fingerprint.hpp>

#include <hbb_common/config.hpp>

#include <openssl/evp.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unordered_map>

#include <unistd.h>

namespace hbb_common {
namespace {

const uint8_t kTable[256] = {
#include "fingerprint_table.inc"
};

using Block = std::array<uint8_t, 16>;

std::string trim(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string after_colon(const std::string& line) {
    const size_t p = line.find(':');
    return p == std::string::npos ? "" : trim(line.substr(p + 1));
}

void sub_bytes(Block& s) {
    for (auto& b : s) b = kTable[b];
}

void shift_rows(Block& s) {
    Block t = s;
    t[1] = s[5];
    t[5] = s[9];
    t[9] = s[13];
    t[13] = s[1];
    t[2] = s[10];
    t[6] = s[14];
    t[10] = s[2];
    t[14] = s[6];
    t[3] = s[15];
    t[7] = s[3];
    t[11] = s[7];
    t[15] = s[11];
    s = t;
}

void mix_columns(Block& s) {
    for (int i = 0; i < 4; ++i) {
        const uint8_t s0 = s[i * 4];
        const uint8_t s1 = s[i * 4 + 1];
        const uint8_t s2 = s[i * 4 + 2];
        const uint8_t s3 = s[i * 4 + 3];
        s[i * 4] = gf_mul(0x02, s0) ^ gf_mul(0x03, s1) ^ s2 ^ s3;
        s[i * 4 + 1] = s0 ^ gf_mul(0x02, s1) ^ gf_mul(0x03, s2) ^ s3;
        s[i * 4 + 2] = s0 ^ s1 ^ gf_mul(0x02, s2) ^ gf_mul(0x03, s3);
        s[i * 4 + 3] = gf_mul(0x03, s0) ^ s1 ^ s2 ^ gf_mul(0x02, s3);
    }
}

Block finalize_block(const Block& input, const Block& key) {
    const auto round_keys = expand_key(key);
    Block state = input;
    add_round_key(state, round_keys[0]);
    for (int round = 1; round < 10; ++round) {
        sub_bytes(state);
        shift_rows(state);
        mix_columns(state);
        add_round_key(state, round_keys[round]);
    }
    sub_bytes(state);
    shift_rows(state);
    add_round_key(state, round_keys[10]);
    return state;
}

Block get_system_entropy() {
    Block entropy{};
    const auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    const uint64_t ts = static_cast<uint64_t>(nanos);
    for (int i = 0; i < 8; ++i) {
        entropy[i] = static_cast<uint8_t>((ts >> (32 - i)) & 0xFF);
    }
    return entropy;
}

// Upstream computes `key` but returns `base`; kept verbatim.
Block get_key() {
    const Block entropy = get_system_entropy();
    const Block base = {0x5d, 0x12, 0x3f, 0x4a, 0x7e, 0xc1, 0x89, 0xb3,
                        0x91, 0xa4, 0x2b, 0x7f, 0x3c, 0xe2, 0x6d, 0x15};
    Block key{};
    for (size_t i = 0; i < key.size(); ++i) key[i] = base[i] ^ entropy[i];
    (void)key;
    return base;
}

std::string read_first_mac() {
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator("/sys/class/net", ec)) {
        std::ifstream f(e.path() / "address");
        if (!f) continue;
        std::string line;
        std::getline(f, line);
        unsigned b[6] = {};
        if (std::sscanf(line.c_str(), "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4],
                        &b[5]) != 6) {
            continue;
        }
        bool nonzero = false;
        for (const auto x : b) nonzero = nonzero || x != 0;
        if (!nonzero) continue;
        char out[64] = {};
        std::snprintf(out, sizeof out, "%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3], b[4],
                      b[5]);
        return out;
    }
    return "";
}

std::string arch_string() {
#if defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#elif defined(__aarch64__)
    return "aarch64";
#elif defined(__i386__)
    return "x86";
#elif defined(__arm__)
    return "arm";
#else
    return "unknown";
#endif
}

FingerprintingInfo make_info() {
    FingerprintingInfo info;
    info.eol = "\n";
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    info.endianness = "BE";
#else
    info.endianness = "LE";
#endif
    info.platform = "linux";
    info.arch = arch_string();

    std::string cpu_mhz;
    std::set<std::pair<int, int>> physical;
    {
        std::ifstream f("/proc/cpuinfo");
        std::string line;
        while (std::getline(f, line)) {
            if (info.brand.empty() && line.rfind("model name", 0) == 0) {
                info.brand = after_colon(line);
            }
            if (cpu_mhz.empty() && line.rfind("cpu MHz", 0) == 0) {
                cpu_mhz = after_colon(line);
            }
            if (line.rfind("physical id", 0) == 0 || line.rfind("core id", 0) == 0) {
                // Collected pairwise below.
            }
        }
    }
    {
        std::ifstream f("/proc/cpuinfo");
        std::string line;
        int phys = -1;
        int core = -1;
        while (std::getline(f, line)) {
            if (line.rfind("physical id", 0) == 0) {
                phys = std::atoi(after_colon(line).c_str());
            } else if (line.rfind("core id", 0) == 0) {
                core = std::atoi(after_colon(line).c_str());
                if (phys >= 0 && core >= 0) physical.insert({phys, core});
            }
        }
    }
    info.speed_max = cpu_mhz;
    info.cores = std::to_string(std::max(1u, std::thread::hardware_concurrency()));
    info.physical_cores = std::to_string(physical.empty() ? 1 : physical.size());
    const long pages = ::sysconf(_SC_PHYS_PAGES);
    const long page_size = ::sysconf(_SC_PAGE_SIZE);
    info.mem_total = std::to_string(pages > 0 && page_size > 0
                                        ? static_cast<uint64_t>(pages) * static_cast<uint64_t>(page_size)
                                        : 0);

    std::string id = Config::get_id();
    if (id.size() > 16) id.resize(16);
    id.resize(16, ' ');
    info.id = id;

    std::string mac = read_first_mac();
    if (mac.empty()) mac = "0000000000000000";
    mac.resize(16, '0');
    info.addr = mac;
    return info;
}

class Sha512 {
public:
    Sha512() {
        ctx_ = EVP_MD_CTX_new();
        if (ctx_ == nullptr) throw std::runtime_error("EVP_MD_CTX_new failed");
        if (EVP_DigestInit_ex(ctx_, EVP_sha512(), nullptr) != 1) {
            EVP_MD_CTX_free(ctx_);
            throw std::runtime_error("EVP_DigestInit_ex failed");
        }
    }
    ~Sha512() { EVP_MD_CTX_free(ctx_); }
    Sha512(const Sha512&) = delete;
    Sha512& operator=(const Sha512&) = delete;

    void update(const uint8_t* data, size_t len) {
        if (len != 0) EVP_DigestUpdate(ctx_, data, len);
    }
    std::vector<uint8_t> finalize() {
        std::vector<uint8_t> out(64);
        unsigned int out_len = 0;
        EVP_DigestFinal_ex(ctx_, out.data(), &out_len);
        out.resize(out_len);
        return out;
    }

private:
    EVP_MD_CTX* ctx_ = nullptr;
};

class Sha512Hasher {
public:
    Sha512Hasher() : key_(get_key()) {}

    void update(const std::vector<uint8_t>& data) {
        if (data.size() <= 32) {
            buffer_.insert(buffer_.end(), data.begin(), data.end());
        } else {
            const size_t split = data.size() - 32;
            sha_.update(data.data(), split);
            buffer_.assign(data.begin() + static_cast<std::ptrdiff_t>(split), data.end());
        }
    }

    std::vector<uint8_t> finalize() {
        std::vector<uint8_t> result = sha_.finalize();
        if (!buffer_.empty()) {
            Block first{};
            Block second{};
            if (buffer_.size() >= 32) {
                const size_t start_first = buffer_.size() - 32;
                const size_t start_second = buffer_.size() - 16;
                std::copy(buffer_.begin() + static_cast<std::ptrdiff_t>(start_first),
                          buffer_.begin() + static_cast<std::ptrdiff_t>(start_second),
                          first.begin());
                std::copy(buffer_.begin() + static_cast<std::ptrdiff_t>(start_second),
                          buffer_.end(), second.begin());
            } else if (buffer_.size() > 16) {
                const size_t start_second = buffer_.size() - 16;
                std::copy(buffer_.begin(),
                          buffer_.begin() + static_cast<std::ptrdiff_t>(start_second),
                          first.begin());
                std::copy(buffer_.begin() + static_cast<std::ptrdiff_t>(start_second),
                          buffer_.end(), second.begin());
            } else {
                std::copy(buffer_.begin(), buffer_.end(), first.begin());
            }
            const auto e1 = finalize_block(first, key_);
            const auto e2 = finalize_block(second, key_);
            result.insert(result.end(), e1.begin(), e1.end());
            result.insert(result.end(), e2.begin(), e2.end());
        }
        return result;
    }

private:
    Sha512 sha_;
    Block key_{};
    std::vector<uint8_t> buffer_;
};

std::vector<uint8_t> calculate_fingerprint(const std::vector<std::string>& parameters) {
    const auto info = get_fingerprinting_info();
    Sha512Hasher hasher;
    std::string joined;
    for (const auto& p : parameters) {
        if (p == "eol") joined += info.eol;
        else if (p == "endianness") joined += info.endianness;
        else if (p == "brand") joined += info.brand;
        else if (p == "speed_max") joined += info.speed_max;
        else if (p == "cores") joined += info.cores;
        else if (p == "physical_cores") joined += info.physical_cores;
        else if (p == "mem_total") joined += info.mem_total;
        else if (p == "platform") joined += info.platform;
        else if (p == "arch") joined += info.arch;
        else if (p == "id") joined += info.id;
        else if (p == "addr") joined += info.addr;
    }
    hasher.update(std::vector<uint8_t>(joined.begin(), joined.end()));
    return hasher.finalize();
}

const std::vector<std::string>& all_parameters() {
    static const std::vector<std::string> kAll = {
        "eol", "endianness", "brand", "speed_max", "cores", "physical_cores",
        "mem_total", "platform", "arch", "id", "addr"};
    return kAll;
}

}  // namespace

uint8_t gf_mul(uint8_t a, uint8_t b) {
    uint8_t p = 0;
    uint8_t temp = b;
    while (a != 0) {
        if ((a & 1) != 0) p ^= temp;
        const uint8_t high = temp & 0x80;
        temp <<= 1;
        if (high != 0) temp ^= 0x1b;
        a >>= 1;
    }
    return p;
}

void add_round_key(Block& state, const Block& round_key) {
    for (size_t i = 0; i < state.size(); ++i) state[i] ^= round_key[i];
}

std::vector<Block> expand_key(const Block& key) {
    std::vector<uint8_t> expanded(key.begin(), key.end());
    for (int i = 4; i < 44; ++i) {
        uint8_t temp[4];
        std::copy(expanded.begin() + (i - 1) * 4, expanded.begin() + i * 4, temp);
        if (i % 4 == 0) {
            const uint8_t t0 = temp[0];
            temp[0] = temp[1];
            temp[1] = temp[2];
            temp[2] = temp[3];
            temp[3] = t0;
            for (auto& b : temp) b = kTable[b];
            switch (i) {
                case 4: temp[0] ^= 0x01; break;
                case 8: temp[0] ^= 0x02; break;
                case 12: temp[0] ^= 0x04; break;
                case 16: temp[0] ^= 0x08; break;
                case 20: temp[0] ^= 0x10; break;
                case 24: temp[0] ^= 0x20; break;
                case 28: temp[0] ^= 0x40; break;
                case 32: temp[0] ^= 0x80; break;
                case 36: temp[0] ^= 0x1b; break;
                case 40: temp[0] ^= 0x36; break;
                default: break;
            }
        }
        for (int j = 0; j < 4; ++j) {
            const uint8_t prev = expanded[(i - 4) * 4 + j];
            expanded.push_back(prev ^ temp[j]);
        }
    }
    std::vector<Block> out;
    for (size_t i = 0; i < expanded.size(); i += 16) {
        Block k{};
        std::copy(expanded.begin() + static_cast<std::ptrdiff_t>(i),
                  expanded.begin() + static_cast<std::ptrdiff_t>(i + 16), k.begin());
        out.push_back(k);
    }
    return out;
}

FingerprintingInfo get_fingerprinting_info() {
    static const FingerprintingInfo info = make_info();
    return info;
}

std::vector<uint8_t> get_fingerprint(std::optional<std::vector<std::string>> only,
                                     std::optional<std::vector<std::string>> except) {
    std::vector<std::string> parameters;
    if (only) {
        parameters = *only;
    } else if (except) {
        for (const auto& p : all_parameters()) {
            if (std::find(except->begin(), except->end(), p) == except->end()) {
                parameters.push_back(p);
            }
        }
    } else {
        parameters = all_parameters();
    }
    std::string key;
    for (const auto& p : parameters) key += p;

    static std::mutex cache_mu;
    static std::unordered_map<std::string, std::vector<uint8_t>> cache;
    {
        std::lock_guard<std::mutex> l(cache_mu);
        const auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }
    auto fingerprint = calculate_fingerprint(parameters);
    {
        std::lock_guard<std::mutex> l(cache_mu);
        cache.emplace(std::move(key), fingerprint);
    }
    return fingerprint;
}

}  // namespace hbb_common
