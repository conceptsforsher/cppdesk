// SPDX-License-Identifier: AGPL-3.0-only
// test_fs_security.cpp — M06a base fs validation.
#include <base/fs.hpp>

#include <cstdio>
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

void test_names() {
    using base::fs::validate_file_name_no_traversal;
    validate_file_name_no_traversal("normal.txt");
    validate_file_name_no_traversal("dir/sub/file.txt");
    validate_file_name_no_traversal("..hidden");
    validate_file_name_no_traversal("");
    const auto bad = [](const std::string& s) {
        try {
            validate_file_name_no_traversal(s);
            return false;
        } catch (const std::runtime_error&) {
            return true;
        }
    };
    REQUIRE(bad("../etc/passwd"));
    REQUIRE(bad("a/../../b"));
    REQUIRE(bad("a/.."));
    REQUIRE(bad("/etc/passwd"));
    REQUIRE(bad(std::string("a\0b", 3)));
}

void test_join() {
    using base::fs::join_validated_path;
    const fs::path base = fs::temp_directory_path() /
                          ("cppdesk_modern_fs_" + std::to_string(static_cast<long>(::getpid())));
    fs::remove_all(base);
    fs::create_directories(base / "sub");
    REQUIRE(join_validated_path(base, "file.txt") == base / "file.txt");
    REQUIRE(join_validated_path(base, "sub/file.txt") == base / "sub/file.txt");

    bool threw = false;
    try {
        (void)join_validated_path(base, "../escape.txt");
    } catch (const std::runtime_error&) {
        threw = true;
    }
    REQUIRE(threw);

    // Existing symlink component is refused.
    std::error_code ec;
    fs::create_directory_symlink(base / "sub", base / "link", ec);
    if (!ec) {
        threw = false;
        try {
            (void)join_validated_path(base, "link/file.txt");
        } catch (const std::runtime_error&) {
            threw = true;
        }
        REQUIRE(threw);
    }
    fs::remove_all(base);
}

void test_job_id() {
    using base::fs::get_next_job_id;
    using base::fs::update_next_job_id;
    update_next_job_id(100);
    REQUIRE(get_next_job_id() == 100);
    REQUIRE(get_next_job_id() == 101);
}

}  // namespace

int main() {
    try {
        test_names();
        test_join();
        test_job_id();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_fs_security exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_fs_security: all checks passed\n");
    return 0;
}
