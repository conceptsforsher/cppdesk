// SPDX-License-Identifier: AGPL-3.0-only
// test_digest_policy.cpp — M06d overwrite/digest decision.
#include <base/fs.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include <unistd.h>

namespace fs = std::filesystem;

namespace {

#define REQUIRE(cond)                                                          \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            throw std::runtime_error(#cond);                                   \
        }                                                                      \
    } while (0)

struct TempDir {
    fs::path path;
    TempDir() {
        char tmpl[] = "/tmp/cppdesk-digest-XXXXXX";
        char* p = ::mkdtemp(tmpl);
        if (p == nullptr) throw std::runtime_error("mkdtemp");
        path = p;
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void test_missing_and_existing() {
    TempDir tmp;
    const std::string file = (tmp.path / "a.bin").string();
    hbb::FileTransferDigest d;
    d.set_id(1);
    d.set_file_num(0);

    auto r = base::fs::is_write_need_confirmation(false, file, d);
    REQUIRE(r.kind == base::fs::DigestCheckResult::Kind::NoSuchFile);

    {
        std::ofstream f(file, std::ios::binary);
        f << "hello";
    }
    auto m = base::fs::is_write_need_confirmation(false, file, d);
    REQUIRE(m.kind == base::fs::DigestCheckResult::Kind::NeedConfirm);
    REQUIRE(m.digest.file_size() == 5);
    REQUIRE(!m.digest.is_identical());

    d.set_last_modified(m.digest.last_modified());
    d.set_file_size(m.digest.file_size());
    auto same = base::fs::is_write_need_confirmation(false, file, d);
    REQUIRE(same.kind == base::fs::DigestCheckResult::Kind::NeedConfirm);
    REQUIRE(same.digest.is_identical());
}

}  // namespace

int main() {
    try {
        test_missing_and_existing();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_digest_policy exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_digest_policy: all checks passed\n");
    return 0;
}
