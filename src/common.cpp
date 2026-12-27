// common.cpp — see common.hpp.
#include <rustdesk/common.hpp>

#include <rustdesk/ipc.hpp>
#include <rustdesk/process.hpp>
#include <rustdesk/whoami.hpp>

#include <cppdesk/version.hpp>

#include <hbb_common/compress.hpp>
#include <hbb_common/json.hpp>
#include <hbb_common/tcp.hpp>
#include <hbb_common/udp.hpp>

#include <rendezvous.pb.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <thread>
#include <vector>

#include <cerrno>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
// #[cfg(any(target_os = "android", target_os = "ios"))]
#if defined(__ANDROID__) || (defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
#define CPPDESK_MOBILE 1
#endif

namespace rustdesk {
namespace {

using hbb_common::ResolvedAddr;

// Split "a.b.c" on '.'; unparsable parts count 0 (parse::<i64>().unwrap_or(0)).
int64_t parse_version_part(const std::string& part) {
    try {
        size_t pos = 0;
        const long long v = std::stoll(part, &pos);
        if (pos != part.size() || v < 0) {
            return 0;
        }
        return static_cast<int64_t>(v);
    } catch (...) {
        return 0;
    }
}

// test_nat_type_() parity: two rendezvous connections, compare observed ports.
bool test_nat_type_impl() {
    using namespace hbb_common;
    const ResolvedAddr rendezvous = get_rendezvous_server(100);  // upstream: 100 ms
    ResolvedAddr server1 = rendezvous;
    ResolvedAddr server2 = rendezvous;
    server2.port = static_cast<uint16_t>(server1.port - 1);  // set_port(port-1) parity

    hbb::RendezvousMessage msg_out;
    msg_out.mutable_test_nat_request()->set_serial(get_serial());

    int32_t port1 = 0;
    int32_t port2 = 0;
    ResolvedAddr addr = get_any_listen_addr();
    for (int i = 0; i < 2; ++i) {
        auto stream = TcpFramedStream::connect(i == 0 ? server1 : server2, addr,
                                               kRendezvousTimeoutMs);
        if (!stream) {
            return false;  // `await?` parity: any error retries via the spawner
        }
        if (const auto local = stream->local_addr()) {
            addr = *local;  // re-bind the same local port (upstream parity)
        }
        if (!stream->send(msg_out)) {
            return false;
        }
        const auto reply = stream->next_timeout(3000);
        if (!reply) {
            break;
        }
        hbb::RendezvousMessage msg_in;
        if (!msg_in.ParseFromArray(reply->data(), static_cast<int>(reply->size()))) {
            break;
        }
        if (msg_in.union_case() != hbb::RendezvousMessage::kTestNatResponse) {
            break;
        }
        const hbb::TestNatResponse& tnr = msg_in.test_nat_response();
        (i == 0 ? port1 : port2) = tnr.port();
        if (tnr.has_cu()) {
            const hbb::ConfigUpdate& cu = tnr.cu();
            std::string servers;
            for (int k = 0; k < cu.rendezvous_servers_size(); ++k) {
                if (k > 0) {
                    servers += ',';
                }
                servers += cu.rendezvous_servers(k);
            }
            set_option("rendezvous-servers", servers);
            set_serial(cu.serial());
        }
    }
    const bool ok = port1 > 0 && port2 > 0;
    if (ok) {
        // Same observed port twice → cone NAT (ASYMMETRIC in upstream terms).
        set_nat_type(port1 == port2 ? hbb::ASYMMETRIC : hbb::SYMMETRIC);
    }
    return ok;
}

// test_rendezvous_server_() parity: one thread per host, join all.
void test_rendezvous_server_impl() {
    using namespace hbb_common;
    std::vector<std::thread> workers;
    for (const std::string& host : get_rendezvous_servers()) {
        workers.emplace_back([host] {
            const auto start = std::chrono::steady_clock::now();
            bool ok = false;
            try {
                const ResolvedAddr remote = to_socket_addr(check_port(host, kRendezvousPort));
                ok = TcpFramedStream::connect(remote, get_any_listen_addr(),
                                              kRendezvousTimeoutMs)
                         .has_value();
            } catch (...) {
                ok = false;
            }
            if (ok) {
                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                                    std::chrono::steady_clock::now() - start)
                                    .count();
                update_latency(host, static_cast<int64_t>(us));
            } else {
                update_latency(host, -1);
            }
        });
    }
    for (auto& t : workers) {
        t.join();  // join_all parity
    }
}

void check_software_update_impl() {
    using namespace hbb_common;
    std::this_thread::sleep_for(std::chrono::seconds(3));  // sleep(3.) parity
    try {
        const ResolvedAddr rendezvous = get_rendezvous_server(1000);
        auto socket = UdpFramedSocket::bind(get_any_listen_addr());
        if (!socket) {
            return;  // `?` parity
        }
        hbb::RendezvousMessage msg_out;
        msg_out.mutable_software_update()->set_url(cppdesk::kVersion);
        if (!socket->send(msg_out, rendezvous)) {
            return;
        }
        const auto reply = socket->next_timeout(30'000);
        if (!reply) {
            return;
        }
        hbb::RendezvousMessage msg_in;
        if (!msg_in.ParseFromArray(reply->first.data(), static_cast<int>(reply->first.size()))) {
            return;
        }
        if (msg_in.union_case() != hbb::RendezvousMessage::kSoftwareUpdate) {
            return;
        }
        const std::string version = get_version_from_url(msg_in.software_update().url());
        if (get_version_number(version) > get_version_number(cppdesk::kVersion)) {
            std::unique_lock l(update_url_lock());
            software_update_url() = msg_in.software_update().url();
        }
    } catch (...) {
        // allow_err! parity
    }
}

}  // namespace

std::mutex& content_lock() {
    static std::mutex m;
    return m;
}

std::string& shared_content() {
    static std::string s;
    return s;
}

std::mutex& update_url_lock() {
    static std::mutex m;
    return m;
}

std::string& software_update_url() {
    static std::string s;
    return s;
}

bool valid_for_numlock(const hbb::KeyEvent& evt) {
    if (evt.union_case() == hbb::KeyEvent::kControlKey) {
        const int v = static_cast<int>(evt.control_key());
        return (v >= hbb::Numpad0 && v <= hbb::Numpad9) || v == hbb::Decimal;
    }
    return false;
}

bool valid_for_capslock(const hbb::KeyEvent& evt) {
    if (evt.union_case() == hbb::KeyEvent::kChr) {
        const uint32_t ch = evt.chr();
        return ch >= 'a' && ch <= 'z';
    }
    return false;
}

bool is_control_key(const hbb::KeyEvent& evt, hbb::ControlKey key) {
    return evt.union_case() == hbb::KeyEvent::kControlKey && evt.control_key() == key;
}

bool is_modifier(const hbb::KeyEvent& evt) {
    if (evt.union_case() != hbb::KeyEvent::kControlKey) {
        return false;
    }
    const auto v = evt.control_key();
    return v == hbb::Alt || v == hbb::Shift || v == hbb::Control || v == hbb::Meta;
}

int64_t get_time() {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    return static_cast<int64_t>(ms);
}

std::string check_port(const std::string& host, int32_t port) {
    if (host.find(':') == std::string::npos) {
        return host + ":" + std::to_string(port);
    }
    return host;
}

std::string test_if_valid_server(std::string host) {
    if (host.find(':') == std::string::npos) {
        host += ":0";
    }
    try {
        hbb_common::to_socket_addr(host);
        return "";
    } catch (const std::exception& e) {
        return e.what();
    }
}

int64_t get_version_number(const std::string& v) {
    int64_t n = 0;
    size_t start = 0;
    while (true) {
        const size_t pos = v.find('.', start);
        const std::string part =
            (pos == std::string::npos) ? v.substr(start) : v.substr(start, pos - start);
        n = n * 1000 + parse_version_part(part);
        if (pos == std::string::npos) {
            break;
        }
        start = pos + 1;
    }
    return n;
}

std::string username() {
    // fix bug of whoami
    std::string name = whoami::username();
    while (!name.empty() && name.back() == '\0') {
        name.pop_back();  // trim_end_matches('\0')
    }
    return name;
}

intptr_t run_me(const std::vector<std::string>& args) {
    const std::string cmd = process::current_exe();  // `?`
    return process::spawn(cmd, args);
}

std::optional<hbb::Message> check_clipboard(ClipboardContext& ctx,
                                            std::shared_ptr<ClipboardState> old) {
    std::string content;
    try {
        content = ctx.get_contents();
    } catch (const std::exception&) {
        return std::nullopt;
    }
    if (content.empty() || content.size() >= 2000000) {
        return std::nullopt;
    }
    std::mutex& mu = old ? old->mutex : content_lock();
    std::string& prev = old ? old->content : shared_content();
    {
        std::lock_guard<std::mutex> lock(mu);
        if (content == prev) {
            return std::nullopt;
        }
        prev = content;
    }
    const auto compressed = hbb_common::compress(
        reinterpret_cast<const uint8_t*>(content.data()), content.size(),
        hbb_common::kCompressLevel);
    const bool is_compressed = !compressed.empty() && compressed.size() < content.size();
    hbb::Message msg;
    auto* cb = msg.mutable_clipboard();
    cb->set_compress(is_compressed);
    if (is_compressed) {
        cb->set_content(compressed.data(), compressed.size());
    } else {
        cb->set_content(content.data(), content.size());
    }
    return msg;
}

void update_clipboard(const hbb::Clipboard& clipboard, std::shared_ptr<ClipboardState> old) {
    const std::vector<uint8_t> bytes =
        clipboard.compress()
            ? hbb_common::decompress(reinterpret_cast<const uint8_t*>(clipboard.content().data()),
                                     clipboard.content().size())
            : std::vector<uint8_t>(clipboard.content().begin(), clipboard.content().end());
    const std::string_view sv(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (!hbb_common::json::is_valid_utf8(sv)) {
        return;  // String::from_utf8 failed
    }
    const std::string content(sv);
    try {
        ClipboardContext ctx = ClipboardContext::create();
        std::mutex& mu = old ? old->mutex : content_lock();
        std::string& prev = old ? old->content : shared_content();
        {
            std::lock_guard<std::mutex> lock(mu);
            prev = content;
        }
        try {
            ctx.set_contents(content);
        } catch (const std::exception&) {
            // allow_err! parity.
        }
    } catch (const std::exception&) {
        // log::error!("Failed to create clipboard context: {}", err) parity.
    }
}

void test_nat_type() {
    std::thread([] {
        while (true) {
            if (test_nat_type_impl()) {
                break;  // Ok(true) parity
            }
            // Err(_) parity: silent (log::error needs the logging step).
            if (hbb_common::get_nat_type() != 0) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::seconds(12));
        }
    }).detach();
}

void test_rendezvous_server() {
    std::thread(test_rendezvous_server_impl).detach();
}

void check_software_update() {
    std::thread(check_software_update_impl).detach();
}

std::vector<float> resample_channels(const float* data, size_t len, uint32_t sample_rate0,
                                     uint32_t sample_rate, uint16_t channels) {
    if (!data || len == 0 || channels == 0 || sample_rate0 == 0 || sample_rate == 0) {
        return {};
    }
    const size_t ch = static_cast<size_t>(channels);
    const size_t frames_in = len / ch;
    const size_t frames_out =
        static_cast<size_t>((static_cast<uint64_t>(frames_in) * sample_rate) / sample_rate0);
    if (frames_in == 0 || frames_out == 0) {
        return {};
    }
    if (sample_rate0 == sample_rate) {
        return std::vector<float>(data, data + frames_in * ch);
    }
    std::vector<float> out;
    out.reserve(frames_out * ch);
    const double step = static_cast<double>(sample_rate0) / static_cast<double>(sample_rate);
    for (size_t i = 0; i < frames_out; ++i) {
        const double pos = static_cast<double>(i) * step;
        const size_t idx0 = static_cast<size_t>(pos);
        const size_t idx1 = idx0 + 1;
        const float frac = static_cast<float>(pos - static_cast<double>(idx0));
        for (size_t c = 0; c < ch; ++c) {
            const float s0 = (idx0 < frames_in) ? data[idx0 * ch + c] : 0.0f;
            const float s1 = (idx1 < frames_in) ? data[idx1 * ch + c] : 0.0f;
            out.push_back(s0 + (s1 - s0) * frac);
        }
    }
    return out;
}

#if defined(CPPDESK_MOBILE)
hbb_common::ResolvedAddr get_rendezvous_server(uint64_t /*timeout_ms*/) {
    return hbb_common::get_rendezvous_server();
}

int32_t get_nat_type(uint64_t /*timeout_ms*/) {
    return hbb_common::get_nat_type();
}
#else
hbb_common::ResolvedAddr get_rendezvous_server(uint64_t timeout_ms) {
    return ipc::get_rendezvous_server(timeout_ms);
}

int32_t get_nat_type(uint64_t timeout_ms) {
    return ipc::get_nat_type(timeout_ms);
}
#endif

}  // namespace rustdesk
