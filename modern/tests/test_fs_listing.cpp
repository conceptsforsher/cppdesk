// SPDX-License-Identifier: AGPL-3.0-only
// test_fs_listing.cpp — M06b read_dir/recursive enumeration/download validation.
#include <base/fs.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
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

fs::path make_tree() {
    const fs::path root = fs::temp_directory_path() /
                          ("cppdesk_modern_fs_list_" + std::to_string(static_cast<long>(::getpid())));
    fs::remove_all(root);
    fs::create_directories(root / "sub" / "empty");
    std::ofstream(root / "a.txt") << "hello";
    std::ofstream(root / "sub" / "b.bin") << std::string(1024, 'x');
    std::ofstream(root / ".hidden") << "h";
    return root;
}

void test_read_dir() {
    const auto root = make_tree();
    {
        const auto fd = base::fs::read_dir(root, false);
        REQUIRE(fd.path() == root.string());
        bool has_a = false;
        bool has_hidden = false;
        for (const auto& e : fd.entries()) {
            if (e.name() == "a.txt") {
                has_a = true;
                REQUIRE(e.entry_type() == hbb::File);
                REQUIRE(e.size() == 5);
            }
            if (e.name() == ".hidden") has_hidden = true;
        }
        REQUIRE(has_a);
        REQUIRE(!has_hidden);
    }
    {
        const auto fd = base::fs::read_dir(root, true);
        bool has_hidden = false;
        for (const auto& e : fd.entries()) {
            if (e.name() == ".hidden") has_hidden = true;
        }
        REQUIRE(has_hidden);
    }
    fs::remove_all(root);
}

void test_recursive() {
    const auto root = make_tree();
    const auto files = base::fs::get_recursive_files(root.string(), false);
    bool a = false, b = false;
    for (const auto& f : files) {
        if (f.name() == "a.txt") a = true;
        if (f.name() == fs::path("sub/b.bin").string()) {
            b = true;
            REQUIRE(f.size() == 1024);
        }
    }
    REQUIRE(a);
    REQUIRE(b);
    REQUIRE(base::fs::is_file_exists((root / "a.txt").string()));

    const auto empty = base::fs::get_empty_dirs_recursive(root.string(), false);
    bool empty_dir = false;
    for (const auto& d : empty) {
        if (d.path() == (root / "sub" / "empty").string()) empty_dir = true;
    }
    REQUIRE(empty_dir);
    fs::remove_all(root);
}

void test_mutations() {
    const auto root = make_tree();
    base::fs::create_dir((root / "new" / "nested").string());
    REQUIRE(fs::is_directory(root / "new" / "nested"));
    std::ofstream(root / "new" / "f.txt") << "x";
    base::fs::rename_file((root / "new" / "f.txt").string(), "g.txt");
    REQUIRE(fs::exists(root / "new" / "g.txt"));
    base::fs::remove_file((root / "new" / "g.txt").string());
    REQUIRE(!fs::exists(root / "new" / "g.txt"));
    fs::remove_all(root);
}

void test_download_validation() {
    using base::fs::validate_download_name;
    using base::fs::validate_listing;
    hbb::FileEntry ok;
    ok.set_name("file.txt");
    ok.set_entry_type(hbb::File);
    hbb::FileEntry drive;
    drive.set_name("C:");
    drive.set_entry_type(hbb::DirDrive);
    validate_listing({ok, drive}, true);

    hbb::FileEntry bad;
    bad.set_name("../x");
    bad.set_entry_type(hbb::File);
    bool threw = false;
    try {
        validate_listing({bad}, false);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    REQUIRE(threw);

    validate_download_name("a/b/file.txt", false);
    validate_download_name("file.txt/", false);
    validate_download_name("a/b", false);
    threw = false;
    try {
        validate_download_name("a/..", false);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    REQUIRE(threw);
    // A backslash is a valid character for a non-Windows peer.
    validate_download_name("a\\b", false);
}

}  // namespace

int main() {
    try {
        test_read_dir();
        test_recursive();
        test_mutations();
        test_download_validation();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_fs_listing exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_fs_listing: all checks passed\n");
    return 0;
}
