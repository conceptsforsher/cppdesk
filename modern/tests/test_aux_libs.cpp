// SPDX-License-Identifier: AGPL-3.0-only
// test_aux_libs.cpp — thorough tests for virtual_display, portable, and
// remote_printer auxiliary libraries.

#include <hbb_common/compress.hpp>
#include <portable/portable.hpp>
#include <remote_printer/remote_printer.hpp>
#include <virtual_display/virtual_display.hpp>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

std::atomic<int> g_work_dir_counter{0};

std::filesystem::path make_temp_dir(const std::string& prefix) {
    const int id = g_work_dir_counter.fetch_add(1);
    auto dir = std::filesystem::temp_directory_path() /
               ("cppdesk_aux_test_" + prefix + "_" + std::to_string(id));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

#define REQUIRE(cond)                                                            \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::fflush(stderr);                                                 \
            throw std::runtime_error(#cond);                                     \
        }                                                                        \
    } while (0)

// ============================================================================
// virtual_display tests
// ============================================================================

void test_virtual_display_mode_and_monitors() {
    using namespace virtual_display;

    REQUIRE(get_lib_name() == "libdylib_virtual_display.so");

    // X11 RandR backend lifecycle and monitor management.
    auto x11 = std::make_shared<X11RandRBackend>(":99");
    REQUIRE(x11->is_available());
    REQUIRE(x11->kind() == BackendKind::X11RandR);
    REQUIRE(!x11->get_driver_install_path().has_value());
    REQUIRE(!x11->is_device_created());

    VirtualDisplayManager mgr(x11);
    REQUIRE(!mgr.is_device_created());

    mgr.download_driver();
    mgr.create_device();
    REQUIRE(mgr.is_device_created());

    // plug_in_monitor calls backend with (index, 0, 20) exactly like lib.rs.
    mgr.plug_in_monitor(1);
    REQUIRE(mgr.is_monitor_plugged_in(1));
    REQUIRE(mgr.active_monitors().size() == 1);
    // Idempotent second plug-in.
    mgr.plug_in_monitor(1);
    REQUIRE(x11->outputs().size() == 1);
    REQUIRE(x11->outputs()[0].width == 0);
    REQUIRE(x11->outputs()[0].height == 20);

    // Update modes and verify stored.
    std::vector<MonitorMode> modes = {{1920, 1080, 60}, {2560, 1440, 60}};
    mgr.update_monitor_modes(1, modes);
    REQUIRE(x11->outputs()[0].modes.size() == 2);
    REQUIRE(x11->outputs()[0].modes[1] == (MonitorMode{2560, 1440, 60}));

    // Plug out removes index and deactivates output.
    mgr.plug_out_monitor(1);
    REQUIRE(!mgr.is_monitor_plugged_in(1));
    REQUIRE(!x11->outputs()[0].active);

    // Wayland backend.
    auto wl = std::make_shared<WaylandVirtualDisplayBackend>("wayland-0");
    REQUIRE(wl->is_available());
    REQUIRE(wl->kind() == BackendKind::Wayland);
    wl->plug_in_monitor(0, 1280, 720);
    REQUIRE(wl->is_device_created());
    REQUIRE(wl->outputs().size() == 1);
    REQUIRE(wl->outputs()[0].modes[0] == (MonitorMode{1280, 720, 60}));
    bool reboot = false;
    wl->uninstall_driver(reboot);
    REQUIRE(!wl->is_device_created());
    REQUIRE(wl->outputs().empty());

    // Missing monitor update raises.
    bool threw = false;
    try {
        x11->plug_out_monitor(42);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    REQUIRE(threw);

    // WindowsIddBackend without a loaded DLL reports unavailable and throws on method calls.
    auto idd = std::make_shared<WindowsIddBackend>("/nonexistent/path/dylib_virtual_display.so");
    REQUIRE(idd->kind() == BackendKind::WindowsIdd);
    REQUIRE(!idd->is_available());
    REQUIRE(!idd->is_device_created());
    REQUIRE(!idd->get_driver_install_path().has_value());
    threw = false;
    try {
        idd->create_device();
    } catch (const std::runtime_error& e) {
        threw = std::string(e.what()).find("create_device method not found") != std::string::npos;
    }
    REQUIRE(threw);

    // Global API with swapped backend.
    auto global_x11 = std::make_shared<X11RandRBackend>(":100");
    set_default_backend(global_x11);
    reset_default_monitor_state();
    plug_in_monitor(7);
    REQUIRE(is_monitor_plugged_in(7));
    REQUIRE(active_monitors().size() == 1);
    update_monitor_modes(7, {{1024, 768, 60}});
    REQUIRE(global_x11->outputs().size() == 1);
    REQUIRE(global_x11->outputs()[0].modes.size() == 1);
    REQUIRE(global_x11->outputs()[0].modes[0].width == 1024);
    plug_out_monitor(7);
    REQUIRE(!is_monitor_plugged_in(7));
}

// ============================================================================
// portable tests
// ============================================================================

std::vector<uint8_t> make_test_blob(const std::vector<std::pair<std::string, std::string>>& files,
                                    const std::string& exe) {
    std::vector<portable::BinaryData> entries;
    for (const auto& kv : files) {
        std::vector<uint8_t> raw(kv.second.begin(), kv.second.end());
        entries.push_back(portable::BinaryData{portable::md5_hex(raw), raw, kv.first});
    }
    return portable::pack_blob(entries, exe);
}

void test_portable_blob_and_merge() {
    using namespace portable;

    // normalize_path parity with bin_reader.rs.
    REQUIRE(normalize_path(".\\Data\\Logo.PNG") == "data/logo.png");
    REQUIRE(normalize_path("././Sub/File.txt") == "sub/file.txt");
    REQUIRE(normalize_path("A\\B\\C") == "a/b/c");

    // MD5 known vector for "abc": 900150983cd24fb0d6963f7d28e17f72
    const std::vector<uint8_t> abc = {'a', 'b', 'c'};
    REQUIRE(md5_hex(abc) == "900150983cd24fb0d6963f7d28e17f72");

    // parse_package_blob distinguishes absent from malformed.
    REQUIRE(parse_package_blob(std::nullopt).files.empty());
    bool threw = false;
    try {
        parse_package_blob(std::vector<uint8_t>{'d', 'a', 'm', 'a', 'g', 'e', 'd'});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    REQUIRE(threw);
    threw = false;
    try {
        const auto no_exe = make_test_blob({{"./custom.txt", "cfg"}}, "");
        parse_package_blob(no_exe);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    REQUIRE(threw);

    // Stock payload untouched without package.
    {
        const auto embedded = parse_blob(make_test_blob({{"./rustdesk.exe", "app"}}, "./rustdesk.exe"));
        REQUIRE(embedded.has_value());
        const auto merged = merge_payloads(*embedded, ParsedBlob{});
        REQUIRE(merged.exe == "./rustdesk.exe");
        REQUIRE(merged.files.size() == 1);
        REQUIRE(merged.files[0].path == "./rustdesk.exe");
    }

    // Renames stock executable to package name and preserves neighbors.
    {
        const auto embedded = parse_blob(make_test_blob(
            {{"./rustdesk.exe", "app"}, {"./sciter.dll", "dll"}}, "./rustdesk.exe"));
        const auto package =
            parse_blob(make_test_blob({{"./custom.txt", "cfg"}}, "./acme.exe"));
        REQUIRE(embedded.has_value() && package.has_value());
        const auto merged = merge_payloads(*embedded, *package);
        REQUIRE(merged.exe == "./acme.exe");
        bool found_acme = false;
        bool found_rustdesk = false;
        bool found_dll = false;
        bool found_custom = false;
        for (const auto& f : merged.files) {
            if (normalize_path(f.path) == "acme.exe") found_acme = true;
            if (normalize_path(f.path) == "rustdesk.exe") found_rustdesk = true;
            if (normalize_path(f.path) == "sciter.dll") {
                found_dll = true;
                REQUIRE(std::string(f.raw.begin(), f.raw.end()) == "dll");
            }
            if (normalize_path(f.path) == "custom.txt") {
                found_custom = true;
                REQUIRE(std::string(f.raw.begin(), f.raw.end()) == "cfg");
            }
        }
        REQUIRE(found_acme);
        REQUIRE(!found_rustdesk);
        REQUIRE(found_dll);
        REQUIRE(found_custom);
    }

    // Package entries override generic entries without duplication.
    {
        const auto embedded = parse_blob(make_test_blob(
            {{"./data/flutter_assets/assets/icon.ico", "stock-icon"}, {"./librustdesk.dll", "core"}},
            "./rustdesk.exe"));
        const auto package = parse_blob(make_test_blob(
            {{"./acme.exe", "branded"}, {"./data/flutter_assets/assets/icon.ico", "acme-icon"}},
            "./acme.exe"));
        REQUIRE(embedded.has_value() && package.has_value());
        const auto merged = merge_payloads(*embedded, *package);
        int icon_count = 0;
        for (const auto& f : merged.files) {
            if (normalize_path(f.path) == "data/flutter_assets/assets/icon.ico") {
                ++icon_count;
                REQUIRE(std::string(f.raw.begin(), f.raw.end()) == "acme-icon");
            }
            if (normalize_path(f.path) == "librustdesk.dll") {
                REQUIRE(std::string(f.raw.begin(), f.raw.end()) == "core");
            }
        }
        REQUIRE(icon_count == 1);
    }

    // Binary trailer append & extract round-trip.
    {
        const std::vector<uint8_t> fake_exe = {0x7F, 'E', 'L', 'F', 1, 2, 3, 4, 'r', 'u', 's', 't', 'd', 'e', 's', 'k'};
        const std::vector<BinaryData> files = {
            BinaryData{md5_hex(std::vector<uint8_t>{'h', 'i'}), {'h', 'i'}, "./a.txt"},
            BinaryData{md5_hex(std::vector<uint8_t>{'x'}), {'x'}, "./sub/b.bin"},
        };
        const auto combined = append_binary_trailer(fake_exe, files, "./app.exe");
        const auto extracted = read_binary_trailer(combined);
        REQUIRE(extracted.has_value());
        REQUIRE(extracted->exe == "./app.exe");
        REQUIRE(extracted->files.size() == 2);
        REQUIRE(extracted->files[0].path == "./a.txt");
        REQUIRE(extracted->files[1].path == "./sub/b.bin");
    }
}

void test_portable_extraction_and_meta() {
    using namespace portable;

    // resolve_within rejects escaping paths.
    const std::filesystem::path base = "/base";
    REQUIRE(resolve_within(base, "./data/logo.png") == base / "data" / "logo.png");
    REQUIRE(resolve_within(base, ".\\data\\logo.png") == base / "data" / "logo.png");
    REQUIRE(!resolve_within(base, "../../etc/passwd").has_value());
    REQUIRE(!resolve_within(base, "/etc/passwd").has_value());
    REQUIRE(!resolve_within(base, "C:\\Windows\\System32\\x.dll").has_value());
    REQUIRE(!resolve_within(base, ".").has_value());
    REQUIRE(!resolve_within(base, "").has_value());

    // app_dir_name follows exe name with fallback to rustdesk.
    REQUIRE(app_dir_name("./acme.exe") == "acme");
    REQUIRE(app_dir_name("C:\\Program Files\\Custom Client.exe") == "custom client");
    REQUIRE(app_dir_name("./.exe") == "rustdesk");
    REQUIRE(app_dir_name("") == "rustdesk");

    // Full temp extraction round-trip with zstd compressed file + skip on unchanged MD5.
    const auto tmp = make_temp_dir("portable");
    const std::string content1 = "hello custom client payload";
    const std::vector<uint8_t> raw1(content1.begin(), content1.end());
    const auto compressed1 = hbb_common::compress(raw1);
    REQUIRE(!compressed1.empty());

    const std::string content2 = "v2 override";
    const std::vector<uint8_t> raw2(content2.begin(), content2.end());
    const auto compressed2 = hbb_common::compress(raw2);

    ParsedBlob embedded;
    embedded.exe = "./rustdesk.exe";
    embedded.files.push_back(
        BinaryData{md5_hex(raw1), compressed1, "./rustdesk.exe"});
    const std::vector<uint8_t> old_raw{'o', 'l', 'd'};
    embedded.files.push_back(
        BinaryData{md5_hex(old_raw), hbb_common::compress(old_raw), "./old_icon.ico"});
    embedded.files.push_back(
        BinaryData{md5_hex(raw2), compressed2, "./keep.txt"});

    const auto embedded_blob = pack_blob(embedded.files, embedded.exe);
    const auto package_blob = make_test_blob({{"./acme.exe", "branded"}, {"./new.txt", "fresh"}}, "./acme.exe");
    const BinaryReader reader = BinaryReader::from_blobs(embedded_blob, package_blob);
    REQUIRE(reader.exe == "./acme.exe");
    REQUIRE(reader.package_paths.size() == 2);

    // First setup extracts all files and writes meta.toml.
    const auto extract_dir = tmp / "extract";
    SetupOptions opts;
    opts.dir = extract_dir;
    opts.clear = false;
    opts.args = {};
    opts.app_metadata = "timestamp = 12345\n";

    const SetupResult res1 = setup_portable(reader, opts);
    REQUIRE(res1.exe_path.has_value());
    REQUIRE(*res1.exe_path == extract_dir / "./acme.exe");
    REQUIRE(res1.ui == true);
    REQUIRE(std::filesystem::exists(*res1.exe_path));
    REQUIRE(std::filesystem::exists(extract_dir / "new.txt"));
    REQUIRE(!std::filesystem::exists(extract_dir / "rustdesk.exe"));
    REQUIRE(std::filesystem::exists(extract_dir / "old_icon.ico"));

    // Second setup with matching timestamp skips full clear and disables splash UI.
    const SetupResult res2 = setup_portable(reader, opts);
    REQUIRE(res2.ui == false);

    // Verify decompressed content (package_blob overrides ./acme.exe).
    auto read_text = [](const std::filesystem::path& p) {
        std::ifstream in(p, std::ios::binary);
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    };
    REQUIRE(read_text(extract_dir / "acme.exe") == "branded");
    REQUIRE(read_text(extract_dir / "keep.txt") == content2);
    REQUIRE(read_text(extract_dir / "new.txt") == "fresh");

    // meta.toml contains timestamp and dropped file tracking.
    uint64_t ts = 0;
    REQUIRE(is_timestamp_matches("timestamp = 12345\n", extract_dir, ts));
    REQUIRE(ts == 12345);
    REQUIRE(!is_timestamp_matches("timestamp = 99999\n", extract_dir, ts));

    // Dropped file cleanup removes files no longer in package_paths.
    const auto dropped_file = extract_dir / "new.txt";
    REQUIRE(std::filesystem::exists(dropped_file));
    const auto failed = remove_dropped_package_files(extract_dir, {"./acme.exe"});
    REQUIRE(failed.empty());
    REQUIRE(!std::filesystem::exists(dropped_file));

    // Verify md5 skip behavior on write_to_file.
    BinaryData same_file{md5_hex(raw2), compressed2, "./keep.txt"};
    REQUIRE(!same_file.write_to_file(extract_dir));

    // Launcher arg parsing and command construction.
    const auto parsed_install = parse_main_args({"C:\\Downloads\\my-install.exe"});
    REQUIRE(parsed_install.click_setup);
    REQUIRE(!parsed_install.quick_support);
    const auto parsed_qs = parse_main_args({"/opt/rustdesk-qs-123.exe"});
    REQUIRE(parsed_qs.quick_support);
    const auto parsed_upd = parse_main_args({"/opt/rustdesk.exe", "--update"});
    REQUIRE(parsed_upd.update_flag);
    const auto parsed_silent = parse_main_args({"/opt/rustdesk.exe", "--silent-install"});
    REQUIRE(parsed_silent.silent_install);

    const auto launch = build_execute_command("/tmp/acme.exe", {"--install"}, true,
                                              "/tmp/installer.exe", true);
    REQUIRE(launch.executable == "/tmp/acme.exe");
    REQUIRE(launch.env.at(std::string(kAppnameRuntimeEnvKey)) == "installer.exe");
    REQUIRE(launch.env.at(std::string(kSetForegroundWindowEnvKey)) == "1");
    REQUIRE(launch.null_stdio);

    // Splash UI gif frame cycling.
    SplashUiState ui;
    ui.load_gif(3);
    ui.start_timer();
    REQUIRE(ui.update_gif() == 0);
    REQUIRE(ui.update_gif() == 1);
    REQUIRE(ui.update_gif() == 2);
    REQUIRE(ui.update_gif() == 0);
    ui.exit();
    REQUIRE(!ui.timer_running);
    REQUIRE(ui.exited);

    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
}

// ============================================================================
// remote_printer tests
// ============================================================================

void test_remote_printer_cups_ipp_and_pdf() {
    using namespace remote_printer;

    // Naming & UTF-16 parity.
    REQUIRE(get_printer_name("RustDesk") == "RustDesk Printer");
    REQUIRE(get_driver_name() == "RustDesk v4 Printer Driver");
    REQUIRE(get_port_name("Acme") == "Acme Printer");
    REQUIRE(is_name_equal("RustDesk Printer", "rustdesk printer"));
    REQUIRE(!is_name_equal("a", "b"));
    REQUIRE(from_utf16(to_utf16("RustDesk Printer \xE2\x9C\x93")) == "RustDesk Printer \xE2\x9C\x93");

    // IPP URI parsing.
    auto u1 = parse_ipp_uri("ipp://192.168.1.50:631/printers/RustDesk");
    REQUIRE(u1.has_value());
    REQUIRE(u1->scheme == "ipp");
    REQUIRE(u1->host == "192.168.1.50");
    REQUIRE(u1->port == 631);
    REQUIRE(u1->resource == "/printers/RustDesk");
    REQUIRE(!u1->secure);

    auto u2 = parse_ipp_uri("ipps://printer.local/ipp/print");
    REQUIRE(u2.has_value());
    REQUIRE(u2->secure);
    REQUIRE(u2->port == 631);
    REQUIRE(!parse_ipp_uri("ftp://example.com").has_value());

    // CUPS printers.conf parsing.
    const std::string conf =
        "<DefaultPrinter RustDesk Printer>\n"
        "Info RustDesk v4 Printer Driver\n"
        "Location Office\n"
        "DeviceURI ipp://127.0.0.1:631/printers/RustDesk\n"
        "State Idle\n"
        "</Printer>\n"
        "<Printer Office_Laser>\n"
        "Info HP LaserJet\n"
        "Location Floor 2\n"
        "DeviceURI socket://10.0.0.25:9100\n"
        "State Idle\n"
        "</Printer>\n"
        "<Printer Broken_Queue>\n"
        "DeviceURI usb://Canon/LBP\n"
        "State Stopped\n"
        "</DefaultPrinter>\n";
    const auto printers = CupsDiscovery::parse_printers_conf(conf);
    REQUIRE(printers.size() == 3);
    REQUIRE(printers[0].name == "RustDesk Printer");
    REQUIRE(printers[0].is_rustdesk_virtual);
    REQUIRE(printers[0].transport == PrinterTransport::Ipp);
    REQUIRE(printers[0].host == "127.0.0.1");
    REQUIRE(printers[0].port == 631);
    REQUIRE(printers[0].location == "Office");
    REQUIRE(printers[0].state == "idle");

    REQUIRE(printers[1].name == "Office_Laser");
    REQUIRE(!printers[1].is_rustdesk_virtual);
    REQUIRE(printers[1].transport == PrinterTransport::Socket);
    REQUIRE(printers[1].host == "10.0.0.25");
    REQUIRE(printers[1].port == 9100);

    REQUIRE(printers[2].transport == PrinterTransport::Local);
    REQUIRE(printers[2].state == "stopped");

    // resolve_cups_server.
    auto srv = CupsDiscovery::resolve_cups_server("cups.local:631");
    REQUIRE(srv.has_value());
    REQUIRE(srv->host == "cups.local");
    REQUIRE(srv->port == 631);

    // IPP protocol encoding/decoding + Print-Job submitter.
    const auto get_attrs = encode_ipp_get_printer_attributes(42, "ipp://127.0.0.1:631/printers/RD");
    REQUIRE(get_attrs.size() > 20);
    REQUIRE(get_attrs[0] == 1 && get_attrs[1] == 1);
    REQUIRE(get_attrs[2] == 0x00 && get_attrs[3] == 0x0B);
    REQUIRE(get_attrs.back() == 0x03);

    // Construct a synthetic valid IPP Print-Job response.
    std::vector<uint8_t> ipp_resp = {1, 1, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01};
    auto push_attr = [&](uint8_t tag, const std::string& name, const std::string& val) {
        ipp_resp.push_back(tag);
        ipp_resp.push_back(static_cast<uint8_t>((name.size() >> 8) & 0xFF));
        ipp_resp.push_back(static_cast<uint8_t>(name.size() & 0xFF));
        ipp_resp.insert(ipp_resp.end(), name.begin(), name.end());
        ipp_resp.push_back(static_cast<uint8_t>((val.size() >> 8) & 0xFF));
        ipp_resp.push_back(static_cast<uint8_t>(val.size() & 0xFF));
        ipp_resp.insert(ipp_resp.end(), val.begin(), val.end());
    };
    push_attr(0x42, "printer-name", "RustDesk Printer");
    push_attr(0x44, "document-format-supported", "application/pdf");
    push_attr(0x41, "status-message", "successful-ok");
    ipp_resp.push_back(0x03);

    uint8_t status_code = 1;
    std::vector<IppAttribute> attrs;
    std::string status_msg;
    REQUIRE(decode_ipp_response(ipp_resp, status_code, attrs, status_msg));
    REQUIRE(status_code == 0);
    REQUIRE(status_msg == "successful-ok");
    auto parsed_attrs = parse_ipp_printer_attributes(attrs);
    REQUIRE(parsed_attrs.has_value());
    REQUIRE(parsed_attrs->printer_name == "RustDesk Printer");
    REQUIRE(parsed_attrs->accepts_pdf);

    // PDF validation and spooling.
    const auto tmp = make_temp_dir("printer");
    PdfSpooler spooler(tmp / "spool");
    const std::vector<uint8_t> pdf = {'%', 'P', 'D', 'F', '-', '1', '.', '7', '\n', '%', '%', 'E', 'O', 'F', '\n'};
    REQUIRE(validate_pdf_header(pdf).valid);
    REQUIRE(validate_pdf_header(pdf).version == "1.7");
    REQUIRE(!validate_pdf_header({'n', 'o', 't', 'p', 'd', 'f'}).valid);

    bool threw = false;
    try {
        spooler.spool_pdf("RustDesk Printer", "bad.pdf", {'b', 'a', 'd'});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    REQUIRE(threw);

    const auto job = spooler.spool_pdf("RustDesk Printer", "Invoice 2026/01.pdf", pdf, "alice", 2);
    REQUIRE(job.job_id == 1);
    REQUIRE(job.size_bytes == pdf.size());
    REQUIRE(job.copies == 2);
    REQUIRE(std::filesystem::exists(job.file_path));
    REQUIRE(spooler.list_jobs().size() == 1);

    // IPP network submitter with mock transport.
    bool received_print_job = false;
    IppNetworkSubmitter ipp_sub("ipp://127.0.0.1:631/printers/RustDesk Printer",
                                [&](const IppUri& uri, const std::vector<uint8_t>& req) {
                                    REQUIRE(uri.host == "127.0.0.1");
                                    REQUIRE(uri.port == 631);
                                    REQUIRE(req[2] == 0x00 && req[3] == 0x02);
                                    received_print_job = true;
                                    return ipp_resp;
                                });
    const auto sub_res = ipp_sub.submit(job);
    REQUIRE(received_print_job);
    REQUIRE(sub_res.success);
    REQUIRE(sub_res.job_id == 1);
    REQUIRE(spooler.mark_submitted(job.job_id, sub_res.cups_job_uri));

    // Local spool submitter.
    LocalSpoolSubmitter local_sub(tmp / "queue");
    const auto local_res = local_sub.submit(job);
    REQUIRE(local_res.success);
    REQUIRE(local_res.cups_job_uri.find("/jobs/") != std::string::npos);
    REQUIRE(local_sub.submitted_uris().size() == 1);

    // CUPS command builder.
    CupsCommandSubmitter cmd_sub(false);
    const auto lp_cmd = cmd_sub.build_lp_command(job);
    REQUIRE(lp_cmd.size() == 10);
    REQUIRE(lp_cmd[0] == "lp");
    REQUIRE(lp_cmd[1] == "-d");
    REQUIRE(lp_cmd[2] == "RustDesk Printer");

    // Cancel & purge cleanup.
    REQUIRE(spooler.cancel_job(job.job_id));
    REQUIRE(!std::filesystem::exists(job.file_path));

    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
}

void test_remote_printer_setup_and_enumeration() {
    using namespace remote_printer;

    // Driver INF path resolution.
    const auto tmp = make_temp_dir("printer_setup");
    const auto fake_exe = tmp / "rustdesk.exe";
    {
        std::ofstream out(fake_exe);
        out << "dummy-exe";
    }
    bool threw = false;
    try {
        get_driver_inf_abs_path(fake_exe);
    } catch (const std::runtime_error&) {
        threw = true;
    }
    REQUIRE(threw);

    const auto inf_path = tmp / std::filesystem::path(kRdDriverInfPath);
    std::filesystem::create_directories(inf_path.parent_path());
    {
        std::ofstream out(inf_path);
        out << "[Version]\nSignature=\"$Windows NT$\"\n";
    }
    REQUIRE(get_driver_inf_abs_path(fake_exe) == inf_path);

    // Full install -> enumerate -> re-install -> uninstall lifecycle via InMemory backend.
    InMemoryPrinterBackend backend;
    REQUIRE(!is_printer_added(backend, get_printer_name("RustDesk")));
    REQUIRE(!is_port_exists(backend, get_port_name("RustDesk")));

    install_update_printer(backend, "RustDesk", inf_path);
    REQUIRE(is_printer_added(backend, get_printer_name("RustDesk")));
    REQUIRE(is_port_exists(backend, get_port_name("RustDesk")));
    REQUIRE(get_printer_installed_on_port(backend, get_port_name("RustDesk")) ==
            std::optional<std::string>("RustDesk Printer"));
    REQUIRE(get_installed_driver_version(backend, get_driver_name()).has_value());
    REQUIRE(find_inf(backend, get_driver_name()) == inf_path.string());

    // Re-install replaces existing printer and driver cleanly.
    install_update_printer(backend, "RustDesk", inf_path);
    REQUIRE(backend.enum_local_printers().size() == 1);
    REQUIRE(backend.enum_printer_drivers().size() == 1);

    // check_delete_local_port fails while printer is installed on port.
    threw = false;
    try {
        check_delete_local_port(backend, get_port_name("RustDesk"));
    } catch (const std::runtime_error& e) {
        threw = std::string(e.what()).find("installed on the port") != std::string::npos;
    }
    REQUIRE(threw);

    // Uninstall removes printer, driver, and port.
    uninstall_printer(backend, "RustDesk");
    REQUIRE(!is_printer_added(backend, get_printer_name("RustDesk")));
    REQUIRE(!is_port_exists(backend, get_port_name("RustDesk")));
    REQUIRE(backend.enum_local_printers().empty());
    REQUIRE(backend.enum_printer_drivers().empty());

    // Global API with swapped backend.
    auto mem = std::make_shared<InMemoryPrinterBackend>();
    set_default_backend(mem);
    REQUIRE(!is_rd_printer_installed("Acme"));
    install_update_printer(*mem, "Acme", inf_path);
    REQUIRE(is_rd_printer_installed("Acme"));
    uninstall_printer("Acme");
    REQUIRE(!is_rd_printer_installed("Acme"));
    reset_default_backend();

    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
}

}  // namespace

int main() {
    try {
        test_virtual_display_mode_and_monitors();
        test_portable_blob_and_merge();
        test_portable_extraction_and_meta();
        test_remote_printer_cups_ipp_and_pdf();
        test_remote_printer_setup_and_enumeration();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "test_aux_libs exception: %s\n", e.what());
        return 1;
    }
    std::printf("test_aux_libs: all checks passed\n");
    return 0;
}
