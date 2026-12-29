// SPDX-License-Identifier: AGPL-3.0-only
// test_transfer_job.cpp — M06c TransferJob core (write/read/modify/remove).
#include <base/fs.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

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

struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path() /
               ("cppdesk-modern-transfer-" + std::to_string(::getpid()) + "-" +
                std::to_string(reinterpret_cast<uintptr_t>(this)));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

hbb::FileEntry entry(const std::string& name, uint64_t size, uint64_t mtime) {
    hbb::FileEntry e;
    e.set_name(name);
    e.set_entry_type(hbb::File);
    e.set_size(size);
    e.set_modified_time(mtime);
    return e;
}

void test_write_read_roundtrip() {
    TempDir tmp;
    const std::string file = (tmp.path / "a.txt").string();
    {
        std::ofstream f(file, std::ios::binary);
        f << "hello transfer job";
    }
    auto job = base::fs::TransferJob::new_write(
        7, file, {entry("", fs::file_size(file), 1700000000)});
    REQUIRE(job.id() == 7);
    REQUIRE(job.total_size() == fs::file_size(file));
    REQUIRE(job.files().size() == 1);
    REQUIRE(job.file_num() == 0);

    hbb::FileTransferBlock block;
    block.set_id(7);
    block.set_file_num(0);
    block.set_data("hello transfer job", 18);
    const bool ok = job.write(block);
    REQUIRE(ok);
    REQUIRE(fs::exists(file + ".download"));
    job.modify_time();
    REQUIRE(fs::exists(file));
    REQUIRE(!fs::exists(file + ".download"));

    auto read_job =
        base::fs::TransferJob::new_write(8, file, {entry("", fs::file_size(file), 0)});
    std::string got;
    for (int i = 0; i < 100; ++i) {
        const auto b = read_job.read();
        if (!b) break;
        got.append(b->data());
        REQUIRE(!b->compressed() || b->data().size() > 0);
    }
    REQUIRE(got == "hello transfer job");
}

void test_remove_download_file() {
    TempDir tmp;
    const std::string file = (tmp.path / "b.txt").string();
    std::ofstream(file) << "x";
    auto job =
        base::fs::TransferJob::new_write(9, file, {entry("", 1, 0)});
    hbb::FileTransferBlock block;
    block.set_id(9);
    block.set_file_num(0);
    block.set_data("x", 1);
    REQUIRE(job.write(block));
    REQUIRE(fs::exists(file + ".download"));
    job.remove_download_file();
    REQUIRE(!fs::exists(file + ".download"));
}

}  // namespace

int main() {
    try {
        test_write_read_roundtrip();
        test_remove_download_file();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_transfer_job exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_transfer_job: all checks passed\n");
    return 0;
}
