// SPDX-License-Identifier: AGPL-3.0-only
// test_clipboard_modern.cpp — thorough tests for modern libs/clipboard:
// URI-list/GNOME helpers, ClipboardFile JSON serde, 592-byte FILEDESCRIPTORW PDU,
// traversal rejection, ClipFilesServer retired-list ring + tamper check,
// ContextSend/channel routing, and SystemClipboard (live X11 under xvfb-run).
#include <clipboard/clipboard.hpp>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define REQUIRE(cond) check((cond), #cond, __LINE__)

void test_uri_list_and_gnome_format() {
    using namespace clipboard;
    const std::vector<std::string> paths = {"/tmp/hello world.txt", "/home/user/doc%25.pdf"};
    const std::string uri = format_uri_list(paths);
    REQUIRE(uri.find("file:///tmp/hello%20world.txt\r\n") != std::string::npos);
    const auto parsed = parse_uri_list(uri);
    REQUIRE(parsed == paths);

    const std::string gnome = format_gnome_copied_files(paths, /*cut=*/true);
    const auto [is_cut, gpaths] = parse_gnome_copied_files(gnome);
    REQUIRE(is_cut);
    REQUIRE(gpaths == paths);
}

void test_clipboard_file_json_serde() {
    using namespace clipboard;

    REQUIRE(ClipboardFile{ClipboardFileMonitorReady{}}.is_beginning_message());
    REQUIRE(ClipboardFile{ClipboardFileMonitorReady{}}.is_stopping_allowed());
    REQUIRE(!ClipboardFile{ClipboardFileTryEmpty{}}.is_beginning_message());

    ClipboardFileContentsRequest req;
    req.stream_id = 42;
    req.list_index = 3;
    req.dw_flags = static_cast<int32_t>(kFileContentsFlagRange);
    req.n_position_low = 1024;
    req.n_position_high = 0;
    req.cb_requested = 4096;
    req.have_clip_data_id = true;
    req.clip_data_id = 999123;

    const std::string j = ClipboardFile{req}.to_json();
    const auto rt = ClipboardFile::from_json(j);
    const auto* r2 = std::get_if<ClipboardFileContentsRequest>(&rt.payload);
    REQUIRE(r2 != nullptr);
    if (r2) {
        REQUIRE(r2->stream_id == 42 && r2->list_index == 3 && r2->cb_requested == 4096);
        REQUIRE(r2->have_clip_data_id && r2->clip_data_id == 999123);
    }

    const ClipboardFile fl{ClipboardFileFormatList{{{13, "CF_UNICODETEXT"}, {0xC000, "FileGroupDescriptorW"}}}};
    const auto fl_rt = ClipboardFile::from_json(fl.to_json());
    const auto* fl2 = std::get_if<ClipboardFileFormatList>(&fl_rt.payload);
    REQUIRE(fl2 != nullptr && fl2->format_list.size() == 2);
}

void test_file_descriptor_pdu_and_security() {
    using namespace clipboard;

    // Path traversal & invalid names rejected.
    for (const std::string& bad : {"", "../escape.txt", "a/../b", "/abs/path", "C:/win/path", "./dot"}) {
        bool threw = false;
        try {
            validate_file_name(bad);
        } catch (const CliprdrError&) {
            threw = true;
        }
        REQUIRE(threw);
    }
    validate_file_name("folder/sub/report.pdf");

    const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_clip_pdu_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp / "sub", ec);
    {
        std::ofstream(tmp / "alpha.txt", std::ios::binary) << "hello clipboard!";
        std::ofstream(tmp / "sub" / "beta.bin", std::ios::binary) << "0123456789ABCDEF";
    }

    std::vector<std::filesystem::path> expanded;
    const auto pdu1 = build_file_list_pdu({tmp / "alpha.txt", tmp / "sub"}, expanded);
    REQUIRE(expanded.size() == 3);  // alpha.txt, sub, sub/beta.bin
    REQUIRE(pdu1.size() == 4 + 3 * kFileDescriptorSize);

    // Distinct copies produce distinct list IDs due to LIST_NONCE.
    std::vector<std::filesystem::path> expanded2;
    const auto pdu2 = build_file_list_pdu({tmp / "alpha.txt", tmp / "sub"}, expanded2);
    REQUIRE(file_list_id(pdu1) != file_list_id(pdu2));

    const auto parsed = parse_file_list_pdu(pdu1, /*conn_id=*/7);
    REQUIRE(parsed.size() == 3);
    REQUIRE(parsed[0].conn_id == 7);
    REQUIRE(parsed[0].name == "alpha.txt");
    REQUIRE(parsed[0].kind == FileType::File);
    REQUIRE(parsed[0].size == 16);
    REQUIRE(parsed[0].clip_data_id == file_list_id(pdu1));
    REQUIRE(parsed[1].kind == FileType::Directory);
    REQUIRE(parsed[2].name == "sub/beta.bin");
    REQUIRE(parsed[2].size == 16);

    std::filesystem::remove_all(tmp, ec);
}

void test_clip_files_server_retired_and_tamper() {
    using namespace clipboard;

    const auto tmp = std::filesystem::temp_directory_path() / "cppdesk_clip_srv_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    std::filesystem::create_directories(tmp, ec);
    const auto f1 = tmp / "first.dat";
    const auto f2 = tmp / "second.dat";
    {
        std::ofstream(f1, std::ios::binary) << "FIRST-PAYLOAD-0123456789";
        std::ofstream(f2, std::ios::binary) << "SECOND-PAYLOAD-ABCDEF";
    }

    ClipFilesServer srv;
    srv.sync_files({f1.string()});
    const auto [id1, pdu1] = srv.get_file_list_pdu(10);
    REQUIRE(id1 != 0 && !pdu1.empty());

    // Size request.
    ClipboardFileContentsRequest sz_req;
    sz_req.stream_id = 1;
    sz_req.list_index = 0;
    sz_req.dw_flags = static_cast<int32_t>(kFileContentsFlagSize);
    sz_req.have_clip_data_id = true;
    sz_req.clip_data_id = id1;
    const auto sz_resp = srv.serve_file_contents(10, sz_req);
    const auto* sr = std::get_if<ClipboardFileContentsResponse>(&sz_resp.payload);
    REQUIRE(sr != nullptr && sr->requested_data.size() == 8);
    uint64_t reported_sz = 0;
    std::memcpy(&reported_sz, sr->requested_data.data(), 8);
    REQUIRE(reported_sz == 24);

    // Copy a new file so list 1 gets retired!
    srv.sync_files({f2.string()});
    const auto [id2, pdu2] = srv.get_file_list_pdu(10);
    REQUIRE(id2 != id1);
    REQUIRE(srv.retired_count() == 1);

    // Still able to read range from retired list 1 using clip_data_id == id1!
    ClipboardFileContentsRequest rng_req;
    rng_req.stream_id = 2;
    rng_req.list_index = 0;
    rng_req.dw_flags = static_cast<int32_t>(kFileContentsFlagRange);
    rng_req.n_position_low = 6;
    rng_req.cb_requested = 7;
    rng_req.have_clip_data_id = true;
    rng_req.clip_data_id = id1;
    const auto r_resp = srv.serve_file_contents(10, rng_req);
    const auto* rr = std::get_if<ClipboardFileContentsResponse>(&r_resp.payload);
    REQUIRE(rr != nullptr);
    REQUIRE(std::string(rr->requested_data.begin(), rr->requested_data.end()) == "PAYLOAD");

    // Oversized range (> 16 MiB) must be refused!
    rng_req.cb_requested = static_cast<int32_t>(kMaxRangeRead + 1);
    bool oversized_rejected = false;
    try {
        (void)srv.serve_file_contents(10, rng_req);
    } catch (const CliprdrError&) {
        oversized_rejected = true;
    }
    REQUIRE(oversized_rejected);

    // Modify retired file on disk -> tamper check MUST refuse subsequent reads!
    {
        std::ofstream(f1, std::ios::binary | std::ios::trunc) << "TAMPERED-DIFFERENT-LENGTH-DATA!";
    }
    rng_req.cb_requested = 5;
    bool tamper_rejected = false;
    try {
        (void)srv.serve_file_contents(10, rng_req);
    } catch (const CliprdrError&) {
        tamper_rejected = true;
    }
    REQUIRE(tamper_rejected);

    std::filesystem::remove_all(tmp, ec);
}

void test_context_send_channels_and_system_clipboard() {
    using namespace clipboard;

    auto [cid, rx] = get_rx_cliprdr_client("peer-clip-1");
    REQUIRE(get_client_conn_id("peer-clip-1") == cid);

    ContextSend::enable(true);
    REQUIRE(ContextSend::is_enabled());
    ContextSend::proc([cid](CliprdrServiceContext& ctx) {
        ctx.server_clip_file(cid, ClipboardFile{ClipboardFileMonitorReady{}});
    });
    const auto msg = rx->try_recv();
    REQUIRE(msg.has_value());
    REQUIRE(std::holds_alternative<ClipboardFileFormatList>(msg->payload));
    ContextSend::enable(false);
    REQUIRE(!ContextSend::is_enabled());
    remove_channel_by_conn_id(cid);

    // Multi-format SystemClipboard (touches live X11 display when DISPLAY is set under xvfb-run).
    SystemClipboard sc;
    if (std::getenv("DISPLAY") != nullptr) {
        REQUIRE(sc.has_x11_display());
    }
    ClipboardContent html;
    html.format = ClipboardFormat::Html;
    const std::string html_str = "<b>RustDesk</b>";
    html.data.assign(html_str.begin(), html_str.end());
    REQUIRE(sc.set_contents({ClipboardContent::text("RustDesk"), html}));
    REQUIRE(sc.get_text() == std::optional<std::string>("RustDesk"));
    const auto all = sc.get_contents();
    REQUIRE(all.size() == 2);
    sc.clear();
    REQUIRE(!sc.get_text().has_value());
}

}  // namespace

int main() {
    test_uri_list_and_gnome_format();
    test_clipboard_file_json_serde();
    test_file_descriptor_pdu_and_security();
    test_clip_files_server_retired_and_tamper();
    test_context_send_channels_and_system_clipboard();

    if (g_failures != 0) {
        std::cerr << g_failures << " clipboard_modern failure(s)\n";
        return 1;
    }
    std::cout << "test_clipboard_modern: URI-list, Cliprdr PDU/security, retired-list tamper check, "
                 "ContextSend & X11 SystemClipboard passed.\n";
    return 0;
}
