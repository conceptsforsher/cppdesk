// SPDX-License-Identifier: AGPL-3.0-only
// test_base_download.cpp — complete port of download_tests.rs plus TransferJobMeta
// JSON round-trip, .digest resume, OverwriteStrategy, and protobuf message builders.
#include <base/fs.hpp>
#include <base/fs_download.hpp>
#include <base/fs_jobs.hpp>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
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
    explicit TempDir(const std::string& prefix = "cppdesk-dl") {
        path = fs::temp_directory_path() /
               (prefix + "_" + std::to_string(::getpid()) + "_" +
                std::to_string(reinterpret_cast<uintptr_t>(this)));
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_bytes(const fs::path& p, const std::string& data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

std::string read_bytes(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::string out((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return out;
}

hbb::FileTransferBlock make_block(int32_t file_num = 0, const std::string& data = "received") {
    hbb::FileTransferBlock block;
    block.set_id(1);
    block.set_file_num(file_num);
    block.set_data(data);
    return block;
}

hbb::FileTransferSendConfirmRequest make_approval(int32_t file_num, uint32_t offset) {
    hbb::FileTransferSendConfirmRequest req;
    req.set_id(1);
    req.set_file_num(file_num);
    req.set_offset_blk(offset);
    return req;
}

base::fs::TransferJobRecord make_job_with_files(const fs::path& dir,
                                                const std::vector<hbb::FileEntry>& files) {
    auto job = base::fs::TransferJobRecord::new_write(
        1, base::fs::JobType::Generic, "/remote/file.txt",
        base::fs::DataSource::from_file_path(dir / "file.txt"), 0, false, true, true);
    job.set_files(files);
    return job;
}

base::fs::TransferJobRecord make_job(const fs::path& dir) {
    hbb::FileEntry e;
    return make_job_with_files(dir, {e});
}

void expect_throws(const std::function<void()>& fn, const std::string& substr = "") {
    bool threw = false;
    std::string msg;
    try {
        fn();
    } catch (const std::exception& e) {
        threw = true;
        msg = e.what();
    }
    if (!threw) {
        std::fprintf(stderr, "FAIL: expected exception (%s)\n", substr.c_str());
        throw std::runtime_error("expected exception");
    }
    if (!substr.empty() && msg.find(substr) == std::string::npos) {
        std::fprintf(stderr, "FAIL: expected '%s' in '%s'\n", substr.c_str(), msg.c_str());
        throw std::runtime_error("exception message mismatch");
    }
}

// 1. Port of download_listing_rejects_unsafe_names_and_keeps_drive_rows
void test_download_listing_rejects_unsafe_names_and_keeps_drive_rows() {
    for (const std::string& name : {"../outside", "/outside", ".", "..", "", "dir/file"}) {
        hbb::FileEntry entry;
        entry.set_name(name);
        expect_throws([&]() { base::fs::validate_listing({entry}, false); }, name);
    }
    std::vector<hbb::FileEntry> entries;
    {
        hbb::FileEntry e;
        e.set_name("report.txt");
        entries.push_back(e);
    }
    {
        hbb::FileEntry e;
        e.set_name("report:notes");
        entries.push_back(e);
    }
    {
        hbb::FileEntry e;
        e.set_name("C:");
        e.set_entry_type(hbb::DirDrive);
        entries.push_back(e);
    }
    base::fs::validate_listing(entries, true);
}

// 2. Port of download_requires_confirmation_to_overwrite
void test_download_requires_confirmation_to_overwrite() {
    TempDir dir;
    const fs::path target = dir.path / "file.txt";
    write_bytes(target, "original");
    auto job = make_job(dir.path);

    expect_throws([&]() { job.write_block(make_block()); }, "requires confirmation");
    REQUIRE(read_bytes(target) == "original");
    REQUIRE(!fs::exists(dir.path / "file.txt.download"));

    job.confirm(make_approval(0, 0));
    job.write_block(make_block());
    expect_throws([&]() {
        hbb::FileEntry e;
        job.set_files({e});
    });
    job.finish_download();
    REQUIRE(read_bytes(target) == "received");
}

// 3. Port of download_requires_separate_confirmation_for_each_existing_file
void test_download_requires_separate_confirmation_for_each_existing_file() {
    TempDir dir;
    hbb::FileEntry first;
    first.set_name("first.txt");
    hbb::FileEntry second;
    second.set_name("second.txt");
    auto job = make_job_with_files(dir.path, {first, second});

    job.write_block(make_block(0));
    const fs::path second_path = dir.path / "file.txt" / "second.txt";
    fs::create_directories(second_path.parent_path());
    write_bytes(second_path, "original");
    expect_throws([&]() { job.write_block(make_block(1)); }, "requires confirmation");
    REQUIRE(read_bytes(second_path) == "original");
    REQUIRE(read_bytes(dir.path / "file.txt" / "first.txt") == "received");

    job.confirm(make_approval(1, 0));
    job.write_block(make_block(1));
    job.finish_download();
    REQUIRE(read_bytes(second_path) == "received");
}

// 4. Port of download_preserves_received_files_when_publication_fails
void test_download_preserves_received_files_when_publication_fails() {
    for (bool next_is_digest : {false, true}) {
        TempDir dir;
        hbb::FileEntry first;
        first.set_name("first.txt");
        hbb::FileEntry second;
        second.set_name("second.txt");
        auto job = make_job_with_files(dir.path, {first, second});
        job.write_block(make_block(0));
        const fs::path target = dir.path / "file.txt" / "first.txt";
        write_bytes(target, "existing");
        if (next_is_digest) {
            hbb::FileTransferDigest digest;
            digest.set_id(1);
            digest.set_file_num(1);
            // Switching file during download_digest tries to finalize first.txt
            // which now exists on disk without confirmation -> must throw.
            expect_throws([&]() { (void)job.download_digest(true, digest); });
        } else {
            expect_throws([&]() { job.write_block(make_block(1)); });
        }
        job.remove_download_file();
        REQUIRE(read_bytes(target) == "existing");
        REQUIRE(read_bytes(dir.path / "file.txt" / "first.txt.download") == "received");
        REQUIRE(fs::exists(dir.path / "file.txt" / "first.txt.digest"));
    }
}

// 5. Port of download_recovers_interrupted_transfer
void test_download_recovers_interrupted_transfer() {
    const std::pair<bool, bool> cases[] = {{false, false}, {true, true}, {true, false}};
    for (const auto& [resuming, changed] : cases) {
        TempDir dir;
        hbb::FileTransferDigest digest;
        digest.set_id(1);
        digest.set_file_size(8);
        digest.set_last_modified(1);

        {
            auto interrupted = make_job(dir.path);
            interrupted.set_digest(digest.file_size(), digest.last_modified());
            interrupted.write_block(make_block(0, "rec"));
        }

        auto job = make_job(dir.path);
        job.is_resume = resuming;
        if (changed) digest.set_last_modified(digest.last_modified() + 1);
        job.set_digest(digest.file_size(), digest.last_modified());
        const auto res = job.download_digest(true, digest);
        REQUIRE(res.kind == base::fs::DigestCheckResult::Kind::NeedConfirm);
        const uint32_t offset = (resuming && !changed) ? 3u : 0u;
        REQUIRE(res.digest.is_identical() == (offset > 0));
        REQUIRE(res.digest.transferred_size() == offset);

        expect_throws([&]() { job.write_block(make_block()); });
        REQUIRE(read_bytes(dir.path / "file.txt.download") == "rec");

        job.confirm(make_approval(0, offset));
        job.write_block(make_block(0, std::string("received").substr(offset)));
        job.finish_download();
        REQUIRE(read_bytes(dir.path / "file.txt") == "received");
    }
}

// 6. Port of download_does_not_publish_or_remove_unreceived_staging_files
void test_download_does_not_publish_or_remove_unreceived_staging_files() {
    TempDir dir;
    const fs::path target = dir.path / "file.txt";
    const fs::path staging = dir.path / "file.txt.download";
    write_bytes(target, "original");
    write_bytes(staging, "another transfer");

    auto job = make_job(dir.path);
    job.modify_time();
    job.remove_download_file();
    REQUIRE(read_bytes(target) == "original");
    REQUIRE(read_bytes(staging) == "another transfer");

    TempDir metadata_only;
    const fs::path metadata = metadata_only.path / "file.txt.digest";
    write_bytes(metadata, "unrelated file");
    auto job2 = make_job(metadata_only.path);
    expect_throws([&]() { job2.write_block(make_block()); });
    REQUIRE(read_bytes(metadata) == "unrelated file");
}

// 7. Port of traversal rejection & hardlink rejection & resume offset validation
void test_traversal_and_hardlink_and_resume_validation() {
    TempDir dir;
    // Traversal rejection through validated_target
    expect_throws([&]() { base::fs::validated_target(dir.path / "doc.txt", "../escape.txt"); },
                  "traversal");
    expect_throws([&]() { base::fs::validated_target(dir.path / "doc.txt", "/etc/passwd"); },
                  "absolute");

    // Resume offset mismatch validation
    const fs::path target = dir.path / "resume.bin";
    const fs::path staging = fs::path(base::fs::staging_file_for(target));
    write_bytes(staging, "12345");
    expect_throws([&]() { (void)base::fs::open_resume_file(staging, 99); },
                  "does not match staging file size");
    const int fd = base::fs::open_resume_file(staging, 5);
    REQUIRE(fd >= 0);
    ::close(fd);

    // Hardlink (nlink > 1) rejection
    const fs::path hard_target = dir.path / "hardlink_target.bin";
    const fs::path hard_staging = fs::path(base::fs::staging_file_for(hard_target));
    write_bytes(hard_staging, "abc");
    REQUIRE(::link(hard_staging.c_str(), (dir.path / "extra_hardlink.bin").c_str()) == 0);
    expect_throws([&]() { (void)base::fs::open_resume_file(hard_staging, 3); },
                  "hard-linked");

    // Non-regular file (directory) rejection
    const fs::path dir_staging = dir.path / "not_regular.download";
    fs::create_directories(dir_staging);
    expect_throws([&]() { (void)base::fs::open_resume_file(dir_staging, 0); });
}

// 8. Port of download_refuses_symlink_destination_directory
void test_download_refuses_symlink_destination_directory() {
    TempDir dir;
    const fs::path outside = dir.path / "outside";
    const fs::path link = dir.path / "file.txt";
    fs::create_directories(outside);
    std::error_code ec;
    fs::create_directory_symlink(outside, link, ec);
    if (ec) return;  // skip if symlink unavailable

    hbb::FileEntry child;
    child.set_name("child.txt");
    auto job = make_job_with_files(dir.path, {child});
    expect_throws([&]() { job.write_block(make_block(0)); });
    job.modify_time();
    REQUIRE(!fs::exists(outside / "child.txt"));
    REQUIRE(!fs::exists(outside / "child.txt.download"));
}

// 9. Port of download_refuses_linked_target_and_staging_files
void test_download_refuses_linked_target_and_staging_files() {
    for (const char* suffix : {"", ".download", ".digest"}) {
        TempDir dir;
        const fs::path outside = dir.path / "outside.txt";
        const fs::path link = dir.path / (std::string("file.txt") + suffix);
        write_bytes(outside, "original");
        std::error_code ec;
        fs::create_symlink(outside, link, ec);
        if (ec) return;  // skip if symlink unavailable

        auto job = make_job(dir.path);
        expect_throws([&]() { job.write_block(make_block(0)); });
        job.modify_time();
        job.remove_download_file();
        REQUIRE(read_bytes(outside) == "original");
        std::error_code sec;
        const auto st = fs::symlink_status(link, sec);
        REQUIRE(!sec && fs::is_symlink(st));
    }
}

// 10. TransferJobMeta / RemoveJobMeta JSON round-trip
void test_meta_json_roundtrip() {
    base::fs::TransferJobMeta meta;
    meta.id = 42;
    meta.remote = "/remote/dir";
    meta.to = "/local/downloads";
    meta.show_hidden = true;
    meta.file_num = 7;
    meta.is_remote = true;
    const std::string json = meta.to_string();
    const auto parsed = base::fs::TransferJobMeta::parse(json);
    REQUIRE(parsed == meta);

    // Missing fields default cleanly (serde #[serde(default)]).
    const auto empty_meta = base::fs::TransferJobMeta::parse("{}");
    REQUIRE(empty_meta.id == 0);
    REQUIRE(empty_meta.remote.empty());
    REQUIRE(!empty_meta.show_hidden);

    base::fs::RemoveJobMeta rm;
    rm.path = "/tmp/to_remove";
    rm.is_remote = false;
    rm.no_confirm = true;
    const auto parsed_rm = base::fs::RemoveJobMeta::parse(rm.to_string());
    REQUIRE(parsed_rm == rm);

    // Job list round-trip
    auto job = base::fs::TransferJobRecord::new_write(
        11, base::fs::JobType::Generic, "/rem", base::fs::DataSource::from_file_path("/tmp/dst"),
        0, true, true, true);
    job.total_size = 100;
    const auto job_meta = job.gen_meta();
    REQUIRE(job_meta.id == 11);
    REQUIRE(job_meta.to == "/tmp/dst");
    REQUIRE(job_meta.is_remote);

    std::vector<base::fs::TransferJobRecord> jobs;
    jobs.push_back(std::move(job));
    const std::string list_json = base::fs::serialize_transfer_jobs(jobs);
    const auto list = base::fs::deserialize_transfer_jobs(list_json);
    REQUIRE(list.size() == 1);
    REQUIRE(list[0].id == 11);
    REQUIRE(list[0].data_source.to_meta() == "/tmp/dst");
    REQUIRE(list[0].total_size == 100);
}

// 11. .digest sidecar read/write/validate & resume offset
void test_digest_sidecar_and_resume() {
    TempDir dir;
    const fs::path target = dir.path / "video.mp4";
    const base::fs::DigestInfo dig{12345, 1700000000};
    base::fs::write_digest_sidecar(target, dig);
    REQUIRE(base::fs::validate_digest_sidecar(target, dig));

    const auto read_back = base::fs::read_digest_sidecar(target);
    REQUIRE(read_back.has_value());
    REQUIRE(*read_back == dig);

    // No .download staging yet -> no resume offset
    hbb::FileTransferDigest remote;
    remote.set_id(1);
    remote.set_file_num(0);
    remote.set_file_size(12345);
    remote.set_last_modified(1700000000);
    REQUIRE(!base::fs::check_resume_offset(target, remote).has_value());

    // Create partial staging file -> resume offset equals partial size
    write_bytes(fs::path(base::fs::staging_file_for(target)), "partialdata");
    REQUIRE(base::fs::check_resume_offset(target, remote) == std::optional<uint64_t>{11});

    const auto full = base::fs::is_write_need_confirmation_full(true, target.string(), remote);
    REQUIRE(full.kind == base::fs::DigestCheckResult::Kind::NeedConfirm);
    REQUIRE(full.digest.is_identical());
    REQUIRE(full.digest.transferred_size() == 11);

    // Changed remote digest -> no resume match
    remote.set_file_size(99999);
    REQUIRE(!base::fs::check_resume_offset(target, remote).has_value());
}

// 12. OverwriteStrategy state machine & transform_windows_path
void test_overwrite_strategy_and_paths() {
    TempDir dir;
    hbb::FileEntry f;
    f.set_name("a.txt");
    auto job = make_job_with_files(dir.path, {f});

    hbb::FileTransferDigest d;
    d.set_id(1);
    d.set_file_num(0);
    d.set_file_size(10);
    d.set_last_modified(100);

    auto dec = job.evaluate_overwrite(base::fs::OverwriteStrategy::OverrideAll, d);
    REQUIRE(dec.should_proceed && !dec.should_skip && dec.remember);
    job.apply_overwrite_decision(dec);
    REQUIRE(job.is_file_confirmed());
    REQUIRE(job.get_overwrite_strategy() == std::optional<bool>{true});

    auto dec_skip = job.evaluate_overwrite(base::fs::OverwriteStrategy::SkipAll, d);
    REQUIRE(!dec_skip.should_proceed && dec_skip.should_skip && dec_skip.remember);

    // Resume offset overrides Ask/Skip when is_identical && is_resume
    job.is_resume = true;
    d.set_is_identical(true);
    d.set_transferred_size(4);
    auto dec_resume = job.evaluate_overwrite(base::fs::OverwriteStrategy::SkipAll, d);
    REQUIRE(dec_resume.should_proceed);
    REQUIRE(dec_resume.resume_offset == 4);

    // transform_windows_path
    std::vector<hbb::FileEntry> entries;
    hbb::FileEntry w;
    w.set_name("dir\\sub\\file.txt");
    entries.push_back(w);
    base::fs::transform_windows_path(entries);
    REQUIRE(entries[0].name() == "dir/sub/file.txt");
}

// 13. Protobuf message builders
void test_protobuf_builders() {
    {
        const auto msg = base::fs::new_error(5, "boom", 2);
        REQUIRE(msg.union_case() == hbb::Message::kFileResponse);
        REQUIRE(msg.file_response().union_case() == hbb::FileResponse::kError);
        REQUIRE(msg.file_response().error().id() == 5);
        REQUIRE(msg.file_response().error().error() == "boom");
        REQUIRE(msg.file_response().error().file_num() == 2);
        REQUIRE(!msg.file_response().error().skipped());
    }
    {
        const auto msg = base::fs::new_skip_error(6, "skip", 3);
        REQUIRE(msg.file_response().error().skipped());
        REQUIRE(msg.file_response().error().error() == "skip");
    }
    {
        hbb::FileEntry e;
        e.set_name("x.txt");
        const auto msg = base::fs::new_dir(7, "/path", {e});
        REQUIRE(msg.file_response().union_case() == hbb::FileResponse::kDir);
        REQUIRE(msg.file_response().dir().id() == 7);
        REQUIRE(msg.file_response().dir().path() == "/path");
        REQUIRE(msg.file_response().dir().entries_size() == 1);
    }
    {
        const auto msg = base::fs::new_block(make_block(0, "abc"));
        REQUIRE(msg.file_response().union_case() == hbb::FileResponse::kBlock);
        REQUIRE(msg.file_response().block().file_num() == 0);
        REQUIRE(msg.file_response().block().data() == "abc");
    }
    {
        const auto msg = base::fs::new_send_confirm(make_approval(1, 42));
        REQUIRE(msg.union_case() == hbb::Message::kFileAction);
        REQUIRE(msg.file_action().union_case() == hbb::FileAction::kSendConfirm);
        REQUIRE(msg.file_action().send_confirm().union_case() ==
                hbb::FileTransferSendConfirmRequest::kOffsetBlk);
        REQUIRE(msg.file_action().send_confirm().offset_blk() == 42);
    }
    {
        hbb::FileEntry e;
        e.set_name("f");
        const auto msg = base::fs::new_receive(8, "/dst", 1, {e}, 55);
        REQUIRE(msg.file_action().union_case() == hbb::FileAction::kReceive);
        REQUIRE(msg.file_action().receive().total_size() == 55);
        REQUIRE(msg.file_action().receive().files_size() == 1);
    }
    {
        const auto msg = base::fs::new_send(9, base::fs::JobType::Printer, "/printer", 0, true);
        REQUIRE(msg.file_action().union_case() == hbb::FileAction::kSend);
        REQUIRE(msg.file_action().send().file_type() == hbb::FileTransferSendRequest::Printer);
        REQUIRE(msg.file_action().send().include_hidden());
    }
    {
        const auto msg = base::fs::new_done(10, 0);
        REQUIRE(msg.file_response().union_case() == hbb::FileResponse::kDone);
        REQUIRE(msg.file_response().done().id() == 10);
    }
}

}  // namespace

int main() {
    try {
        test_download_listing_rejects_unsafe_names_and_keeps_drive_rows();
        test_download_requires_confirmation_to_overwrite();
        test_download_requires_separate_confirmation_for_each_existing_file();
        test_download_preserves_received_files_when_publication_fails();
        test_download_recovers_interrupted_transfer();
        test_download_does_not_publish_or_remove_unreceived_staging_files();
        test_traversal_and_hardlink_and_resume_validation();
        test_download_refuses_symlink_destination_directory();
        test_download_refuses_linked_target_and_staging_files();
        test_meta_json_roundtrip();
        test_digest_sidecar_and_resume();
        test_overwrite_strategy_and_paths();
        test_protobuf_builders();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_base_download exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_base_download: all checks passed\n");
    return 0;
}
