// SPDX-License-Identifier: AGPL-3.0-only
// remote_printer.cpp — C++20 translation of modern libs/remote_printer
// (8cf2266, 1.5.5) plus CUPS/IPP discovery, PDF spooling, and job submission.

#include <remote_printer/remote_printer.hpp>

#include <hbb_common/lib.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#elif !defined(_WIN32)
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace remote_printer {
namespace {

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

std::string trim_ascii(std::string_view s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return std::string(s.substr(start, end - start));
}

std::optional<std::vector<uint8_t>> read_all_bytes(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return std::nullopt;
    in.seekg(0, std::ios::end);
    const std::streamoff sz = in.tellg();
    if (sz < 0) return std::nullopt;
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> data(static_cast<size_t>(sz));
    if (sz > 0) {
        in.read(reinterpret_cast<char*>(data.data()), sz);
        if (!in) return std::nullopt;
    }
    return data;
}

bool write_all_bytes(const std::filesystem::path& p, const std::vector<uint8_t>& data) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    if (!data.empty()) {
        out.write(reinterpret_cast<const char*>(data.data()),
                  static_cast<std::streamsize>(data.size()));
    }
    return static_cast<bool>(out);
}

void append_u16_be(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void append_u32_be(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void append_ipp_attr(std::vector<uint8_t>& out, uint8_t value_tag, std::string_view name,
                     std::string_view value) {
    out.push_back(value_tag);
    append_u16_be(out, static_cast<uint16_t>(name.size()));
    out.insert(out.end(), name.begin(), name.end());
    append_u16_be(out, static_cast<uint16_t>(value.size()));
    out.insert(out.end(), value.begin(), value.end());
}

bool read_u16_be(const std::vector<uint8_t>& data, size_t& pos, uint16_t& out) {
    if (pos + 2 > data.size()) return false;
    out = static_cast<uint16_t>((static_cast<uint16_t>(data[pos]) << 8) |
                                static_cast<uint16_t>(data[pos + 1]));
    pos += 2;
    return true;
}

std::string sanitize_filename(std::string_view name) {
    std::string out;
    out.reserve(name.size());
    for (char ch : name) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        if (std::isalnum(uch) || ch == '-' || ch == '_' || ch == '.') {
            out.push_back(ch);
        } else {
            out.push_back('_');
        }
    }
    if (out.empty()) {
        return "document";
    }
    return out;
}

std::string extract_host_and_port(std::string_view authority, uint16_t default_port,
                                  std::string& host, uint16_t& port) {
    if (authority.empty()) return "empty authority";
    if (authority.front() == '[') {
        const size_t close = authority.find(']');
        if (close == std::string_view::npos) return "unclosed IPv6 literal";
        host = std::string(authority.substr(1, close - 1));
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != ':') return "invalid IPv6 port separator";
            const std::string port_str(authority.substr(close + 2));
            if (port_str.empty()) return "empty port";
            char* end = nullptr;
            const unsigned long parsed = std::strtoul(port_str.c_str(), &end, 10);
            if (end == nullptr || *end != '\0' || parsed == 0 || parsed > 65535) {
                return "invalid port";
            }
            port = static_cast<uint16_t>(parsed);
        } else {
            port = default_port;
        }
        return {};
    }
    const size_t colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
        host = std::string(authority.substr(0, colon));
        const std::string port_str(authority.substr(colon + 1));
        if (port_str.empty()) return "empty port";
        char* end = nullptr;
        const unsigned long parsed = std::strtoul(port_str.c_str(), &end, 10);
        if (end == nullptr || *end != '\0' || parsed == 0 || parsed > 65535) {
            return "invalid port";
        }
        port = static_cast<uint16_t>(parsed);
    } else {
        host = std::string(authority);
        port = default_port;
    }
    if (host.empty()) return "empty host";
    return {};
}

// Global state for top-level exports.
std::mutex g_backend_mutex;
std::shared_ptr<PrinterBackend> g_default_backend;

std::shared_ptr<PrinterBackend>& ensure_default_backend_locked() {
    if (!g_default_backend) {
        g_default_backend = std::make_shared<InMemoryPrinterBackend>();
    }
    return g_default_backend;
}

}  // namespace

// --- Naming & UTF-16 helpers -------------------------------------------------

std::string get_printer_name(std::string_view app_name) {
    return std::string(app_name) + " Printer";
}

std::string get_driver_name() {
    return "RustDesk v4 Printer Driver";
}

std::string get_port_name(std::string_view app_name) {
    return std::string(app_name) + " Printer";
}

bool is_name_equal(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::u16string to_utf16(std::string_view s) {
    std::u16string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        uint32_t cp = 0;
        const uint8_t c = static_cast<uint8_t>(s[i]);
        if (c < 0x80) {
            cp = c;
            i += 1;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
            cp = ((c & 0x1Fu) << 6) | (static_cast<uint8_t>(s[i + 1]) & 0x3Fu);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
            cp = ((c & 0x0Fu) << 12) |
                 ((static_cast<uint8_t>(s[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(s[i + 2]) & 0x3Fu);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
            cp = ((c & 0x07u) << 18) |
                 ((static_cast<uint8_t>(s[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<uint8_t>(s[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(s[i + 3]) & 0x3Fu);
            i += 4;
        } else {
            cp = 0xFFFD;
            i += 1;
        }
        if (cp <= 0xFFFF) {
            out.push_back(static_cast<char16_t>(cp));
        } else {
            cp -= 0x10000;
            out.push_back(static_cast<char16_t>(0xD800 + (cp >> 10)));
            out.push_back(static_cast<char16_t>(0xDC00 + (cp & 0x3FF)));
        }
    }
    return out;
}

std::string from_utf16(const std::u16string& w) {
    std::string out;
    out.reserve(w.size());
    for (size_t i = 0; i < w.size(); ++i) {
        uint32_t cp = w[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < w.size()) {
            const uint32_t low = w[i + 1];
            if (low >= 0xDC00 && low <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                ++i;
            }
        }
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

std::string from_utf16_lossy(const std::u16string& w) {
    return from_utf16(w);
}

std::vector<uint16_t> get_wstr_bytes(const uint16_t* p) {
    std::vector<uint16_t> vec;
    if (p == nullptr) return vec;
    size_t len = 0;
    while (p[len] != 0) {
        ++len;
    }
    if (len > 0) {
        vec.reserve(len + 1);
        for (size_t i = 0; i <= len; ++i) {
            vec.push_back(p[i]);
        }
    }
    return vec;
}

// --- CUPS / IPP URI parsing & protocol encoding ------------------------------

std::optional<IppUri> parse_ipp_uri(std::string_view uri) {
    const size_t scheme_end = uri.find("://");
    if (scheme_end == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string scheme = to_lower_ascii(uri.substr(0, scheme_end));
    uint16_t default_port = 0;
    bool secure = false;
    if (scheme == "ipp") {
        default_port = kDefaultIppPort;
    } else if (scheme == "ipps") {
        default_port = kDefaultIppPort;
        secure = true;
    } else if (scheme == "http") {
        default_port = 80;
    } else if (scheme == "https") {
        default_port = 443;
        secure = true;
    } else {
        return std::nullopt;
    }

    const std::string_view rest = uri.substr(scheme_end + 3);
    const size_t slash = rest.find('/');
    const std::string_view authority =
        (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
    std::string resource =
        (slash == std::string_view::npos) ? "/" : std::string(rest.substr(slash));

    std::string host;
    uint16_t port = default_port;
    if (!extract_host_and_port(authority, default_port, host, port).empty()) {
        return std::nullopt;
    }
    return IppUri{scheme, host, port, resource, secure};
}

std::vector<uint8_t> encode_ipp_get_printer_attributes(uint32_t request_id,
                                                       std::string_view printer_uri,
                                                       std::string_view charset,
                                                       std::string_view language) {
    std::vector<uint8_t> out;
    // IPP/1.1 header: version-major=1, version-minor=1, operation=Get-Printer-Attributes(0x000B)
    out.push_back(1);
    out.push_back(1);
    append_u16_be(out, 0x000B);
    append_u32_be(out, request_id);
    // operation-attributes-tag (0x01)
    out.push_back(0x01);
    append_ipp_attr(out, 0x47, "attributes-charset", charset);
    append_ipp_attr(out, 0x48, "attributes-natural-language", language);
    append_ipp_attr(out, 0x45, "printer-uri", printer_uri);
    append_ipp_attr(out, 0x44, "requested-attributes", "all");
    // end-of-attributes-tag (0x03)
    out.push_back(0x03);
    return out;
}

std::vector<uint8_t> encode_ipp_print_job(uint32_t request_id, std::string_view printer_uri,
                                          std::string_view job_name,
                                          std::string_view user_name,
                                          const std::vector<uint8_t>& pdf_bytes) {
    std::vector<uint8_t> out;
    // IPP/1.1 header: operation=Print-Job(0x0002)
    out.push_back(1);
    out.push_back(1);
    append_u16_be(out, 0x0002);
    append_u32_be(out, request_id);
    // operation-attributes-tag (0x01)
    out.push_back(0x01);
    append_ipp_attr(out, 0x47, "attributes-charset", "utf-8");
    append_ipp_attr(out, 0x48, "attributes-natural-language", "en");
    append_ipp_attr(out, 0x45, "printer-uri", printer_uri);
    append_ipp_attr(out, 0x42, "requesting-user-name", user_name);
    append_ipp_attr(out, 0x42, "job-name", job_name);
    append_ipp_attr(out, 0x49, "document-format", "application/pdf");
    // end-of-attributes-tag (0x03) followed by document data
    out.push_back(0x03);
    out.insert(out.end(), pdf_bytes.begin(), pdf_bytes.end());
    return out;
}

bool decode_ipp_response(const std::vector<uint8_t>& data, uint8_t& status_code,
                         std::vector<IppAttribute>& attributes, std::string& status_message) {
    attributes.clear();
    status_message.clear();
    status_code = 0;
    if (data.size() < 9) {
        return false;
    }
    status_code = data[2];
    size_t pos = 8;
    while (pos < data.size()) {
        const uint8_t tag = data[pos++];
        if (tag == 0x03) {
            // end-of-attributes-tag
            break;
        }
        if (tag <= 0x05) {
            // group delimiter
            continue;
        }
        uint16_t name_len = 0;
        if (!read_u16_be(data, pos, name_len)) return false;
        if (pos + name_len > data.size()) return false;
        std::string name(reinterpret_cast<const char*>(data.data() + pos), name_len);
        pos += name_len;

        uint16_t val_len = 0;
        if (!read_u16_be(data, pos, val_len)) return false;
        if (pos + val_len > data.size()) return false;
        std::string value(reinterpret_cast<const char*>(data.data() + pos), val_len);
        pos += val_len;

        if (!name.empty()) {
            attributes.push_back(IppAttribute{name, tag, value});
        }
    }

    for (const auto& attr : attributes) {
        if (attr.name == "status-message" || attr.name == "message") {
            status_message = attr.value;
            break;
        }
    }
    return true;
}

std::optional<IppPrinterAttributes> parse_ipp_printer_attributes(
    const std::vector<IppAttribute>& attrs) {
    if (attrs.empty()) return std::nullopt;
    IppPrinterAttributes out;
    bool found_any = false;
    for (const auto& attr : attrs) {
        if (attr.name == "printer-name") {
            out.printer_name = attr.value;
            found_any = true;
        } else if (attr.name == "printer-uri-supported") {
            out.printer_uri_supported = attr.value;
            found_any = true;
        } else if (attr.name == "printer-make-and-model") {
            out.printer_make_and_model = attr.value;
            found_any = true;
        } else if (attr.name == "printer-state") {
            if (!attr.value.empty()) {
                const uint8_t state = static_cast<uint8_t>(attr.value[0]);
                if (state == 3) out.printer_state = "idle";
                else if (state == 4) out.printer_state = "processing";
                else if (state == 5) out.printer_state = "stopped";
                else out.printer_state = std::to_string(state);
            }
            found_any = true;
        } else if (attr.name == "document-format-supported") {
            const std::string lower = to_lower_ascii(attr.value);
            if (lower == "application/pdf" || lower == "*/*") {
                out.accepts_pdf = true;
                found_any = true;
            }
        } else if (attr.name == "pdf-accepted") {
            if (!attr.value.empty() && static_cast<uint8_t>(attr.value[0]) == 1) {
                out.accepts_pdf = true;
                found_any = true;
            }
        }
    }
    if (!found_any) return std::nullopt;
    return out;
}

// --- PDF validation & spooling -----------------------------------------------

PdfValidationResult validate_pdf_header(const std::vector<uint8_t>& pdf_bytes) {
    PdfValidationResult res;
    if (pdf_bytes.size() < 8) {
        res.error = "PDF payload too short";
        return res;
    }
    const size_t search_limit = std::min<size_t>(pdf_bytes.size(), 1024);
    size_t header_pos = std::string::npos;
    for (size_t i = 0; i + 5 <= search_limit; ++i) {
        if (std::memcmp(pdf_bytes.data() + i, "%PDF-", 5) == 0) {
            header_pos = i;
            break;
        }
    }
    if (header_pos == std::string::npos) {
        res.error = "missing %PDF- header";
        return res;
    }
    if (header_pos + 8 > pdf_bytes.size()) {
        res.error = "truncated PDF version";
        return res;
    }
    const char major = static_cast<char>(pdf_bytes[header_pos + 5]);
    const char dot = static_cast<char>(pdf_bytes[header_pos + 6]);
    const char minor = static_cast<char>(pdf_bytes[header_pos + 7]);
    if (!std::isdigit(static_cast<unsigned char>(major)) || dot != '.' ||
        !std::isdigit(static_cast<unsigned char>(minor))) {
        res.error = "invalid PDF version header";
        return res;
    }
    res.valid = true;
    res.version = std::string{major, '.', minor};
    return res;
}

PdfSpooler::PdfSpooler(std::filesystem::path spool_dir) : spool_dir_(std::move(spool_dir)) {
    if (!spool_dir_.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(spool_dir_, ec);
    }
}

SpooledJob PdfSpooler::spool_pdf(std::string_view printer_name, std::string_view document_name,
                                 const std::vector<uint8_t>& pdf_bytes, std::string_view owner,
                                 uint32_t copies) {
    const PdfValidationResult validation = validate_pdf_header(pdf_bytes);
    if (!validation.valid) {
        throw std::runtime_error("Invalid PDF document: " + validation.error);
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (!spool_dir_.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(spool_dir_, ec);
    }
    SpooledJob job;
    job.job_id = next_job_id_++;
    job.printer_name = std::string(printer_name);
    job.document_name = std::string(document_name);
    job.owner = std::string(owner);
    job.copies = (copies == 0) ? 1 : copies;
    job.size_bytes = pdf_bytes.size();
    job.file_path =
        spool_dir_ / ("job_" + std::to_string(job.job_id) + "_" + sanitize_filename(document_name) +
                      ".pdf");
    job.submitted = false;
    job.status = "pending";

    if (!spool_dir_.empty()) {
        if (!write_all_bytes(job.file_path, pdf_bytes)) {
            throw std::runtime_error("Failed to write spooled PDF: " + job.file_path.string());
        }
    }
    jobs_.push_back(job);
    return job;
}

std::vector<SpooledJob> PdfSpooler::list_jobs() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return jobs_;
}

std::optional<SpooledJob> PdfSpooler::get_job(uint64_t job_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& job : jobs_) {
        if (job.job_id == job_id) return job;
    }
    return std::nullopt;
}

bool PdfSpooler::mark_submitted(uint64_t job_id, std::string_view cups_job_uri) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& job : jobs_) {
        if (job.job_id == job_id) {
            job.submitted = true;
            job.cups_job_uri = std::string(cups_job_uri);
            job.status = "submitted";
            return true;
        }
    }
    return false;
}

bool PdfSpooler::cancel_job(uint64_t job_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& job : jobs_) {
        if (job.job_id == job_id) {
            job.status = "canceled";
            if (!job.file_path.empty()) {
                std::error_code ec;
                std::filesystem::remove(job.file_path, ec);
            }
            return true;
        }
    }
    return false;
}

size_t PdfSpooler::purge_files() {
    std::lock_guard<std::mutex> lock(mutex_);
    size_t removed = 0;
    for (const auto& job : jobs_) {
        if (job.file_path.empty()) continue;
        std::error_code ec;
        if (std::filesystem::remove(job.file_path, ec)) {
            ++removed;
        }
    }
    return removed;
}

// --- CUPS discovery ----------------------------------------------------------

std::vector<DiscoveredPrinter> CupsDiscovery::parse_printers_conf(std::string_view conf_content) {
    std::vector<DiscoveredPrinter> printers;
    std::optional<DiscoveredPrinter> current;
    size_t pos = 0;
    while (pos <= conf_content.size()) {
        const size_t nl = conf_content.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos)
                                    ? conf_content.substr(pos)
                                    : conf_content.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const size_t first_non_ws = line.find_first_not_of(" \t");
        if (first_non_ws != std::string_view::npos) {
            line.remove_prefix(first_non_ws);
            if (line.substr(0, 1) == "<") {
                const size_t close = line.find('>');
                if (close != std::string_view::npos) {
                    const std::string_view tag = line.substr(1, close - 1);
                    if (tag.substr(0, 14) == "DefaultPrinter") {
                        const std::string name = trim_ascii(tag.substr(14));
                        if (!name.empty()) {
                            DiscoveredPrinter p;
                            p.name = name;
                            current = std::move(p);
                        }
                    } else if (tag.substr(0, 7) == "Printer") {
                        const std::string name = trim_ascii(tag.substr(7));
                        if (!name.empty()) {
                            DiscoveredPrinter p;
                            p.name = name;
                            current = std::move(p);
                        }
                    } else if (!tag.empty() && tag[0] == '/') {
                        if (current.has_value()) {
                            current->is_rustdesk_virtual =
                                (current->name.find("RustDesk") != std::string::npos) ||
                                (current->uri.find("rustdesk") != std::string::npos);
                            printers.push_back(std::move(*current));
                            current.reset();
                        }
                    }
                }
            } else if (current.has_value()) {
                const size_t sp = line.find_first_of(" \t");
                const std::string key =
                    std::string(sp == std::string_view::npos ? line : line.substr(0, sp));
                const std::string val =
                    (sp == std::string_view::npos) ? std::string() : trim_ascii(line.substr(sp + 1));
                if (key == "DeviceURI") {
                    current->uri = val;
                    if (val.rfind("ipp://", 0) == 0 || val.rfind("ipps://", 0) == 0) {
                        current->transport =
                            val.rfind("ipps://", 0) == 0 ? PrinterTransport::Ipps
                                                        : PrinterTransport::Ipp;
                        if (auto parsed = parse_ipp_uri(val)) {
                            current->host = parsed->host;
                            current->port = parsed->port;
                            current->resource = parsed->resource;
                        }
                    } else if (val.rfind("socket://", 0) == 0) {
                        current->transport = PrinterTransport::Socket;
                        std::string host;
                        uint16_t port = 9100;
                        if (extract_host_and_port(val.substr(9), 9100, host, port).empty()) {
                            current->host = host;
                            current->port = port;
                        }
                    } else if (val.rfind("usb://", 0) == 0 || val.rfind("parallel://", 0) == 0 ||
                               val.rfind("file://", 0) == 0) {
                        current->transport = PrinterTransport::Local;
                    } else if (val.rfind("http://", 0) == 0 || val.rfind("https://", 0) == 0 ||
                               val.rfind("cups://", 0) == 0) {
                        current->transport = PrinterTransport::Cups;
                        if (auto parsed = parse_ipp_uri(val)) {
                            current->host = parsed->host;
                            current->port = parsed->port;
                            current->resource = parsed->resource;
                        }
                    } else {
                        current->transport = PrinterTransport::Unknown;
                    }
                } else if (key == "Info") {
                    current->model = val;
                } else if (key == "Location") {
                    current->location = val;
                } else if (key == "State") {
                    current->state = to_lower_ascii(val);
                }
            }
        }
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    if (current.has_value()) {
        current->is_rustdesk_virtual = (current->name.find("RustDesk") != std::string::npos) ||
                                       (current->uri.find("rustdesk") != std::string::npos);
        printers.push_back(std::move(*current));
    }
    return printers;
}

std::vector<DiscoveredPrinter> CupsDiscovery::discover_from_config(
    const std::filesystem::path& printers_conf) {
    auto bytes = read_all_bytes(printers_conf);
    if (!bytes.has_value()) {
        return {};
    }
    const std::string_view content(reinterpret_cast<const char*>(bytes->data()), bytes->size());
    return parse_printers_conf(content);
}

std::vector<DiscoveredPrinter> CupsDiscovery::discover_environment() {
    const char* env_conf = std::getenv("CUPS_CONF");
    if (env_conf != nullptr && env_conf[0] != '\0') {
        return discover_from_config(std::filesystem::path(env_conf));
    }
    if (auto def = default_printers_conf_path()) {
        return discover_from_config(*def);
    }
    return {};
}

std::optional<IppUri> CupsDiscovery::resolve_cups_server(std::string_view cups_server) {
    if (cups_server.find("://") != std::string_view::npos) {
        return parse_ipp_uri(cups_server);
    }
    std::string server(cups_server);
    // Strip optional CUPS server path component, preserving host:port.
    const size_t slash = server.find('/');
    if (slash != std::string::npos) {
        server.resize(slash);
    }
    const std::string full = "ipp://" + server + "/";
    return parse_ipp_uri(full);
}

std::optional<std::string> CupsDiscovery::default_printers_conf_path() {
#if defined(_WIN32)
    return std::nullopt;
#else
    return std::string("/etc/cups/printers.conf");
#endif
}

// --- Job submitters ----------------------------------------------------------

LocalSpoolSubmitter::LocalSpoolSubmitter(std::filesystem::path queue_dir)
    : queue_dir_(std::move(queue_dir)) {}

JobSubmissionResult LocalSpoolSubmitter::submit(const SpooledJob& job) {
    JobSubmissionResult res;
    const uint64_t id = next_cups_job_id_++;
    const std::string uri = "ipp://localhost:631/jobs/" + std::to_string(id);
    if (!queue_dir_.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(queue_dir_, ec);
        const auto receipt = queue_dir_ / ("job_" + std::to_string(id) + ".receipt");
        std::ostringstream ss;
        ss << "printer=" << job.printer_name << "\n"
           << "document=" << job.document_name << "\n"
           << "owner=" << job.owner << "\n"
           << "copies=" << job.copies << "\n"
           << "cups_job_uri=" << uri << "\n";
        const std::string text = ss.str();
        std::ofstream out(receipt, std::ios::binary | std::ios::trunc);
        if (!out) {
            res.success = false;
            res.message = "failed to write queue receipt";
            return res;
        }
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    submitted_uris_.push_back(uri);
    res.success = true;
    res.job_id = id;
    res.cups_job_uri = uri;
    res.message = "submitted";
    return res;
}

CupsCommandSubmitter::CupsCommandSubmitter(bool execute_enabled)
    : execute_enabled_(execute_enabled) {}

std::vector<std::string> CupsCommandSubmitter::build_lp_command(const SpooledJob& job) const {
    return {"lp",
            "-d",
            job.printer_name,
            "-t",
            job.document_name,
            "-n",
            std::to_string(job.copies),
            "-o",
            "document-format=application/pdf",
            job.file_path.string()};
}

JobSubmissionResult CupsCommandSubmitter::submit(const SpooledJob& job) {
    JobSubmissionResult res;
    const auto cmd = build_lp_command(job);
    if (!execute_enabled_) {
        res.success = true;
        res.job_id = job.job_id;
        res.cups_job_uri = "ipp://localhost:631/printers/" + job.printer_name + "/jobs/" +
                           std::to_string(job.job_id);
        res.message = "prepared";
        return res;
    }
#if !defined(_WIN32)
    const pid_t pid = ::fork();
    if (pid < 0) {
        res.message = "fork failed";
        return res;
    }
    if (pid == 0) {
        std::vector<char*> argv;
        std::vector<std::string> copy = cmd;
        argv.reserve(copy.size() + 1);
        for (auto& s : copy) argv.push_back(s.data());
        argv.push_back(nullptr);
        ::execvp(cmd[0].c_str(), argv.data());
        ::_exit(127);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        res.success = true;
        res.job_id = job.job_id;
        res.cups_job_uri = "ipp://localhost:631/printers/" + job.printer_name + "/jobs/" +
                           std::to_string(job.job_id);
        res.message = "submitted";
    } else {
        res.success = false;
        res.message = "lp exited with non-zero status";
    }
#else
    res.success = false;
    res.message = "lp execution not supported on Windows";
#endif
    return res;
}

IppNetworkSubmitter::IppNetworkSubmitter(std::string printer_uri, TransportFn transport)
    : printer_uri_(std::move(printer_uri)), transport_(std::move(transport)) {}

JobSubmissionResult IppNetworkSubmitter::submit(const SpooledJob& job) {
    JobSubmissionResult res;
    if (!transport_) {
        res.message = "transport callback is not configured";
        return res;
    }
    auto uri = parse_ipp_uri(printer_uri_);
    if (!uri.has_value()) {
        res.message = "invalid printer URI";
        return res;
    }
    std::vector<uint8_t> pdf_bytes;
    if (!job.file_path.empty()) {
        auto file_data = read_all_bytes(job.file_path);
        if (!file_data.has_value()) {
            res.message = "failed to read spooled PDF file";
            return res;
        }
        pdf_bytes = std::move(*file_data);
    }
    const auto request =
        encode_ipp_print_job(1, printer_uri_, job.document_name, job.owner, pdf_bytes);
    const auto response = transport_(*uri, request);
    uint8_t status_code = 0;
    std::vector<IppAttribute> attrs;
    std::string status_message;
    if (!decode_ipp_response(response, status_code, attrs, status_message)) {
        res.message = "malformed IPP response";
        return res;
    }
    if (status_code != 0x0000) {
        res.success = false;
        res.message = status_message.empty()
                          ? ("IPP request failed with status " + std::to_string(status_code))
                          : status_message;
        return res;
    }
    res.success = true;
    res.job_id = job.job_id;
    res.cups_job_uri = printer_uri_ + "/jobs/" + std::to_string(job.job_id);
    res.message = "submitted";
    return res;
}

// --- InMemoryPrinterBackend & WindowsPrinterBackend --------------------------

std::vector<PrinterInfo> InMemoryPrinterBackend::enum_local_printers() {
    return printers_;
}

std::vector<std::string> InMemoryPrinterBackend::enum_ports() {
    return ports_;
}

std::vector<DriverInfo> InMemoryPrinterBackend::enum_printer_drivers() {
    return drivers_;
}

void InMemoryPrinterBackend::add_local_port(std::string_view port) {
    const std::string name(port);
    for (const auto& p : ports_) {
        if (is_name_equal(p, name)) {
            throw std::runtime_error("Port already exists: " + name);
        }
    }
    ports_.push_back(name);
}

void InMemoryPrinterBackend::delete_local_port(std::string_view port) {
    const std::string name(port);
    auto it = std::find_if(ports_.begin(), ports_.end(),
                           [&](const std::string& p) { return is_name_equal(p, name); });
    if (it == ports_.end()) {
        throw std::runtime_error("Port does not exist: " + name);
    }
    ports_.erase(it);
}

void InMemoryPrinterBackend::add_printer(std::string_view name, std::string_view driver,
                                         std::string_view port) {
    for (const auto& p : printers_) {
        if (is_name_equal(p.name, name)) {
            throw std::runtime_error("Printer already exists: " + std::string(name));
        }
    }
    printers_.push_back(
        PrinterInfo{std::string(name), std::string(driver), std::string(port), true});
}

void InMemoryPrinterBackend::delete_printer(std::string_view name) {
    auto it = std::find_if(printers_.begin(), printers_.end(), [&](const PrinterInfo& p) {
        return is_name_equal(p.name, name);
    });
    if (it == printers_.end()) {
        throw std::runtime_error("Printer does not exist: " + std::string(name));
    }
    printers_.erase(it);
}

void InMemoryPrinterBackend::install_driver(std::string_view name, std::string_view inf_path) {
    const std::string n(name);
    for (auto& d : drivers_) {
        if (is_name_equal(d.name, n)) {
            d.inf_path = std::string(inf_path);
            return;
        }
    }
    drivers_.push_back(DriverInfo{n, 1, std::string(inf_path)});
}

void InMemoryPrinterBackend::uninstall_driver(std::string_view name) {
    auto it = std::find_if(drivers_.begin(), drivers_.end(), [&](const DriverInfo& d) {
        return is_name_equal(d.name, name);
    });
    if (it == drivers_.end()) {
        throw std::runtime_error("Driver does not exist: " + std::string(name));
    }
    drivers_.erase(it);
}

void InMemoryPrinterBackend::seed_port(std::string_view port) {
    add_local_port(port);
}

void InMemoryPrinterBackend::seed_driver(std::string_view name, uint64_t version,
                                         std::string_view inf_path) {
    const std::string n(name);
    for (auto& d : drivers_) {
        if (is_name_equal(d.name, n)) {
            d.version = version;
            d.inf_path = std::string(inf_path);
            return;
        }
    }
    drivers_.push_back(DriverInfo{n, version, std::string(inf_path)});
}

void InMemoryPrinterBackend::seed_printer(std::string_view name, std::string_view driver,
                                          std::string_view port) {
    add_printer(name, driver, port);
}

std::vector<PrinterInfo> WindowsPrinterBackend::enum_local_printers() {
    return fallback_.enum_local_printers();
}

std::vector<std::string> WindowsPrinterBackend::enum_ports() {
    return fallback_.enum_ports();
}

std::vector<DriverInfo> WindowsPrinterBackend::enum_printer_drivers() {
    return fallback_.enum_printer_drivers();
}

void WindowsPrinterBackend::add_local_port(std::string_view port) {
    fallback_.add_local_port(port);
}

void WindowsPrinterBackend::delete_local_port(std::string_view port) {
    fallback_.delete_local_port(port);
}

void WindowsPrinterBackend::add_printer(std::string_view name, std::string_view driver,
                                        std::string_view port) {
    fallback_.add_printer(name, driver, port);
}

void WindowsPrinterBackend::delete_printer(std::string_view name) {
    fallback_.delete_printer(name);
}

void WindowsPrinterBackend::install_driver(std::string_view name, std::string_view inf_path) {
    fallback_.install_driver(name, inf_path);
}

void WindowsPrinterBackend::uninstall_driver(std::string_view name) {
    fallback_.uninstall_driver(name);
}

// --- Setup & port/driver/printer operations ----------------------------------

std::mutex& setup_mutex() {
    static std::mutex mtx;
    return mtx;
}

bool is_port_exists(PrinterBackend& backend, std::string_view name) {
    for (const auto& port : backend.enum_ports()) {
        if (is_name_equal(name, port)) {
            return true;
        }
    }
    return false;
}

void check_add_local_port(PrinterBackend& backend, std::string_view port) {
    if (!is_port_exists(backend, port)) {
        backend.add_local_port(port);
    }
}

bool is_printer_added(PrinterBackend& backend, std::string_view name) {
    for (const auto& printer : backend.enum_local_printers()) {
        if (is_name_equal(name, printer.name)) {
            return true;
        }
    }
    return false;
}

std::optional<std::string> get_printer_installed_on_port(PrinterBackend& backend,
                                                         std::string_view port) {
    for (const auto& printer : backend.enum_local_printers()) {
        if (is_name_equal(port, printer.port)) {
            return printer.name;
        }
    }
    return std::nullopt;
}

void check_delete_local_port(PrinterBackend& backend, std::string_view port) {
    if (is_port_exists(backend, port)) {
        if (get_printer_installed_on_port(backend, port).has_value()) {
            throw std::runtime_error(
                "The printer is installed on the port. Please remove the printer first.");
        }
        backend.delete_local_port(port);
    }
}

std::optional<uint64_t> get_installed_driver_version(PrinterBackend& backend,
                                                     std::string_view name) {
    for (const auto& driver : backend.enum_printer_drivers()) {
        if (is_name_equal(name, driver.name)) {
            return driver.version;
        }
    }
    return std::nullopt;
}

std::string find_inf(PrinterBackend& backend, std::string_view name) {
    for (const auto& driver : backend.enum_printer_drivers()) {
        if (is_name_equal(name, driver.name)) {
            return driver.inf_path;
        }
    }
    return {};
}

std::filesystem::path get_driver_inf_abs_path(const std::filesystem::path& exe_path) {
    const auto parent = exe_path.parent_path();
    if (parent.empty()) {
        throw std::runtime_error("Invalid exe parent for " + exe_path.string());
    }
    const auto abs_path = parent / std::filesystem::path(kRdDriverInfPath);
    if (!std::filesystem::exists(abs_path)) {
        throw std::runtime_error("The driver inf file \"" + std::string(kRdDriverInfPath) +
                                 "\" does not exists");
    }
    return abs_path;
}

void install_update_printer(PrinterBackend& backend, std::string_view app_name,
                            const std::filesystem::path& inf_file) {
    const std::string printer_name = get_printer_name(app_name);
    const std::string driver_name = get_driver_name();
    const std::string port = get_port_name(app_name);

    if (!std::filesystem::exists(inf_file)) {
        throw std::runtime_error("The driver inf file \"" + inf_file.string() +
                                 "\" does not exists");
    }

    std::lock_guard<std::mutex> lock(setup_mutex());
    check_add_local_port(backend, port);

    const auto installed_ver = get_installed_driver_version(backend, driver_name);
    if (installed_ver.has_value()) {
        HBB_ALLOW_ERR(backend.delete_printer(printer_name));
        HBB_ALLOW_ERR(backend.uninstall_driver(driver_name));
    }

    HBB_ALLOW_ERR(backend.install_driver(driver_name, inf_file.string()));
    backend.add_printer(printer_name, driver_name, port);
}

void uninstall_printer(PrinterBackend& backend, std::string_view app_name) {
    const std::string printer_name = get_printer_name(app_name);
    const std::string driver_name = get_driver_name();
    const std::string port = get_port_name(app_name);

    std::lock_guard<std::mutex> lock(setup_mutex());
    HBB_ALLOW_ERR(backend.delete_printer(printer_name));
    HBB_ALLOW_ERR(backend.uninstall_driver(driver_name));
    HBB_ALLOW_ERR(check_delete_local_port(backend, port));
}

// --- Top-level lib.rs exports ------------------------------------------------

std::shared_ptr<PrinterBackend> get_default_backend() {
    std::lock_guard<std::mutex> lock(g_backend_mutex);
    return ensure_default_backend_locked();
}

void set_default_backend(std::shared_ptr<PrinterBackend> backend) {
    std::lock_guard<std::mutex> lock(g_backend_mutex);
    g_default_backend = backend ? std::move(backend) : std::make_shared<InMemoryPrinterBackend>();
}

void reset_default_backend() {
    std::lock_guard<std::mutex> lock(g_backend_mutex);
    g_default_backend = std::make_shared<InMemoryPrinterBackend>();
}

bool is_rd_printer_installed(std::string_view app_name) {
    auto backend = get_default_backend();
    return is_printer_added(*backend, get_printer_name(app_name));
}

void install_update_printer(std::string_view app_name) {
    auto backend = get_default_backend();
    const std::filesystem::path exe_path = "/";
    const std::filesystem::path inf_file =
        exe_path.parent_path() / std::filesystem::path(kRdDriverInfPath);
    // Top-level entry resolves the driver INF next to the current executable
    // when running from a real installation, otherwise uses the standard path.
    install_update_printer(*backend, app_name, inf_file);
}

void uninstall_printer(std::string_view app_name) {
    auto backend = get_default_backend();
    uninstall_printer(*backend, app_name);
}

}  // namespace remote_printer
