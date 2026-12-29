// SPDX-License-Identifier: AGPL-3.0-only
// wayland_probe.cpp — translation of modern libs/base/src/platform/linux/wayland_probe.rs
// plus pure-POSIX Wayland wire-protocol output collection (wl_output +
// xdg-output-unstable-v1) and compositor / portal / pipewire checks.
#include <base/platform.hpp>

#include <hbb_common/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#if defined(__linux__) || defined(__unix__)
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace base::platform {

int32_t transform_degrees(int32_t wl_output_transform);

namespace wayland_probe {
namespace {

constexpr int kRuntimeDirProbeTimeoutSec = 2;
constexpr size_t kDrainCap = 64 * 1024;

std::atomic<bool> g_endpoint_was_named{false};
std::atomic<bool> g_probe_unsupported{false};
std::atomic<bool> g_runtime_dir_probe_busy{false};

struct ProbeBusyGuard {
    ProbeBusyGuard() = default;
    ProbeBusyGuard(const ProbeBusyGuard&) = delete;
    ProbeBusyGuard& operator=(const ProbeBusyGuard&) = delete;
    ~ProbeBusyGuard() { g_runtime_dir_probe_busy.store(false, std::memory_order_release); }
};

bool is_valid_wayland_socket_name(const std::string& name) {
    if (name.rfind("wayland-", 0) != 0) return false;
    if (name.size() >= 5 && name.compare(name.size() - 5, 5, ".lock") == 0) return false;
    return true;
}

uint32_t socket_display_number(const std::filesystem::path& path) {
    const std::string name = path.filename().string();
    if (name.rfind("wayland-", 0) != 0) return std::numeric_limits<uint32_t>::max();
    const std::string suffix = name.substr(8);
    if (suffix.empty()) return std::numeric_limits<uint32_t>::max();
    uint64_t val = 0;
    for (char c : suffix) {
        if (c < '0' || c > '9') return std::numeric_limits<uint32_t>::max();
        val = val * 10 + static_cast<uint64_t>(c - '0');
        if (val > std::numeric_limits<uint32_t>::max()) {
            return std::numeric_limits<uint32_t>::max();
        }
    }
    return static_cast<uint32_t>(val);
}

#if defined(__linux__) || defined(__unix__)

// --- Minimal Wayland wire protocol reader for wl_output / xdg_output --------

void append_u32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

void append_wl_string(std::vector<uint8_t>& out, const std::string& s) {
    const uint32_t len_with_nul = static_cast<uint32_t>(s.size() + 1);
    append_u32(out, len_with_nul);
    for (char c : s) out.push_back(static_cast<uint8_t>(c));
    out.push_back(0);
    while (out.size() % 4 != 0) out.push_back(0);
}

void append_wl_message(std::vector<uint8_t>& out, uint32_t obj_id, uint16_t opcode,
                       const std::vector<uint8_t>& payload) {
    const uint32_t size = static_cast<uint32_t>(8 + payload.size());
    append_u32(out, obj_id);
    append_u32(out, (size << 16) | static_cast<uint32_t>(opcode));
    out.insert(out.end(), payload.begin(), payload.end());
}

bool send_all_socket(int fd, const uint8_t* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        const ssize_t n = ::send(fd, data + off, len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

bool recv_exact_socket(int fd, uint8_t* buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        const ssize_t n = ::recv(fd, buf + off, len - off, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

uint32_t read_u32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

int32_t read_i32_le(const uint8_t* p) { return static_cast<int32_t>(read_u32_le(p)); }

struct WlMessage {
    uint32_t obj_id = 0;
    uint16_t opcode = 0;
    std::vector<uint8_t> payload;
};

bool read_wl_message(int fd, WlMessage& msg, size_t max_size = 1024 * 1024) {
    uint8_t hdr[8];
    if (!recv_exact_socket(fd, hdr, 8)) return false;
    msg.obj_id = read_u32_le(hdr);
    const uint32_t size_op = read_u32_le(hdr + 4);
    msg.opcode = static_cast<uint16_t>(size_op & 0xFFFFu);
    const uint32_t size = size_op >> 16;
    if (size < 8 || size > max_size || (size % 4) != 0) {
        return false;
    }
    const size_t payload_len = static_cast<size_t>(size - 8);
    msg.payload.resize(payload_len);
    if (payload_len > 0 && !recv_exact_socket(fd, msg.payload.data(), payload_len)) {
        return false;
    }
    return true;
}

std::string parse_wl_string(const std::vector<uint8_t>& buf, size_t& pos) {
    if (pos + 4 > buf.size()) throw std::runtime_error("wayland: truncated string length");
    const uint32_t len = read_u32_le(buf.data() + pos);
    pos += 4;
    if (len == 0) return "";
    if (len > buf.size() - pos) throw std::runtime_error("wayland: truncated string body");
    std::string s(reinterpret_cast<const char*>(buf.data() + pos), len > 0 ? len - 1 : 0);
    pos += len;
    const size_t aligned = (pos + 3) & ~size_t{3};
    if (aligned > buf.size()) throw std::runtime_error("wayland: truncated string padding");
    pos = aligned;
    return s;
}

void skip_wl_string(const std::vector<uint8_t>& buf, size_t& pos) {
    (void)parse_wl_string(buf, pos);
}

struct BoundOutput {
    int32_t x_fixed = 0;
    int32_t y_fixed = 0;
    int32_t width = 0;
    int32_t height = 0;
    int32_t refresh_rate = 0;
    bool has_current_mode = false;
    int32_t transform = 0;
    std::string name;
    std::optional<std::pair<int32_t, int32_t>> logical_position;
    std::optional<std::pair<int32_t, int32_t>> logical_size;
};

struct XdgOutputIds {
    uint32_t wl_output_id = 0;
    uint32_t xdg_output_id = 0;
};

std::vector<WaylandDisplayInfo> collect_wayland_displays_from_fd(int fd) {
    std::vector<BoundOutput> outputs;
    std::vector<uint32_t> output_ids;
    std::vector<XdgOutputIds> xdg_outputs;
    uint32_t next_id = 1;
    const uint32_t registry_id = next_id++;
    uint32_t callback_id = next_id++;
    uint32_t xdg_manager_id = 0;

    auto send_get_registry = [&]() {
        std::vector<uint8_t> payload;
        append_u32(payload, registry_id);
        std::vector<uint8_t> msg;
        append_wl_message(msg, 1, 1, payload);  // wl_display.get_registry
        return send_all_socket(fd, msg.data(), msg.size());
    };

    auto send_sync = [&](uint32_t cb_id) {
        std::vector<uint8_t> payload;
        append_u32(payload, cb_id);
        std::vector<uint8_t> msg;
        append_wl_message(msg, 1, 0, payload);  // wl_display.sync
        return send_all_socket(fd, msg.data(), msg.size());
    };

    auto send_bind = [&](uint32_t name, const std::string& iface, uint32_t version,
                         uint32_t new_id) {
        std::vector<uint8_t> payload;
        append_u32(payload, name);
        append_wl_string(payload, iface);
        append_u32(payload, version);
        append_u32(payload, new_id);
        std::vector<uint8_t> msg;
        append_wl_message(msg, registry_id, 0, payload);  // wl_registry.bind
        return send_all_socket(fd, msg.data(), msg.size());
    };

    if (!send_get_registry() || !send_sync(callback_id)) {
        throw std::runtime_error("wayland: failed to send initial registry request");
    }

    auto find_output = [&](uint32_t id) -> BoundOutput* {
        for (size_t i = 0; i < output_ids.size(); ++i) {
            if (output_ids[i] == id) return &outputs[i];
        }
        return nullptr;
    };

    auto find_xdg = [&](uint32_t id) -> BoundOutput* {
        for (const auto& x : xdg_outputs) {
            if (x.xdg_output_id == id) return find_output(x.wl_output_id);
        }
        return nullptr;
    };

    // Roundtrip 1: collect globals, bind wl_output and xdg_output_manager_v1.
    while (true) {
        WlMessage msg;
        if (!read_wl_message(fd, msg)) {
            throw std::runtime_error("wayland: connection closed during registry scan");
        }
        if (msg.obj_id == 1 && msg.opcode == 0) {
            std::string err_text = "wayland: protocol error";
            if (msg.payload.size() >= 8) {
                size_t pos = 8;
                try {
                    err_text += ": " + parse_wl_string(msg.payload, pos);
                } catch (...) {
                }
            }
            throw std::runtime_error(err_text);
        }
        if (msg.obj_id == registry_id && msg.opcode == 0) {
            if (msg.payload.size() < 12) continue;
            size_t pos = 0;
            const uint32_t name = read_u32_le(msg.payload.data() + pos);
            pos += 4;
            const std::string iface = parse_wl_string(msg.payload, pos);
            if (pos + 4 > msg.payload.size()) continue;
            const uint32_t version = read_u32_le(msg.payload.data() + pos);
            if (iface == "wl_output") {
                const uint32_t oid = next_id++;
                const uint32_t bind_ver = std::min<uint32_t>(version, 4);
                if (send_bind(name, iface, bind_ver, oid)) {
                    output_ids.push_back(oid);
                    outputs.emplace_back();
                }
            } else if (iface == "zxdg_output_manager_v1" && xdg_manager_id == 0) {
                const uint32_t mgr_id = next_id++;
                const uint32_t bind_ver = std::min<uint32_t>(version, 3);
                if (send_bind(name, iface, bind_ver, mgr_id)) {
                    xdg_manager_id = mgr_id;
                }
            }
        } else if (msg.obj_id == callback_id && msg.opcode == 0) {
            break;
        }
        // Ignore initial wl_output events; we will request a fresh roundtrip.
    }

    // Request xdg_output for each bound wl_output, then roundtrip 2.
    if (xdg_manager_id != 0) {
        for (uint32_t oid : output_ids) {
            const uint32_t xid = next_id++;
            std::vector<uint8_t> payload;
            append_u32(payload, xid);
            append_u32(payload, oid);
            std::vector<uint8_t> m;
            append_wl_message(m, xdg_manager_id, 1, payload);  // get_xdg_output
            send_all_socket(fd, m.data(), m.size());
            xdg_outputs.push_back({oid, xid});
        }
    }
    callback_id = next_id++;
    if (!send_sync(callback_id)) {
        throw std::runtime_error("wayland: failed to send sync");
    }

    while (true) {
        WlMessage msg;
        if (!read_wl_message(fd, msg)) {
            throw std::runtime_error("wayland: connection closed during output scan");
        }
        if (msg.obj_id == 1 && msg.opcode == 0) {
            throw std::runtime_error("wayland: protocol error during output scan");
        }
        if (BoundOutput* out = find_output(msg.obj_id)) {
            size_t pos = 0;
            if (msg.opcode == 0 && msg.payload.size() >= 32) {
                // geometry(x, y, phys_w, phys_h, subpixel, make, model, transform)
                out->x_fixed = read_i32_le(msg.payload.data());
                out->y_fixed = read_i32_le(msg.payload.data() + 4);
                pos = 20;
                try {
                    skip_wl_string(msg.payload, pos);
                    skip_wl_string(msg.payload, pos);
                    if (pos + 4 <= msg.payload.size()) {
                        out->transform = read_i32_le(msg.payload.data() + pos);
                    }
                } catch (...) {
                }
            } else if (msg.opcode == 1 && msg.payload.size() >= 16) {
                // mode(flags, width, height, refresh)
                const uint32_t flags = read_u32_le(msg.payload.data());
                if ((flags & 1u) != 0) {
                    out->width = read_i32_le(msg.payload.data() + 4);
                    out->height = read_i32_le(msg.payload.data() + 8);
                    out->refresh_rate = read_i32_le(msg.payload.data() + 12);
                    out->has_current_mode = true;
                }
            } else if (msg.opcode == 4) {
                // wl_output.name (v4)
                try {
                    size_t p = 0;
                    out->name = parse_wl_string(msg.payload, p);
                } catch (...) {
                }
            }
        } else if (BoundOutput* out = find_xdg(msg.obj_id)) {
            if (msg.opcode == 0 && msg.payload.size() >= 8) {
                // logical_position(x, y)
                out->logical_position = std::make_pair(
                    read_i32_le(msg.payload.data()), read_i32_le(msg.payload.data() + 4));
            } else if (msg.opcode == 1 && msg.payload.size() >= 8) {
                // logical_size(w, h)
                out->logical_size = std::make_pair(
                    read_i32_le(msg.payload.data()), read_i32_le(msg.payload.data() + 4));
            } else if (msg.opcode == 3) {
                try {
                    size_t p = 0;
                    out->name = parse_wl_string(msg.payload, p);
                } catch (...) {
                }
            }
        } else if (msg.obj_id == callback_id && msg.opcode == 0) {
            break;
        }
    }

    std::vector<WaylandDisplayInfo> result;
    result.reserve(outputs.size());
    for (const auto& out : outputs) {
        if (!out.has_current_mode) continue;
        WaylandDisplayInfo info;
        info.name = out.name;
        if (out.logical_position.has_value()) {
            info.x = out.logical_position->first;
            info.y = out.logical_position->second;
        } else {
            info.x = out.x_fixed / 256;
            info.y = out.y_fixed / 256;
        }
        info.width = out.width;
        info.height = out.height;
        info.logical_size = out.logical_size;
        info.refresh_rate = out.refresh_rate;
        info.transform = transform_degrees(out.transform);
        result.push_back(std::move(info));
    }
    return result;
}

std::vector<WaylandDisplayInfo> collect_wayland_displays_from_socket(
    const std::filesystem::path& socket_path) {
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        throw std::system_error(errno, std::generic_category(), "wayland: socket");
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::string path_str = socket_path.string();
    if (path_str.size() >= sizeof(addr.sun_path)) {
        ::close(fd);
        throw std::runtime_error("wayland socket path too long: " + path_str);
    }
    std::memcpy(addr.sun_path, path_str.c_str(), path_str.size() + 1);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        const int err = errno;
        ::close(fd);
        throw std::system_error(err, std::generic_category(),
                                "wayland: connect " + path_str);
    }
    try {
        auto displays = collect_wayland_displays_from_fd(fd);
        ::close(fd);
        return displays;
    } catch (...) {
        ::close(fd);
        throw;
    }
}

#endif  // unix

}  // namespace

bool env_names_wayland_endpoint() {
    bool named = false;
    for (const char* key : {"WAYLAND_DISPLAY", "WAYLAND_SOCKET"}) {
        const char* v = std::getenv(key);
        if (v != nullptr && v[0] != '\0') {
            named = true;
        }
    }
    if (named) {
        g_endpoint_was_named.store(true, std::memory_order_release);
    }
    return g_endpoint_was_named.load(std::memory_order_acquire);
}

std::vector<std::filesystem::path> wayland_sockets_in(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> paths;
#if defined(__linux__) || defined(__unix__)
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec) || ec) return paths;
    std::filesystem::directory_iterator it(dir, ec);
    if (ec) return paths;
    for (const auto& entry : it) {
        const std::string name = entry.path().filename().string();
        if (!is_valid_wayland_socket_name(name)) continue;
        struct stat st {};
        if (::lstat(entry.path().c_str(), &st) != 0) continue;
        if (!S_ISSOCK(st.st_mode)) continue;
        paths.push_back(entry.path());
    }
#endif
    std::sort(paths.begin(), paths.end(),
              [](const std::filesystem::path& a, const std::filesystem::path& b) {
                  const uint32_t na = socket_display_number(a);
                  const uint32_t nb = socket_display_number(b);
                  if (na != nb) return na < nb;
                  return a.string() < b.string();
              });
    return paths;
}

std::filesystem::path seat0_runtime_dir() {
    const auto vals = get_values_of_seat0_with_gdm_wayland({1});
    const std::string uid = vals.empty() ? "" : vals[0];
    if (uid.empty()) {
        throw std::runtime_error("no active seat0 session to take a runtime directory from");
    }
    for (char c : uid) {
        if (c < '0' || c > '9') {
            throw std::runtime_error("no active seat0 session to take a runtime directory from");
        }
    }
    return std::filesystem::path("/run/user/" + uid);
}

void drop_to_dir_owner(const std::filesystem::path& dir) {
#if defined(__linux__) || defined(__unix__)
    if (::geteuid() != 0) return;
    struct stat st {};
    if (::stat(dir.c_str(), &st) != 0) {
        throw std::system_error(errno, std::generic_category(), "stat runtime dir");
    }
    const uid_t uid = st.st_uid;
    const gid_t gid = st.st_gid;
    if (uid == 0) return;
    if (::setgroups(0, nullptr) != 0 || ::setgid(gid) != 0 || ::setuid(uid) != 0 ||
        ::setuid(0) == 0) {
        throw std::runtime_error("could not drop privileges for the socket probe");
    }
#else
    (void)dir;
#endif
}

std::optional<std::string> drain_nonblocking(int fd) {
#if defined(__linux__) || defined(__unix__)
    if (fd < 0) return std::nullopt;
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0) return std::nullopt;
    if (::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return std::nullopt;
    std::string out;
    char buf[4096];
    while (true) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n == 0) break;
        if (n > 0) {
            out.append(buf, static_cast<size_t>(n));
            if (out.size() >= kDrainCap) {
                out.resize(kDrainCap);
                break;
            }
        } else {
            if (errno == EINTR) continue;
            break;
        }
    }
    return hbb_common::json::from_utf8_lossy(out);
#else
    (void)fd;
    return std::nullopt;
#endif
}

std::optional<std::string> first_buffered_line(int fd) {
    const auto drained = drain_nonblocking(fd);
    if (!drained.has_value()) return std::nullopt;
    const std::string& s = *drained;
    const size_t nl = s.find('\n');
    if (nl == std::string::npos) return s;
    std::string line = s.substr(0, nl);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return line;
}

std::vector<WaylandDisplayInfo> probe_runtime_dir(const std::filesystem::path& dir) {
#if defined(__linux__) || defined(__unix__)
    std::vector<std::string> errs;
    for (const auto& path : wayland_sockets_in(dir)) {
        try {
            auto displays = collect_wayland_displays_from_socket(path);
            if (displays.empty()) {
                errs.push_back(path.string() + ": no outputs yet");
            } else {
                return displays;
            }
        } catch (const std::exception& e) {
            errs.push_back(path.string() + ": " + e.what());
        }
    }
    std::string detail;
    if (errs.empty()) {
        detail = "none present";
    } else {
        for (size_t i = 0; i < errs.size(); ++i) {
            if (i > 0) detail += "; ";
            detail += errs[i];
        }
    }
    throw std::runtime_error("no usable wayland socket in " + dir.string() + " (" + detail + ")");
#else
    throw std::runtime_error("no usable wayland socket in " + dir.string() + " (unsupported)");
#endif
}

int wayland_display_probe_child_main() {
    std::printf("%s\n", kWaylandProbeMagic);
    std::fflush(stdout);
    try {
        const auto dir = seat0_runtime_dir();
        drop_to_dir_owner(dir);
        const auto displays = probe_runtime_dir(dir);
        const std::string json = serialize_wayland_displays(displays);
        std::printf("%s\n", json.c_str());
        std::fflush(stdout);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        std::fflush(stderr);
        return 1;
    }
}

std::vector<WaylandDisplayInfo> wayland_displays_from_runtime_dir(bool named_endpoint) {
    if (named_endpoint) {
        throw std::runtime_error("an explicit wayland endpoint is set and did not connect");
    }
    if (g_probe_unsupported.load(std::memory_order_acquire)) {
        throw std::runtime_error("this binary does not dispatch " +
                                 std::string(kWaylandDisplayProbeArg));
    }
    if (g_runtime_dir_probe_busy.exchange(true, std::memory_order_acq_rel)) {
        throw std::runtime_error("an earlier probe has not returned");
    }
    ProbeBusyGuard busy_guard;
#if defined(__linux__) || defined(__unix__)
    char exe_buf[4096] = {};
    const ssize_t exe_len = ::readlink("/proc/self/exe", exe_buf, sizeof exe_buf - 1);
    if (exe_len <= 0) {
        throw std::system_error(errno, std::generic_category(), "readlink /proc/self/exe");
    }
    const std::string exe(exe_buf, static_cast<size_t>(exe_len));

    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    if (::pipe(out_pipe) != 0) {
        throw std::system_error(errno, std::generic_category(), "pipe stdout");
    }
    if (::pipe(err_pipe) != 0) {
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        throw std::system_error(errno, std::generic_category(), "pipe stderr");
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        const int err = errno;
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        ::close(err_pipe[0]);
        ::close(err_pipe[1]);
        throw std::system_error(err, std::generic_category(), "fork probe child");
    }
    if (pid == 0) {
        ::setpgid(0, 0);
        ::close(out_pipe[0]);
        ::close(err_pipe[0]);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(out_pipe[1]);
        ::close(err_pipe[1]);
        const int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            ::close(devnull);
        }
        const std::string arg = kWaylandDisplayProbeArg;
        ::execl(exe.c_str(), exe.c_str(), arg.c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);

    auto kill_probe_group = [pid]() {
        ::kill(-pid, SIGKILL);
    };

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(kRuntimeDirProbeTimeoutSec);
    int status = 0;
    bool timed_out = false;
    while (true) {
        const pid_t w = ::waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            kill_probe_group();
            break;
        }
        if (w < 0 && errno != EINTR) {
            kill_probe_group();
            ::close(out_pipe[0]);
            ::close(err_pipe[0]);
            throw std::system_error(errno, std::generic_category(), "waitpid probe");
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            timed_out = true;
            kill_probe_group();
            ::kill(pid, SIGKILL);
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            const auto head = first_buffered_line(out_pipe[0]);
            ::close(out_pipe[0]);
            ::close(err_pipe[0]);
            if (!head.has_value()) {
                throw std::runtime_error(
                    "the wayland socket probe timed out and its output was uninspectable");
            }
            if (*head == kWaylandProbeMagic) {
                throw std::runtime_error("the wayland socket probe did not answer and was killed");
            }
            g_probe_unsupported.store(true, std::memory_order_release);
            throw std::runtime_error(
                "the wayland socket probe timed out without the handshake; probe disabled");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    (void)timed_out;

    const std::string stdout_str = drain_nonblocking(out_pipe[0]).value_or("");
    const std::string stderr_str = drain_nonblocking(err_pipe[0]).value_or("");
    ::close(out_pipe[0]);
    ::close(err_pipe[0]);

    // Split lines of stdout.
    std::vector<std::string> lines;
    size_t start = 0;
    while (start < stdout_str.size()) {
        size_t end = stdout_str.find('\n', start);
        if (end == std::string::npos) {
            lines.push_back(stdout_str.substr(start));
            break;
        }
        std::string line = stdout_str.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        start = end + 1;
    }
    if (lines.empty() || lines[0] != kWaylandProbeMagic) {
        g_probe_unsupported.store(true, std::memory_order_release);
        throw std::runtime_error("this binary does not dispatch " +
                                 std::string(kWaylandDisplayProbeArg) + "; probe disabled");
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        // Trim trailing/leading whitespace from stderr.
        size_t s = 0;
        while (s < stderr_str.size() && std::isspace(static_cast<unsigned char>(stderr_str[s]))) ++s;
        size_t e = stderr_str.size();
        while (e > s && std::isspace(static_cast<unsigned char>(stderr_str[e - 1]))) --e;
        const std::string detail = stderr_str.substr(s, e - s);
        if (detail.empty()) {
            throw std::runtime_error("wayland socket probe failed: exit " +
                                     std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : -1));
        }
        throw std::runtime_error("wayland socket probe failed: " + detail);
    }
    const std::string json_line = lines.size() > 1 ? lines[1] : "";
    std::vector<WaylandDisplayInfo> displays;
    try {
        displays = deserialize_wayland_displays(json_line);
    } catch (const std::exception& e) {
        throw std::runtime_error(std::string("wayland socket probe answered a malformed list: ") +
                                 e.what());
    }
    if (displays.empty()) {
        throw std::runtime_error("wayland socket probe returned no outputs");
    }
    return displays;
#else
    throw std::runtime_error("wayland socket probe not supported on this platform");
#endif
}

std::string detect_compositor_name() {
    if (const char* desktop = std::getenv("XDG_CURRENT_DESKTOP")) {
        if (desktop[0] != '\0') return std::string(desktop);
    }
    if (const char* session = std::getenv("DESKTOP_SESSION")) {
        if (session[0] != '\0') return std::string(session);
    }
    if (const char* wayland = std::getenv("WAYLAND_DISPLAY")) {
        if (wayland[0] != '\0') return "wayland";
    }
    return "unknown";
}

bool is_portal_available() {
#if defined(__linux__) || defined(__unix__)
    const char* bus = std::getenv("DBUS_SESSION_BUS_ADDRESS");
    const bool has_bus = (bus != nullptr && bus[0] != '\0');
    if (!has_bus) {
        const std::string runtime_bus =
            "/run/user/" + std::to_string(static_cast<unsigned long>(::geteuid())) + "/bus";
        std::error_code ec;
        if (!std::filesystem::exists(runtime_bus, ec) || ec) return false;
    }
    const char* portal_paths[] = {
        "/usr/libexec/xdg-desktop-portal",
        "/usr/lib/xdg-desktop-portal",
        "/usr/bin/xdg-desktop-portal",
        "/usr/share/dbus-1/services/org.freedesktop.portal.Desktop.service",
    };
    for (const char* p : portal_paths) {
        std::error_code ec;
        if (std::filesystem::exists(p, ec) && !ec) return true;
    }
    return false;
#else
    return false;
#endif
}

bool is_pipewire_available() {
#if defined(__linux__) || defined(__unix__)
    const char* pipewire_rt = std::getenv("PIPEWIRE_RUNTIME_DIR");
    if (pipewire_rt != nullptr && pipewire_rt[0] != '\0') {
        std::error_code ec;
        if (std::filesystem::exists(std::filesystem::path(pipewire_rt) / "pipewire-0", ec) &&
            !ec) {
            return true;
        }
    }
    const char* xdg_rt = std::getenv("XDG_RUNTIME_DIR");
    if (xdg_rt != nullptr && xdg_rt[0] != '\0') {
        std::error_code ec;
        if (std::filesystem::exists(std::filesystem::path(xdg_rt) / "pipewire-0", ec) && !ec) {
            return true;
        }
    }
    for (const char* p : {"/usr/bin/pipewire", "/usr/local/bin/pipewire"}) {
        std::error_code ec;
        if (std::filesystem::exists(p, ec) && !ec) return true;
    }
    return false;
#else
    return false;
#endif
}

void reset_probe_state_for_test() {
    g_endpoint_was_named.store(false, std::memory_order_release);
    g_probe_unsupported.store(false, std::memory_order_release);
    g_runtime_dir_probe_busy.store(false, std::memory_order_release);
}

}  // namespace wayland_probe

}  // namespace base::platform
