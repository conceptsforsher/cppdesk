// SPDX-License-Identifier: AGPL-3.0-only
// test_password_security.cpp — M04 password_security: envelope round-trips,
// temporary password policy, approve modes.
#include <hbb_common/config.hpp>
#include <hbb_common/password_security.hpp>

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
              ("cppdesk_modern_pw_" + std::to_string(static_cast<long>(::getpid())));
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

void test_envelope() {
    using namespace hbb_common;
    const std::string version = "00";
    const size_t max_len = 128;
    const std::string data = "1ü1111";
    const std::string encrypted = encrypt_str_or_original(data, version, max_len);
    REQUIRE(encrypted.size() > 2);
    REQUIRE(encrypted.substr(0, 2) == version);
    REQUIRE(is_encrypted(std::vector<uint8_t>(encrypted.begin(), encrypted.end())));

    const auto [decrypted, succ, store] = decrypt_str_or_original(encrypted, version);
    REQUIRE(decrypted == data);
    REQUIRE(succ);
    REQUIRE(!store);

    const auto [_, succ2, store2] = decrypt_str_or_original(encrypted, "99");
    (void)_;
    REQUIRE(succ2);
    REQUIRE(store2);

    const auto [plain, ok, _2] = decrypt_str_or_original(data, version);
    (void)_2;
    REQUIRE(plain == data);
    REQUIRE(!ok);

    REQUIRE(encrypt_str_or_original(encrypted, version, max_len) == encrypted);

    // Vector form.
    const std::vector<uint8_t> vdata(data.begin(), data.end());
    const auto venc = encrypt_vec_or_original(vdata, version, max_len);
    REQUIRE(!venc.empty());
    const auto [vdec, vok, vstore] = decrypt_vec_or_original(venc, version);
    REQUIRE(vdec == vdata);
    REQUIRE(vok);
    REQUIRE(!vstore);

    // Too long / empty inputs.
    REQUIRE(encrypt_str_or_original(std::string(200, 'a'), version, max_len).empty());
    REQUIRE(encrypt_str_or_original("", version, max_len).empty());
    REQUIRE(encrypt_vec_or_original({}, version, max_len).empty());
}

void test_policy() {
    using namespace hbb_common;
    REQUIRE(temporary_password_length() == 6);
    Config2::set_option("temporary-password-length", "8");
    REQUIRE(temporary_password_length() == 8);
    Config2::set_option("temporary-password-length", "10");
    REQUIRE(temporary_password_length() == 10);
    Config2::set_option("temporary-password-length", "");

    REQUIRE(temporary_enabled());
    REQUIRE(permanent_enabled());
    REQUIRE(!temporary_password().empty());
    const auto before = temporary_password();
    update_temporary_password();
    REQUIRE(temporary_password().size() == before.size());

    REQUIRE(approve_mode() == ApproveMode::Both);
    Config2::set_option("approve-mode", "password");
    REQUIRE(approve_mode() == ApproveMode::Password);
    Config2::set_option("approve-mode", "click");
    REQUIRE(approve_mode() == ApproveMode::Click);
    Config2::set_option("approve-mode", "");

    Config2::set_option("verification-method", "use-permanent-password");
    REQUIRE(!temporary_enabled());
    REQUIRE(permanent_enabled());
    Config2::set_option("verification-method", "use-temporary-password");
    REQUIRE(temporary_enabled());
    REQUIRE(!permanent_enabled());
    Config2::set_option("verification-method", "");
    REQUIRE(temporary_enabled());
    REQUIRE(permanent_enabled());

    // has_valid_password uses the plain Config password until
    // permanent_password.rs is ported.
    Config::set_password("");
    REQUIRE(has_valid_password());  // temporary password is always present
    Config2::set_option("verification-method", "use-permanent-password");
    REQUIRE(!has_valid_password());
    Config::set_password("secret");
    REQUIRE(has_valid_password());
}

}  // namespace

int main() {
    try {
        TempHome home;
        test_envelope();
        test_policy();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_password_security exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_password_security: all checks passed\n");
    return 0;
}
