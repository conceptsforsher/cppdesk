// SPDX-License-Identifier: AGPL-3.0-only
// clipboard.cpp — C++20 implementation of modern libs/clipboard (rustdesk@8cf2266, v1.5.5)
// with MS-RDPECLIP FILEDESCRIPTORW PDU codec, ClipFilesServer with retired-list ring
// buffer and tamper checks, per-conn channel router, ContextSend, and X11 CLIPBOARD backend.
#include <clipboard/clipboard.hpp>

#include <base/fs.hpp>
#include <hbb_common/json.hpp>

#include <openssl/rand.h>

#if defined(__linux__)
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <sys/stat.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <fstream>
#include <functional>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <sstream>
#include <thread>

namespace clipboard {

namespace {

void put_u16_le(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

void put_u32_le(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

void put_u64_le(std::vector<uint8_t>& out, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
    }
}

uint16_t get_u16_le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t get_u32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t get_u64_le(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<uint64_t>(p[i]) << (i * 8);
    }
    return v;
}

// UTF-8 -> UTF-16LE code units (proper BMP + surrogate pairs).
std::vector<uint16_t> utf8_to_utf16(const std::string& s) {
    std::vector<uint16_t> out;
    size_t i = 0;
    while (i < s.size()) {
        uint32_t cp = 0;
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            cp = c;
            i += 1;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
            cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
            cp = ((c & 0x0F) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(s[i + 2]) & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
            cp = ((c & 0x07) << 18) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
                 ((static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(s[i + 3]) & 0x3F);
            i += 4;
        } else {
            throw CliprdrError(CliprdrErrorKind::ConversionFailure, "invalid UTF-8 sequence");
        }
        if (cp <= 0xFFFF) {
            out.push_back(static_cast<uint16_t>(cp));
        } else {
            cp -= 0x10000;
            out.push_back(static_cast<uint16_t>(0xD800 | (cp >> 10)));
            out.push_back(static_cast<uint16_t>(0xDC00 | (cp & 0x3FF)));
        }
    }
    return out;
}

std::string utf16le_to_utf8(const uint8_t* data, size_t byte_len) {
    if ((byte_len & 1u) != 0) {
        throw CliprdrError(CliprdrErrorKind::ConversionFailure, "odd UTF-16LE byte count");
    }
    std::string out;
    const size_t n = byte_len / 2;
    for (size_t i = 0; i < n; ++i) {
        uint32_t cp = get_u16_le(data + i * 2);
        if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (i + 1 >= n) {
                throw CliprdrError(CliprdrErrorKind::ConversionFailure, "unpaired UTF-16 high surrogate");
            }
            const uint32_t lo = get_u16_le(data + (i + 1) * 2);
            if (lo < 0xDC00 || lo > 0xDFFF) {
                throw CliprdrError(CliprdrErrorKind::ConversionFailure, "invalid UTF-16 low surrogate");
            }
            cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
            ++i;
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            throw CliprdrError(CliprdrErrorKind::ConversionFailure, "unpaired UTF-16 low surrogate");
        }
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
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

std::string percent_encode_path(const std::string& p) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(p.size() + 8);
    for (unsigned char c : p) {
        if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

std::string percent_decode_path(const std::string& s) {
    auto hex_v = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            const int hi = hex_v(s[i + 1]);
            const int lo = hex_v(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

}  // namespace

// --- URI-list & GNOME copied-files helpers -----------------------------------

std::vector<std::string> parse_uri_list(const std::string& raw) {
    std::vector<std::string> out;
    std::istringstream iss(raw);
    std::string line;
    while (std::getline(iss, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("file://", 0) == 0) {
            std::string rest = line.substr(7);
            // Strip optional localhost authority.
            if (rest.rfind("localhost/", 0) == 0) rest = rest.substr(9);
            out.push_back(percent_decode_path(rest));
        }
    }
    return out;
}

std::string format_uri_list(const std::vector<std::string>& paths) {
    std::ostringstream oss;
    for (const auto& p : paths) {
        oss << "file://" << percent_encode_path(p) << "\r\n";
    }
    return oss.str();
}

std::string format_gnome_copied_files(const std::vector<std::string>& paths, bool cut) {
    std::ostringstream oss;
    oss << (cut ? "cut" : "copy");
    for (const auto& p : paths) {
        oss << "\nfile://" << percent_encode_path(p);
    }
    return oss.str();
}

std::pair<bool, std::vector<std::string>> parse_gnome_copied_files(const std::string& raw) {
    std::istringstream iss(raw);
    std::string first;
    if (!std::getline(iss, first)) return {false, {}};
    while (!first.empty() && (first.back() == '\r' || first.back() == '\n')) first.pop_back();
    const bool is_cut = (first == "cut");
    std::string rest;
    std::string line;
    while (std::getline(iss, line)) {
        rest += line;
        rest.push_back('\n');
    }
    return {is_cut, parse_uri_list(rest)};
}

// --- ClipboardFile methods & JSON serde --------------------------------------

bool ClipboardFile::is_stopping_allowed() const {
    return std::holds_alternative<ClipboardFileMonitorReady>(payload) ||
           std::holds_alternative<ClipboardFileFormatList>(payload) ||
           std::holds_alternative<ClipboardFileFormatDataRequest>(payload);
}

bool ClipboardFile::is_beginning_message() const {
    return std::holds_alternative<ClipboardFileMonitorReady>(payload) ||
           std::holds_alternative<ClipboardFileFormatList>(payload);
}

std::string ClipboardFile::to_json() const {
    using namespace hbb_common::json;
    if (const auto* n = std::get_if<ClipboardFileNotifyCallback>(&payload)) {
        return dump(Object{{"t", "NotifyCallback"},
                           {"c", Object{{"type", n->type}, {"title", n->title}, {"text", n->text}}}});
    }
    if (std::holds_alternative<ClipboardFileMonitorReady>(payload)) {
        return dump(Object{{"t", "MonitorReady"}});
    }
    if (const auto* fl = std::get_if<ClipboardFileFormatList>(&payload)) {
        Array arr;
        for (const auto& [id, name] : fl->format_list) {
            arr.emplace_back(Array{Value(static_cast<int64_t>(id)), Value(name)});
        }
        return dump(Object{{"t", "FormatList"}, {"c", Object{{"format_list", std::move(arr)}}}});
    }
    if (const auto* flr = std::get_if<ClipboardFileFormatListResponse>(&payload)) {
        return dump(Object{{"t", "FormatListResponse"},
                           {"c", Object{{"msg_flags", static_cast<int64_t>(flr->msg_flags)}}}});
    }
    if (const auto* fdr = std::get_if<ClipboardFileFormatDataRequest>(&payload)) {
        return dump(Object{
            {"t", "FormatDataRequest"},
            {"c", Object{{"requested_format_id", static_cast<int64_t>(fdr->requested_format_id)}}}});
    }
    if (const auto* fdresp = std::get_if<ClipboardFileFormatDataResponse>(&payload)) {
        Array bytes;
        bytes.reserve(fdresp->format_data.size());
        for (uint8_t b : fdresp->format_data) bytes.emplace_back(static_cast<int64_t>(b));
        return dump(Object{{"t", "FormatDataResponse"},
                           {"c", Object{{"msg_flags", static_cast<int64_t>(fdresp->msg_flags)},
                                        {"format_data", std::move(bytes)}}}});
    }
    if (const auto* fcr = std::get_if<ClipboardFileContentsRequest>(&payload)) {
        return dump(Object{
            {"t", "FileContentsRequest"},
            {"c", Object{{"stream_id", static_cast<int64_t>(fcr->stream_id)},
                         {"list_index", static_cast<int64_t>(fcr->list_index)},
                         {"dw_flags", static_cast<int64_t>(fcr->dw_flags)},
                         {"n_position_low", static_cast<int64_t>(fcr->n_position_low)},
                         {"n_position_high", static_cast<int64_t>(fcr->n_position_high)},
                         {"cb_requested", static_cast<int64_t>(fcr->cb_requested)},
                         {"have_clip_data_id", fcr->have_clip_data_id},
                         {"clip_data_id", static_cast<int64_t>(fcr->clip_data_id)}}}});
    }
    if (const auto* fcresp = std::get_if<ClipboardFileContentsResponse>(&payload)) {
        Array bytes;
        bytes.reserve(fcresp->requested_data.size());
        for (uint8_t b : fcresp->requested_data) bytes.emplace_back(static_cast<int64_t>(b));
        return dump(Object{{"t", "FileContentsResponse"},
                           {"c", Object{{"msg_flags", static_cast<int64_t>(fcresp->msg_flags)},
                                        {"stream_id", static_cast<int64_t>(fcresp->stream_id)},
                                        {"requested_data", std::move(bytes)}}}});
    }
    if (std::holds_alternative<ClipboardFileTryEmpty>(payload)) {
        return dump(Object{{"t", "TryEmpty"}});
    }
    const auto& files = std::get<ClipboardFileFiles>(payload);
    Array arr;
    for (const auto& [path, sz] : files.files) {
        arr.emplace_back(Array{Value(path), Value(static_cast<uint64_t>(sz))});
    }
    return dump(Object{{"t", "Files"}, {"c", Object{{"files", std::move(arr)}}}});
}

ClipboardFile ClipboardFile::from_json(const std::string& raw) {
    using namespace hbb_common::json;
    const auto val = parse(raw);
    const auto* obj = val.as_object();
    if (!obj) throw CliprdrError(CliprdrErrorKind::ConversionFailure, "expected JSON object");
    auto find_f = [](const Object& o, const std::string& k) -> const Value* {
        for (const auto& m : o) {
            if (m.key == k) return &m.value;
        }
        return nullptr;
    };
    const auto* tv = find_f(*obj, "t");
    if (!tv || !tv->as_string()) {
        throw CliprdrError(CliprdrErrorKind::ConversionFailure, "missing tag 't'");
    }
    const std::string tag = *tv->as_string();
    const Object* c = find_f(*obj, "c") ? find_f(*obj, "c")->as_object() : nullptr;

    auto i32_f = [&](const std::string& k) -> int32_t {
        if (c) {
            if (const auto* v = find_f(*c, k)) {
                if (const auto* n = v->as_int()) return static_cast<int32_t>(*n);
            }
        }
        return 0;
    };
    auto str_f = [&](const std::string& k) -> std::string {
        if (c) {
            if (const auto* v = find_f(*c, k)) {
                if (const auto* s = v->as_string()) return *s;
            }
        }
        return {};
    };
    auto bytes_f = [&](const std::string& k) -> std::vector<uint8_t> {
        std::vector<uint8_t> out;
        if (c) {
            if (const auto* v = find_f(*c, k)) {
                if (const auto* arr = v->as_array()) {
                    out.reserve(arr->size());
                    for (const auto& el : *arr) {
                        if (const auto* n = el.as_int()) out.push_back(static_cast<uint8_t>(*n));
                    }
                }
            }
        }
        return out;
    };

    if (tag == "MonitorReady") return ClipboardFile{ClipboardFileMonitorReady{}};
    if (tag == "TryEmpty") return ClipboardFile{ClipboardFileTryEmpty{}};
    if (tag == "NotifyCallback") {
        return ClipboardFile{ClipboardFileNotifyCallback{str_f("type"), str_f("title"), str_f("text")}};
    }
    if (tag == "FormatListResponse") {
        return ClipboardFile{ClipboardFileFormatListResponse{i32_f("msg_flags")}};
    }
    if (tag == "FormatDataRequest") {
        return ClipboardFile{ClipboardFileFormatDataRequest{i32_f("requested_format_id")}};
    }
    if (tag == "FormatDataResponse") {
        return ClipboardFile{
            ClipboardFileFormatDataResponse{i32_f("msg_flags"), bytes_f("format_data")}};
    }
    if (tag == "FileContentsRequest") {
        ClipboardFileContentsRequest r;
        r.stream_id = i32_f("stream_id");
        r.list_index = i32_f("list_index");
        r.dw_flags = i32_f("dw_flags");
        r.n_position_low = i32_f("n_position_low");
        r.n_position_high = i32_f("n_position_high");
        r.cb_requested = i32_f("cb_requested");
        if (c) {
            if (const auto* v = find_f(*c, "have_clip_data_id")) {
                if (const auto* b = v->as_bool()) r.have_clip_data_id = *b;
            }
        }
        r.clip_data_id = i32_f("clip_data_id");
        return ClipboardFile{r};
    }
    if (tag == "FileContentsResponse") {
        return ClipboardFile{ClipboardFileContentsResponse{i32_f("msg_flags"), i32_f("stream_id"),
                                                           bytes_f("requested_data")}};
    }
    if (tag == "FormatList") {
        ClipboardFileFormatList fl;
        if (c) {
            if (const auto* v = find_f(*c, "format_list")) {
                if (const auto* arr = v->as_array()) {
                    for (const auto& pair_v : *arr) {
                        if (const auto* pa = pair_v.as_array(); pa && pa->size() == 2) {
                            if (pa->at(0).as_int() && pa->at(1).as_string()) {
                                fl.format_list.emplace_back(
                                    static_cast<int32_t>(*pa->at(0).as_int()),
                                    *pa->at(1).as_string());
                            }
                        }
                    }
                }
            }
        }
        return ClipboardFile{std::move(fl)};
    }
    if (tag == "Files") {
        ClipboardFileFiles ff;
        if (c) {
            if (const auto* v = find_f(*c, "files")) {
                if (const auto* arr = v->as_array()) {
                    for (const auto& pair_v : *arr) {
                        if (const auto* pa = pair_v.as_array(); pa && pa->size() == 2) {
                            if (pa->at(0).as_string() && pa->at(1).as_uint()) {
                                ff.files.emplace_back(*pa->at(0).as_string(), *pa->at(1).as_uint());
                            }
                        }
                    }
                }
            }
        }
        return ClipboardFile{std::move(ff)};
    }
    throw CliprdrError(CliprdrErrorKind::ConversionFailure, "unknown ClipboardFile tag: " + tag);
}

// --- MS-RDPECLIP FileDescriptor PDU & Validation -----------------------------

int32_t file_list_id(const uint8_t* data, size_t len) {
    uint32_t id = 0x811c9dc5u;
    for (size_t i = 0; i < len; ++i) {
        id = (id ^ static_cast<uint32_t>(data[i])) * 0x01000193u;
    }
    return static_cast<int32_t>(id);
}

int32_t file_list_id(const std::vector<uint8_t>& pdu) {
    return file_list_id(pdu.data(), pdu.size());
}

void validate_file_name(const std::string& name) {
    if (name.empty()) {
        throw CliprdrError(CliprdrErrorKind::InvalidRequest, "empty clipboard file name");
    }
    if (name.size() >= 3 && std::isalpha(static_cast<unsigned char>(name[0])) && name[1] == ':' &&
        (name[2] == '/' || name[2] == '\\')) {
        throw CliprdrError(CliprdrErrorKind::InvalidRequest,
                           "clipboard file name is not a normalized relative path");
    }
    std::string normalized = name;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    size_t start = 0;
    while (start <= normalized.size()) {
        const size_t slash = normalized.find('/', start);
        const std::string comp = (slash == std::string::npos)
                                     ? normalized.substr(start)
                                     : normalized.substr(start, slash - start);
        if (comp.empty() || comp == "." || comp == "..") {
            throw CliprdrError(CliprdrErrorKind::InvalidRequest,
                               "clipboard file name contains invalid path component");
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    try {
        base::fs::validate_file_name_no_traversal(normalized);
    } catch (const std::exception& e) {
        throw CliprdrError(CliprdrErrorKind::InvalidRequest, e.what());
    }
}

std::vector<uint8_t> encode_file_descriptor(const std::filesystem::path& relative_root,
                                            const std::filesystem::path& abs_path) {
    std::error_code ec;
    const auto rel = std::filesystem::relative(abs_path, relative_root, ec);
    if (ec || rel.empty() || rel.is_absolute()) {
        throw CliprdrError(CliprdrErrorKind::InvalidRequest,
                           "clipboard file path is outside its relative root");
    }
    std::string desc_name = rel.generic_string();
    validate_file_name(desc_name);
    // Windows wire convention uses '\' separator inside FILEDESCRIPTORW, Unix normalizes on parse.
    const auto u16 = utf8_to_utf16(desc_name);
    if (u16.size() >= kFileNameCodeUnits) {
        throw CliprdrError(CliprdrErrorKind::InvalidRequest,
                           "clipboard file name exceeds 259 UTF-16 code units");
    }

    const auto status = std::filesystem::status(abs_path, ec);
    if (ec || !std::filesystem::exists(status)) {
        throw CliprdrError(CliprdrErrorKind::FileError,
                           "failed to stat clipboard file: " + abs_path.string());
    }
    const bool is_dir = std::filesystem::is_directory(status);
    const uint64_t fsize = is_dir ? 0 : std::filesystem::file_size(abs_path, ec);
    const auto perms = status.permissions();
    const bool read_only = (perms & std::filesystem::perms::owner_write) ==
                           std::filesystem::perms::none;
    const bool hidden = !abs_path.filename().string().empty() &&
                        abs_path.filename().string().front() == '.';
    const bool normal = !(is_dir || read_only || hidden);

    uint32_t attrs = 0;
    if (read_only) attrs |= 0x01;
    if (hidden) attrs |= 0x02;
    if (is_dir) attrs |= 0x10;
    if (normal) attrs |= 0x80;

    uint32_t unix_mode = 0644;
#if defined(__linux__)
    struct stat st{};
    if (::stat(abs_path.c_str(), &st) == 0) {
        unix_mode = static_cast<uint32_t>(st.st_mode);
    }
#endif

    uint64_t win32_time = kLdapEpochDelta;
    const auto ft = std::filesystem::last_write_time(abs_path, ec);
    if (!ec) {
        const auto sctp = std::chrono::time_point_cast<std::chrono::nanoseconds>(
            ft - std::filesystem::file_time_type::clock::now() + std::chrono::system_clock::now());
        const auto ns = sctp.time_since_epoch().count();
        if (ns > 0) win32_time = static_cast<uint64_t>(ns / 100) + kLdapEpochDelta;
    }

    const uint32_t flags = kFlagsFdSize | kFlagsFdLastWrite | kFlagsFdAttributes |
                           kFlagsFdProgressUi | kFlagsFdUnixMode;

    std::vector<uint8_t> buf;
    buf.reserve(kFileDescriptorSize);
    put_u32_le(buf, flags);
    buf.insert(buf.end(), 32, 0);  // clsid + sizel + pointl reserved
    put_u32_le(buf, attrs);
    buf.insert(buf.end(), 12, 0);  // reserved
    put_u32_le(buf, unix_mode);
    put_u64_le(buf, win32_time);
    put_u32_le(buf, static_cast<uint32_t>(fsize >> 32));
    put_u32_le(buf, static_cast<uint32_t>(fsize & 0xFFFFFFFFu));

    for (uint16_t cu : u16) put_u16_le(buf, cu);
    put_u16_le(buf, 0);  // NUL terminator
    while (buf.size() < kFileDescriptorSize) buf.push_back(0);
    return buf;
}

std::vector<uint8_t> build_file_list_pdu(const std::vector<std::filesystem::path>& top_paths,
                                         std::vector<std::filesystem::path>& out_expanded_paths) {
    out_expanded_paths.clear();
    std::vector<std::pair<std::filesystem::path, std::filesystem::path>> root_and_path;

    for (const auto& top : top_paths) {
        std::error_code ec;
        if (!std::filesystem::exists(top, ec)) continue;
        const auto root = top.has_parent_path() ? top.parent_path() : std::filesystem::path("/");
        root_and_path.emplace_back(root, top);
        if (std::filesystem::is_directory(top, ec)) {
            for (const auto& ent : std::filesystem::recursive_directory_iterator(
                     top, std::filesystem::directory_options::skip_permission_denied, ec)) {
                root_and_path.emplace_back(root, ent.path());
            }
        }
    }

    std::vector<uint8_t> pdu;
    pdu.reserve(4 + root_and_path.size() * kFileDescriptorSize);
    put_u32_le(pdu, static_cast<uint32_t>(root_and_path.size()));
    for (const auto& [root, p] : root_and_path) {
        const auto desc = encode_file_descriptor(root, p);
        pdu.insert(pdu.end(), desc.begin(), desc.end());
        out_expanded_paths.push_back(p);
    }
    // Stamp random 16-byte nonce in first descriptor's clsid slot [8..24) so distinct
    // copies of identical metadata always produce distinct file_list_id() values.
    if (pdu.size() >= 24) {
        RAND_bytes(pdu.data() + 8, 16);
    }
    return pdu;
}

std::vector<FileDescription> parse_file_list_pdu(const std::vector<uint8_t>& pdu, int32_t conn_id) {
    if (pdu.size() < 4) {
        throw CliprdrError(CliprdrErrorKind::InvalidRequest, "truncated file list PDU");
    }
    const uint32_t count = get_u32_le(pdu.data());
    if (4ULL + static_cast<uint64_t>(count) * kFileDescriptorSize > pdu.size()) {
        throw CliprdrError(CliprdrErrorKind::InvalidRequest, "file list PDU size mismatch");
    }
    const int32_t cid = file_list_id(pdu);
    std::vector<FileDescription> out;
    out.reserve(count);

    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* p = pdu.data() + 4 + static_cast<size_t>(i) * kFileDescriptorSize;
        const uint32_t flags = get_u32_le(p + 0);
        const uint32_t attrs = get_u32_le(p + 36);
        const uint16_t raw_perm = static_cast<uint16_t>(get_u32_le(p + 52) & 0xFFFFu);
        const uint64_t win32_time = get_u64_le(p + 56);
        const uint32_t size_hi = get_u32_le(p + 64);
        const uint32_t size_lo = get_u32_le(p + 68);
        const uint8_t* name_field = p + 72;

        if ((flags & kFlagsFdAttributes) == 0) {
            throw CliprdrError(CliprdrErrorKind::InvalidRequest,
                               "file description must have valid attributes");
        }

        size_t nul_pos = kFileNameFieldSize;
        for (size_t off = 0; off < kFileNameFieldSize; off += 2) {
            if (name_field[off] == 0 && name_field[off + 1] == 0) {
                nul_pos = off;
                break;
            }
        }
        if (nul_pos == kFileNameFieldSize) {
            throw CliprdrError(CliprdrErrorKind::InvalidRequest,
                               "clipboard file name is not null-terminated");
        }

        std::string name_utf8 = utf16le_to_utf8(name_field, nul_pos);
        std::replace(name_utf8.begin(), name_utf8.end(), '\\', '/');
        validate_file_name(name_utf8);

        const bool from_unix = (flags & kFlagsFdUnixMode) != 0;
        const bool is_dir = (attrs & 0x10) != 0;
        const bool normal = (attrs == 0x80);
        const bool hidden = (attrs & 0x02) != 0;
        const bool readonly = (attrs & 0x01) != 0;

        uint16_t perm = kPermRw;
        if (from_unix) {
            perm = static_cast<uint16_t>(raw_perm & 07777);
        } else if (normal || is_dir) {
            perm = kPermRwx;
        } else if (readonly) {
            perm = kPermRead;
        } else if (hidden) {
            perm = kPermSelfRo;
        }

        FileDescription fd;
        fd.conn_id = conn_id;
        fd.name = std::filesystem::path(name_utf8);
        fd.kind = is_dir ? FileType::Directory : FileType::File;
        fd.size = (static_cast<uint64_t>(size_hi) << 32) | size_lo;
        fd.perm = perm;
        fd.clip_data_id = cid;
        if (win32_time >= kLdapEpochDelta) {
            const uint64_t ns = (win32_time - kLdapEpochDelta) * 100ULL;
            fd.last_modified =
                std::chrono::system_clock::time_point(std::chrono::duration_cast<
                                                      std::chrono::system_clock::duration>(
                    std::chrono::nanoseconds(ns)));
        }
        out.push_back(std::move(fd));
    }
    return out;
}

// --- ClipFilesServer ---------------------------------------------------------

std::vector<ClipFilesServer::FileSig> ClipFilesServer::compute_sigs(
    const std::vector<std::string>& paths) {
    std::vector<FileSig> sigs;
    sigs.reserve(paths.size());
    for (const auto& s : paths) {
        FileSig sig;
        std::error_code ec;
        const auto st = std::filesystem::status(s, ec);
        if (!ec && std::filesystem::exists(st)) {
            sig.valid = true;
            sig.is_dir = std::filesystem::is_directory(st);
            sig.size = sig.is_dir ? 0 : std::filesystem::file_size(s, ec);
            sig.mtime = std::filesystem::last_write_time(s, ec);
        }
        sigs.push_back(sig);
    }
    return sigs;
}

void ClipFilesServer::sync_files(const std::vector<std::string>& top_paths) {
    const auto sigs = compute_sigs(top_paths);
    const bool has_dir = std::any_of(sigs.begin(), sigs.end(),
                                     [](const FileSig& s) { return s.is_dir; });
    if (!has_dir && active_.top_paths == top_paths && active_.sigs == sigs &&
        !active_.pdu.empty()) {
        return;  // Unchanged top-level file selection
    }

    if (!active_.served_to.empty() && !active_.pdu.empty()) {
        retired_.push_back(std::move(active_));
        if (retired_.size() > kMaxRetiredClipFiles) {
            retired_.erase(retired_.begin());
        }
    }
    active_ = ClipList{};

    std::vector<std::filesystem::path> tops;
    tops.reserve(top_paths.size());
    for (const auto& s : top_paths) tops.emplace_back(s);

    std::vector<std::filesystem::path> expanded;
    active_.pdu = build_file_list_pdu(tops, expanded);
    active_.id = file_list_id(active_.pdu);
    active_.top_paths = top_paths;
    active_.sigs = sigs;

    const auto parsed = parse_file_list_pdu(active_.pdu, 0);
    active_.entries.reserve(expanded.size());
    for (size_t i = 0; i < expanded.size(); ++i) {
        Entry e;
        e.abs_path = expanded[i];
        e.descriptor_name = (i < parsed.size()) ? parsed[i].name.generic_string() : "";
        std::error_code ec;
        e.is_dir = std::filesystem::is_directory(e.abs_path, ec);
        e.size = e.is_dir ? 0 : std::filesystem::file_size(e.abs_path, ec);
        e.mtime = std::filesystem::last_write_time(e.abs_path, ec);
        if (!e.is_dir && active_.first_file_index == SIZE_MAX) {
            active_.first_file_index = i;
        }
        active_.entries.push_back(std::move(e));
    }
}

std::pair<int32_t, std::vector<uint8_t>> ClipFilesServer::get_file_list_pdu(int32_t conn_id) {
    if (std::find(active_.served_to.begin(), active_.served_to.end(), conn_id) ==
        active_.served_to.end()) {
        active_.served_to.push_back(conn_id);
    }
    return {active_.id, active_.pdu};
}

ClipFilesServer::ClipList* ClipFilesServer::find_list_for_request(
    const ClipboardFileContentsRequest& req, bool& is_retired) {
    is_retired = false;
    if (!req.have_clip_data_id || req.clip_data_id == active_.id) {
        return &active_;
    }
    for (auto it = retired_.rbegin(); it != retired_.rend(); ++it) {
        if (it->id == req.clip_data_id) {
            is_retired = true;
            return &(*it);
        }
    }
    return nullptr;
}

ClipboardFile ClipFilesServer::serve_file_contents(int32_t conn_id,
                                                   const ClipboardFileContentsRequest& req,
                                                   std::optional<ClipboardFile>* out_audit_files) {
    (void)conn_id;
    bool is_retired = false;
    ClipList* list = find_list_for_request(req, is_retired);
    if (!list) {
        throw CliprdrError(CliprdrErrorKind::InvalidRequest,
                           "clip_data_id not found in active or retired lists");
    }
    if (req.list_index < 0 || static_cast<size_t>(req.list_index) >= list->entries.size()) {
        throw CliprdrError(CliprdrErrorKind::InvalidRequest, "invalid file index");
    }
    const Entry& ent = list->entries[static_cast<size_t>(req.list_index)];

    if ((static_cast<uint32_t>(req.dw_flags) & kFileContentsFlagSize) != 0) {
        std::vector<uint8_t> sz_bytes;
        put_u64_le(sz_bytes, ent.size);
        return ClipboardFile{
            ClipboardFileContentsResponse{kCbResponseOk, req.stream_id, std::move(sz_bytes)}};
    }

    if ((static_cast<uint32_t>(req.dw_flags) & kFileContentsFlagRange) != 0) {
        if (ent.is_dir) {
            throw CliprdrError(CliprdrErrorKind::InvalidRequest,
                               "cannot read range from directory entry");
        }
        const uint64_t offset =
            (static_cast<uint64_t>(static_cast<uint32_t>(req.n_position_high)) << 32) |
            static_cast<uint32_t>(req.n_position_low);
        const uint64_t length = static_cast<uint32_t>(req.cb_requested);
        if (length > kMaxRangeRead) {
            throw CliprdrError(CliprdrErrorKind::InvalidRequest,
                               "requested range exceeds MAX_RANGE_READ (16 MiB)");
        }
        if (is_retired) {
            std::error_code ec;
            const uint64_t cur_sz = std::filesystem::file_size(ent.abs_path, ec);
            const auto cur_mt = std::filesystem::last_write_time(ent.abs_path, ec);
            if (ec || cur_sz != ent.size || cur_mt != ent.mtime) {
                throw CliprdrError(CliprdrErrorKind::InvalidRequest,
                                   "file " + ent.descriptor_name +
                                       " changed since its list was sent");
            }
        }
        if (out_audit_files && static_cast<size_t>(req.list_index) == list->first_file_index &&
            offset == 0) {
            ClipboardFileFiles audit;
            for (const auto& e : list->entries) {
                if (!e.is_dir) audit.files.emplace_back(e.abs_path.string(), e.size);
            }
            if (!audit.files.empty()) {
                *out_audit_files = ClipboardFile{std::move(audit)};
            }
        }

        std::ifstream in(ent.abs_path, std::ios::binary);
        if (!in) {
            throw CliprdrError(CliprdrErrorKind::FileError,
                               "cannot open file: " + ent.abs_path.string());
        }
        in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        const uint64_t to_read = (offset >= ent.size) ? 0 : std::min(length, ent.size - offset);
        std::vector<uint8_t> buf(static_cast<size_t>(to_read));
        if (to_read > 0) {
            in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(to_read));
            buf.resize(static_cast<size_t>(in.gcount()));
        }
        return ClipboardFile{
            ClipboardFileContentsResponse{kCbResponseOk, req.stream_id, std::move(buf)}};
    }

    throw CliprdrError(CliprdrErrorKind::InvalidRequest, "unsupported FileContentsRequest dw_flags");
}

void ClipFilesServer::clear() {
    active_ = ClipList{};
    retired_.clear();
}

size_t ClipFilesServer::retired_count() const {
    return retired_.size();
}

int32_t ClipFilesServer::current_list_id() const {
    return active_.id;
}

// --- UnixCliprdrServiceContext -----------------------------------------------

void UnixCliprdrServiceContext::set_local_files(const std::vector<std::string>& paths) {
    server_.sync_files(paths);
}

void UnixCliprdrServiceContext::set_is_stopped() {
    stopped_ = true;
}

bool UnixCliprdrServiceContext::empty_clipboard(int32_t /*conn_id*/) {
    remote_files_.clear();
    server_.clear();
    return true;
}

void UnixCliprdrServiceContext::server_clip_file(int32_t conn_id, const ClipboardFile& msg) {
    if (std::holds_alternative<ClipboardFileMonitorReady>(msg.payload)) {
        stopped_ = false;
        send_data(conn_id, ClipboardFile{ClipboardFileFormatList{{{0xC000, "FileGroupDescriptorW"}}}});
    } else if (std::holds_alternative<ClipboardFileFormatList>(msg.payload)) {
        send_data(conn_id, ClipboardFile{ClipboardFileFormatListResponse{kCbResponseOk}});
    } else if (std::holds_alternative<ClipboardFileFormatDataRequest>(msg.payload)) {
        auto [cid, pdu] = server_.get_file_list_pdu(conn_id);
        (void)cid;
        send_data(conn_id,
                  ClipboardFile{ClipboardFileFormatDataResponse{kCbResponseOk, std::move(pdu)}});
    } else if (const auto* fdr = std::get_if<ClipboardFileFormatDataResponse>(&msg.payload)) {
        if (fdr->msg_flags == kCbResponseOk && !fdr->format_data.empty()) {
            remote_files_ = parse_file_list_pdu(fdr->format_data, conn_id);
        }
    } else if (const auto* fcr = std::get_if<ClipboardFileContentsRequest>(&msg.payload)) {
        std::optional<ClipboardFile> audit;
        auto resp = server_.serve_file_contents(conn_id, *fcr, &audit);
        if (audit.has_value()) {
            send_data(conn_id, *audit);
        }
        send_data(conn_id, resp);
    } else if (std::holds_alternative<ClipboardFileTryEmpty>(msg.payload)) {
        empty_clipboard(conn_id);
    }
}

std::optional<ProgressPercent> UnixCliprdrServiceContext::get_progress_percent() const {
    return ProgressPercent{progress_percent_, canceled_, false};
}

void UnixCliprdrServiceContext::cancel() {
    canceled_ = true;
}

// --- Per-Connection Channel Registry & ContextSend ---------------------------

namespace {

struct MsgChannel {
    std::string peer_id;
    int32_t conn_id = 0;
    hbb_common::mpsc::UnboundedSender<ClipboardFile> sender;
    std::shared_ptr<hbb_common::mpsc::UnboundedReceiver<ClipboardFile>> receiver;
};

std::shared_mutex g_chan_mu;
std::vector<MsgChannel> g_channels;
std::atomic<int32_t> g_next_conn_id{0};

std::mutex g_ctx_send_mu;
std::unique_ptr<CliprdrServiceContext> g_ctx_send;

}  // namespace

std::optional<int32_t> get_client_conn_id(const std::string& peer_id) {
    std::shared_lock<std::shared_mutex> lk(g_chan_mu);
    for (const auto& ch : g_channels) {
        if (ch.peer_id == peer_id) return ch.conn_id;
    }
    return std::nullopt;
}

std::pair<int32_t, std::shared_ptr<hbb_common::mpsc::UnboundedReceiver<ClipboardFile>>>
get_rx_cliprdr_client(const std::string& peer_id) {
    std::unique_lock<std::shared_mutex> lk(g_chan_mu);
    for (const auto& ch : g_channels) {
        if (ch.peer_id == peer_id) return {ch.conn_id, ch.receiver};
    }
    auto [tx, rx] = hbb_common::mpsc::unbounded_channel<ClipboardFile>();
    auto rx_ptr = std::make_shared<hbb_common::mpsc::UnboundedReceiver<ClipboardFile>>(std::move(rx));
    const int32_t cid = ++g_next_conn_id;
    g_channels.push_back(MsgChannel{peer_id, cid, std::move(tx), rx_ptr});
    return {cid, rx_ptr};
}

std::shared_ptr<hbb_common::mpsc::UnboundedReceiver<ClipboardFile>> get_rx_cliprdr_server(
    int32_t conn_id) {
    std::unique_lock<std::shared_mutex> lk(g_chan_mu);
    for (const auto& ch : g_channels) {
        if (ch.conn_id == conn_id) return ch.receiver;
    }
    auto [tx, rx] = hbb_common::mpsc::unbounded_channel<ClipboardFile>();
    auto rx_ptr = std::make_shared<hbb_common::mpsc::UnboundedReceiver<ClipboardFile>>(std::move(rx));
    g_channels.push_back(MsgChannel{"", conn_id, std::move(tx), rx_ptr});
    return rx_ptr;
}

void remove_channel_by_conn_id(int32_t conn_id) {
    std::unique_lock<std::shared_mutex> lk(g_chan_mu);
    g_channels.erase(std::remove_if(g_channels.begin(), g_channels.end(),
                                    [conn_id](const MsgChannel& c) { return c.conn_id == conn_id; }),
                     g_channels.end());
}

void send_data(int32_t conn_id, const ClipboardFile& data) {
    std::shared_lock<std::shared_mutex> lk(g_chan_mu);
    if (conn_id == 0) {
        for (const auto& ch : g_channels) {
            ch.sender.send(data);
        }
        return;
    }
    for (const auto& ch : g_channels) {
        if (ch.conn_id == conn_id) {
            ch.sender.send(data);
            return;
        }
    }
    throw CliprdrError(CliprdrErrorKind::InvalidRequest, "conn_id not found");
}

bool ContextSend::is_enabled() {
    std::lock_guard<std::mutex> lk(g_ctx_send_mu);
    return g_ctx_send != nullptr;
}

void ContextSend::enable(bool enabled) {
    std::lock_guard<std::mutex> lk(g_ctx_send_mu);
    if (enabled) {
        if (!g_ctx_send) g_ctx_send = std::make_unique<UnixCliprdrServiceContext>();
    } else {
        g_ctx_send.reset();
    }
}

void ContextSend::make_sure_enabled() {
    enable(true);
}

void ContextSend::set_is_stopped() {
    proc([](CliprdrServiceContext& ctx) { ctx.set_is_stopped(); });
}

void ContextSend::proc(const std::function<void(CliprdrServiceContext&)>& fn) {
    std::lock_guard<std::mutex> lk(g_ctx_send_mu);
    if (g_ctx_send && fn) {
        fn(*g_ctx_send);
    }
}

// --- SystemClipboard (X11 CLIPBOARD with owner thread + in-memory cache) -----

struct SystemClipboard::Impl {
    mutable std::mutex mu;
    std::vector<ClipboardContent> cached;
#if defined(__linux__)
    Display* dpy = nullptr;
    Window win = 0;
    Atom atom_clipboard = 0;
    Atom atom_targets = 0;
    Atom atom_utf8 = 0;
    Atom atom_html = 0;
    Atom atom_rtf = 0;
    Atom atom_png = 0;
    Atom atom_uri_list = 0;
    Atom atom_prop = 0;
    std::atomic<bool> stop_owner{false};
    std::thread owner_thread;
#endif

    Impl() {
#if defined(__linux__)
        if (const char* disp_env = std::getenv("DISPLAY"); disp_env && *disp_env) {
            dpy = XOpenDisplay(disp_env);
            if (dpy) {
                win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 1, 1, 0, 0, 0);
                atom_clipboard = XInternAtom(dpy, "CLIPBOARD", False);
                atom_targets = XInternAtom(dpy, "TARGETS", False);
                atom_utf8 = XInternAtom(dpy, "UTF8_STRING", False);
                atom_html = XInternAtom(dpy, "text/html", False);
                atom_rtf = XInternAtom(dpy, "text/rtf", False);
                atom_png = XInternAtom(dpy, "image/png", False);
                atom_uri_list = XInternAtom(dpy, "text/uri-list", False);
                atom_prop = XInternAtom(dpy, "CPPDESK_CLIP_PROP", False);
            }
        }
#endif
    }

    ~Impl() {
#if defined(__linux__)
        stop_owner.store(true, std::memory_order_release);
        if (owner_thread.joinable()) owner_thread.join();
        if (dpy) {
            if (win) XDestroyWindow(dpy, win);
            XCloseDisplay(dpy);
        }
#endif
    }
};

SystemClipboard::SystemClipboard() : impl_(std::make_unique<Impl>()) {}
SystemClipboard::~SystemClipboard() = default;

bool SystemClipboard::has_x11_display() const {
#if defined(__linux__)
    return impl_->dpy != nullptr;
#else
    return false;
#endif
}

bool SystemClipboard::set_contents(const std::vector<ClipboardContent>& items) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->cached = items;
#if defined(__linux__)
    if (impl_->dpy && impl_->win) {
        XSetSelectionOwner(impl_->dpy, impl_->atom_clipboard, impl_->win, CurrentTime);
        XFlush(impl_->dpy);
    }
#endif
    return true;
}

std::vector<ClipboardContent> SystemClipboard::get_contents(
    const std::vector<ClipboardFormat>& wanted) const {
    std::lock_guard<std::mutex> lk(impl_->mu);
    if (wanted.empty()) return impl_->cached;
    std::vector<ClipboardContent> out;
    for (const auto& item : impl_->cached) {
        if (std::find(wanted.begin(), wanted.end(), item.format) != wanted.end()) {
            out.push_back(item);
        }
    }
    return out;
}

bool SystemClipboard::set_text(const std::string& text) {
    return set_contents({ClipboardContent::text(text)});
}

std::optional<std::string> SystemClipboard::get_text() const {
    const auto items = get_contents({ClipboardFormat::Text});
    if (items.empty()) return std::nullopt;
    return items.front().as_string();
}

void SystemClipboard::clear() {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->cached.clear();
}

}  // namespace clipboard
