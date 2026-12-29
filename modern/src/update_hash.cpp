// SPDX-License-Identifier: AGPL-3.0-only
// update_hash.cpp — translation of modern src/update_hash.rs (commit 8cf2266).
#include <rustdesk/update_hash.hpp>

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <iomanip>
#include <memory>
#include <sstream>

namespace rustdesk::update_hash {

namespace {

std::string trim_ascii_lower(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    std::string out(end - start, '\0');
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[start + i])));
    }
    return out;
}

}  // namespace

std::string sha256_reader_hex(std::istream& reader) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1) {
        throw Sha256VerificationError(Sha256ErrorKind::Io, "EVP_DigestInit_ex failed");
    }
    std::array<char, kUpdateHashBufferSize> buf{};
    while (reader) {
        reader.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = reader.gcount();
        if (got > 0) {
            if (EVP_DigestUpdate(ctx.get(), buf.data(), static_cast<size_t>(got)) != 1) {
                throw Sha256VerificationError(Sha256ErrorKind::Io, "EVP_DigestUpdate failed");
            }
        }
        if (reader.bad()) {
            throw Sha256VerificationError(Sha256ErrorKind::Io, "stream read error");
        }
    }
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_len = 0;
    if (EVP_DigestFinal_ex(ctx.get(), digest, &digest_len) != 1) {
        throw Sha256VerificationError(Sha256ErrorKind::Io, "EVP_DigestFinal_ex failed");
    }
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (unsigned int i = 0; i < digest_len; ++i) {
        oss << std::setw(2) << static_cast<int>(digest[i]);
    }
    return oss.str();
}

void verify_sha256_reader(std::istream& reader, const std::string& expected_raw) {
    const std::string expected = trim_ascii_lower(expected_raw);
    const bool valid_hex = expected.size() == kSha256HexLength &&
        std::all_of(expected.begin(), expected.end(), [](unsigned char c) {
            return std::isxdigit(c) != 0;
        });
    if (!valid_hex) {
        throw Sha256VerificationError(Sha256ErrorKind::InvalidExpected,
                                      "invalid expected SHA-256 hex digest");
    }

    auto rewind = [&]() {
        reader.clear();
        reader.seekg(0, std::ios::beg);
        if (reader.fail()) {
            throw Sha256VerificationError(Sha256ErrorKind::Io, "failed to seek reader to start");
        }
    };

    rewind();
    std::string actual;
    try {
        actual = sha256_reader_hex(reader);
    } catch (...) {
        rewind();
        throw;
    }
    rewind();

    if (actual != expected) {
        throw Sha256VerificationError(Sha256ErrorKind::Mismatch,
                                      "SHA-256 mismatch: expected " + expected + ", got " + actual,
                                      expected, actual);
    }
}

}  // namespace rustdesk::update_hash
