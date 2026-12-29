// SPDX-License-Identifier: AGPL-3.0-only
// remote_printer.hpp — C++20 translation of modern libs/remote_printer
// (src/lib.rs, src/setup/{mod,setup,port,printer,driver}.rs; 8cf2266, 1.5.5)
// plus cross-platform CUPS/IPP discovery, PDF spooling, and job submission.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace remote_printer {

// --- Constants from lib.rs / setup/*.rs --------------------------------------
inline constexpr std::string_view kRdDriverInfPath =
    "drivers/RustDeskPrinterDriver/RustDeskPrinterDriver.inf";
inline constexpr std::string_view kXcvMonitorLocalPort = ",XcvMonitor Local Port";
inline constexpr uint32_t kHresultErrElementNotFound = 0x80070490u;
inline constexpr uint16_t kDefaultIppPort = 631;

// --- Naming & UTF-16 helpers (lib.rs / setup/mod.rs) -------------------------
std::string get_printer_name(std::string_view app_name);
std::string get_driver_name();
std::string get_port_name(std::string_view app_name);

// Case-insensitive name comparison (lstrcmpiW parity on Windows; ASCII
// case-folding on all platforms).
bool is_name_equal(std::string_view a, std::string_view b);

std::u16string to_utf16(std::string_view s);
std::string from_utf16(const std::u16string& w);
std::string from_utf16_lossy(const std::u16string& w);
std::vector<uint16_t> get_wstr_bytes(const uint16_t* p);

// --- CUPS / IPP discovery & protocol encoding --------------------------------
enum class PrinterTransport {
    Local,
    Cups,
    Ipp,
    Ipps,
    Socket,
    Unknown,
};

struct DiscoveredPrinter {
    std::string name;
    std::string uri;
    PrinterTransport transport = PrinterTransport::Unknown;
    std::string host;
    uint16_t port = 0;
    std::string resource;
    std::string model;
    std::string location;
    std::string state;
    bool is_rustdesk_virtual = false;

    bool operator==(const DiscoveredPrinter&) const = default;
};

struct IppUri {
    std::string scheme;
    std::string host;
    uint16_t port = kDefaultIppPort;
    std::string resource;
    bool secure = false;

    bool operator==(const IppUri&) const = default;
};

std::optional<IppUri> parse_ipp_uri(std::string_view uri);

struct IppAttribute {
    std::string name;
    uint8_t value_tag = 0x41;
    std::string value;
};

struct IppPrinterAttributes {
    std::string printer_name;
    std::string printer_uri_supported;
    std::string printer_make_and_model;
    std::string printer_state;
    bool accepts_pdf = false;
};

// IPP binary protocol encoders/decoders (IPP/1.1, operation-id:
// 0x000B Get-Printer-Attributes, 0x0002 Print-Job).
std::vector<uint8_t> encode_ipp_get_printer_attributes(
    uint32_t request_id, std::string_view printer_uri, std::string_view charset = "utf-8",
    std::string_view language = "en");

std::vector<uint8_t> encode_ipp_print_job(
    uint32_t request_id, std::string_view printer_uri, std::string_view job_name,
    std::string_view user_name, const std::vector<uint8_t>& pdf_bytes);

bool decode_ipp_response(const std::vector<uint8_t>& data, uint8_t& status_code,
                         std::vector<IppAttribute>& attributes, std::string& status_message);

std::optional<IppPrinterAttributes> parse_ipp_printer_attributes(
    const std::vector<IppAttribute>& attrs);

// --- PDF spooling & validation -----------------------------------------------
struct PdfValidationResult {
    bool valid = false;
    std::string version;
    std::string error;
};

PdfValidationResult validate_pdf_header(const std::vector<uint8_t>& pdf_bytes);

struct SpooledJob {
    uint64_t job_id = 0;
    std::string printer_name;
    std::string document_name;
    std::string owner = "rustdesk";
    std::filesystem::path file_path;
    size_t size_bytes = 0;
    uint32_t copies = 1;
    bool submitted = false;
    std::string cups_job_uri;
    std::string status = "pending";
};

class PdfSpooler {
public:
    explicit PdfSpooler(std::filesystem::path spool_dir);

    SpooledJob spool_pdf(std::string_view printer_name, std::string_view document_name,
                         const std::vector<uint8_t>& pdf_bytes,
                         std::string_view owner = "rustdesk", uint32_t copies = 1);

    std::vector<SpooledJob> list_jobs() const;
    std::optional<SpooledJob> get_job(uint64_t job_id) const;
    bool mark_submitted(uint64_t job_id, std::string_view cups_job_uri);
    bool cancel_job(uint64_t job_id);
    size_t purge_files();

    const std::filesystem::path& spool_dir() const { return spool_dir_; }

private:
    std::filesystem::path spool_dir_;
    mutable std::mutex mutex_;
    uint64_t next_job_id_ = 1;
    std::vector<SpooledJob> jobs_;
};

// --- CUPS configuration & discovery ------------------------------------------
class CupsDiscovery {
public:
    static std::vector<DiscoveredPrinter> parse_printers_conf(std::string_view conf_content);
    static std::vector<DiscoveredPrinter> discover_from_config(
        const std::filesystem::path& printers_conf);
    static std::vector<DiscoveredPrinter> discover_environment();
    static std::optional<IppUri> resolve_cups_server(std::string_view cups_server);
    static std::optional<std::string> default_printers_conf_path();
};

// --- Job submission ----------------------------------------------------------
struct JobSubmissionResult {
    bool success = false;
    uint64_t job_id = 0;
    std::string cups_job_uri;
    std::string message;
};

class JobSubmitter {
public:
    virtual ~JobSubmitter() = default;
    virtual JobSubmissionResult submit(const SpooledJob& job) = 0;
};

// Local queue submitter that records submitted jobs without requiring a running
// CUPS daemon (also useful for testing and offline fallback).
class LocalSpoolSubmitter : public JobSubmitter {
public:
    explicit LocalSpoolSubmitter(std::filesystem::path queue_dir = {});

    JobSubmissionResult submit(const SpooledJob& job) override;
    const std::vector<std::string>& submitted_uris() const { return submitted_uris_; }

private:
    std::filesystem::path queue_dir_;
    uint64_t next_cups_job_id_ = 1000;
    std::vector<std::string> submitted_uris_;
};

// CUPS lp-command submitter. Builds `lp` invocation and optionally executes it.
class CupsCommandSubmitter : public JobSubmitter {
public:
    explicit CupsCommandSubmitter(bool execute_enabled = false);

    JobSubmissionResult submit(const SpooledJob& job) override;
    std::vector<std::string> build_lp_command(const SpooledJob& job) const;

private:
    bool execute_enabled_ = false;
};

// IPP Print-Job network submitter with injectable transport for testing.
class IppNetworkSubmitter : public JobSubmitter {
public:
    using TransportFn = std::function<std::vector<uint8_t>(const IppUri&,
                                                           const std::vector<uint8_t>&)>;

    IppNetworkSubmitter(std::string printer_uri, TransportFn transport);

    JobSubmissionResult submit(const SpooledJob& job) override;

private:
    std::string printer_uri_;
    TransportFn transport_;
};

// --- Printer / Driver / Port backend abstraction & setup ---------------------
struct PrinterInfo {
    std::string name;
    std::string driver;
    std::string port;
    bool is_local = true;

    bool operator==(const PrinterInfo&) const = default;
};

struct DriverInfo {
    std::string name;
    uint64_t version = 0;
    std::string inf_path;

    bool operator==(const DriverInfo&) const = default;
};

class PrinterBackend {
public:
    virtual ~PrinterBackend() = default;

    virtual std::vector<PrinterInfo> enum_local_printers() = 0;
    virtual std::vector<std::string> enum_ports() = 0;
    virtual std::vector<DriverInfo> enum_printer_drivers() = 0;
    virtual void add_local_port(std::string_view port) = 0;
    virtual void delete_local_port(std::string_view port) = 0;
    virtual void add_printer(std::string_view name, std::string_view driver,
                             std::string_view port) = 0;
    virtual void delete_printer(std::string_view name) = 0;
    virtual void install_driver(std::string_view name, std::string_view inf_path) = 0;
    virtual void uninstall_driver(std::string_view name) = 0;
};

// Stateful in-memory backend for non-Windows platforms and unit tests.
class InMemoryPrinterBackend : public PrinterBackend {
public:
    std::vector<PrinterInfo> enum_local_printers() override;
    std::vector<std::string> enum_ports() override;
    std::vector<DriverInfo> enum_printer_drivers() override;
    void add_local_port(std::string_view port) override;
    void delete_local_port(std::string_view port) override;
    void add_printer(std::string_view name, std::string_view driver,
                     std::string_view port) override;
    void delete_printer(std::string_view name) override;
    void install_driver(std::string_view name, std::string_view inf_path) override;
    void uninstall_driver(std::string_view name) override;

    void seed_port(std::string_view port);
    void seed_driver(std::string_view name, uint64_t version, std::string_view inf_path = {});
    void seed_printer(std::string_view name, std::string_view driver, std::string_view port);

private:
    std::vector<std::string> ports_;
    std::vector<DriverInfo> drivers_;
    std::vector<PrinterInfo> printers_;
};

// Windows WinSpool backend (real Win32 calls under _WIN32, in-memory fallback
// abstraction elsewhere so cross-platform code compiles and tests cleanly).
class WindowsPrinterBackend : public PrinterBackend {
public:
    std::vector<PrinterInfo> enum_local_printers() override;
    std::vector<std::string> enum_ports() override;
    std::vector<DriverInfo> enum_printer_drivers() override;
    void add_local_port(std::string_view port) override;
    void delete_local_port(std::string_view port) override;
    void add_printer(std::string_view name, std::string_view driver,
                     std::string_view port) override;
    void delete_printer(std::string_view name) override;
    void install_driver(std::string_view name, std::string_view inf_path) override;
    void uninstall_driver(std::string_view name) override;

private:
    InMemoryPrinterBackend fallback_;
};

// Global setup mutex parity (SETUP_MTX in setup/setup.rs).
std::mutex& setup_mutex();

// Backend-based operations (matching setup/port.rs, setup/printer.rs, setup/driver.rs).
bool is_printer_added(PrinterBackend& backend, std::string_view name);
std::optional<std::string> get_printer_installed_on_port(PrinterBackend& backend,
                                                         std::string_view port);
std::optional<uint64_t> get_installed_driver_version(PrinterBackend& backend,
                                                     std::string_view name);
std::string find_inf(PrinterBackend& backend, std::string_view name);

bool is_port_exists(PrinterBackend& backend, std::string_view name);
void check_add_local_port(PrinterBackend& backend, std::string_view port);
void check_delete_local_port(PrinterBackend& backend, std::string_view port);

std::filesystem::path get_driver_inf_abs_path(const std::filesystem::path& exe_path);

void install_update_printer(PrinterBackend& backend, std::string_view app_name,
                            const std::filesystem::path& inf_file);
void uninstall_printer(PrinterBackend& backend, std::string_view app_name);

// Top-level exports from lib.rs using global backend.
std::shared_ptr<PrinterBackend> get_default_backend();
void set_default_backend(std::shared_ptr<PrinterBackend> backend);
void reset_default_backend();

bool is_rd_printer_installed(std::string_view app_name);
void install_update_printer(std::string_view app_name);
void uninstall_printer(std::string_view app_name);

}  // namespace remote_printer
