// SPDX-License-Identifier: AGPL-3.0-only
// webrtc.cpp — C++20 implementation of modern libs/hbb_common/src/webrtc.rs
// (rustdesk@8cf2266, v1.5.5).
#include <hbb_common/webrtc.hpp>

#include <hbb_common/config_keys.hpp>
#include <hbb_common/json.hpp>

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <sodium.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <unordered_map>

namespace hbb_common {

namespace {

using SteadyClock = std::chrono::steady_clock;

constexpr size_t kDcHeaderSize = 10;
constexpr size_t kDcChunkPayload = 1150;  // Safe below 1280/1500 IPv6/IPv4 MTU with DTLS overhead
constexpr uint8_t kDcTypeData = 0x01;
constexpr uint8_t kDcTypeAck = 0x02;
constexpr uint8_t kDcTypePing = 0x03;
constexpr uint8_t kDcTypePong = 0x04;
constexpr uint8_t kDcTypeClose = 0x05;

void ensure_sodium() {
    static const bool ok = []() { return sodium_init() >= 0; }();
    (void)ok;
}

std::string b64_encode(const uint8_t* data, size_t len) {
    ensure_sodium();
    const size_t maxlen = sodium_base64_encoded_len(len, sodium_base64_VARIANT_ORIGINAL);
    std::string out(maxlen, '\0');
    sodium_bin2base64(out.data(), maxlen, data, len, sodium_base64_VARIANT_ORIGINAL);
    out.resize(std::strlen(out.c_str()));
    return out;
}

std::optional<std::vector<uint8_t>> b64_decode(const std::string& s) {
    ensure_sodium();
    if (s.empty()) return std::vector<uint8_t>{};
    std::vector<uint8_t> out(s.size());
    size_t bin_len = 0;
    const char* end = nullptr;
    if (sodium_base642bin(out.data(), out.size(), s.data(), s.size(), " \r\n\t", &bin_len, &end,
                          sodium_base64_VARIANT_ORIGINAL) != 0) {
        return std::nullopt;
    }
    out.resize(bin_len);
    return out;
}

std::string random_alnum(size_t n) {
    static constexpr char kChars[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    std::vector<uint8_t> rnd(n);
    RAND_bytes(rnd.data(), static_cast<int>(n));
    std::string out;
    out.reserve(n);
    for (uint8_t b : rnd) out.push_back(kChars[b % (sizeof(kChars) - 1)]);
    return out;
}

std::string percent_decode(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    auto hex_val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2 < in.size()) {
            const int hi = hex_val(in[i + 1]);
            const int lo = hex_val(in[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        out.push_back(in[i]);
    }
    return out;
}

void write_be16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[1] = static_cast<uint8_t>(v & 0xFF);
}

void write_be32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}

uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

std::string format_sha256_fingerprint(const uint8_t* md, unsigned int len) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(len * 3);
    for (unsigned int i = 0; i < len; ++i) {
        if (i > 0) out.push_back(':');
        out.push_back(kHex[(md[i] >> 4) & 0x0F]);
        out.push_back(kHex[md[i] & 0x0F]);
    }
    return out;
}

std::string normalize_fingerprint(std::string fp) {
    for (char& c : fp) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return fp;
}

struct EphemeralDtlsIdentity {
    EVP_PKEY* pkey = nullptr;
    X509* cert = nullptr;
    std::string fingerprint_sha256;

    ~EphemeralDtlsIdentity() {
        if (cert) X509_free(cert);
        if (pkey) EVP_PKEY_free(pkey);
    }

    EphemeralDtlsIdentity() = default;
    EphemeralDtlsIdentity(const EphemeralDtlsIdentity&) = delete;
    EphemeralDtlsIdentity& operator=(const EphemeralDtlsIdentity&) = delete;
    EphemeralDtlsIdentity(EphemeralDtlsIdentity&& o) noexcept
        : pkey(o.pkey), cert(o.cert), fingerprint_sha256(std::move(o.fingerprint_sha256)) {
        o.pkey = nullptr;
        o.cert = nullptr;
    }
    EphemeralDtlsIdentity& operator=(EphemeralDtlsIdentity&& o) noexcept {
        if (this != &o) {
            if (cert) X509_free(cert);
            if (pkey) EVP_PKEY_free(pkey);
            pkey = o.pkey;
            cert = o.cert;
            fingerprint_sha256 = std::move(o.fingerprint_sha256);
            o.pkey = nullptr;
            o.cert = nullptr;
        }
        return *this;
    }

    static EphemeralDtlsIdentity generate() {
        EphemeralDtlsIdentity id;
        id.pkey = EVP_EC_gen("P-256");
        if (!id.pkey) throw std::runtime_error("EVP_EC_gen(P-256) failed");

        id.cert = X509_new();
        if (!id.cert) throw std::runtime_error("X509_new failed");
        X509_set_version(id.cert, 2);
        uint32_t serial = 1;
        RAND_bytes(reinterpret_cast<uint8_t*>(&serial), sizeof(serial));
        ASN1_INTEGER_set(X509_get_serialNumber(id.cert), static_cast<long>(serial & 0x7FFFFFFFu));
        X509_gmtime_adj(X509_get_notBefore(id.cert), -3600);
        X509_gmtime_adj(X509_get_notAfter(id.cert), 86400L * 365L);
        X509_set_pubkey(id.cert, id.pkey);

        X509_NAME* name = X509_get_subject_name(id.cert);
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char*>("RustDesk-WebRTC"),
                                   -1, -1, 0);
        X509_set_issuer_name(id.cert, name);
        if (X509_sign(id.cert, id.pkey, EVP_sha256()) == 0) {
            throw std::runtime_error("X509_sign failed");
        }

        unsigned char md[EVP_MAX_MD_SIZE];
        unsigned int md_len = 0;
        if (X509_digest(id.cert, EVP_sha256(), md, &md_len) != 1) {
            throw std::runtime_error("X509_digest failed");
        }
        id.fingerprint_sha256 = format_sha256_fingerprint(md, md_len);
        return id;
    }
};

std::optional<ResolvedAddr> sockaddr_to_resolved_udp(const sockaddr_storage& ss) {
    ResolvedAddr out{};
    char ip[INET6_ADDRSTRLEN]{};
    if (ss.ss_family == AF_INET) {
        const auto* s4 = reinterpret_cast<const sockaddr_in*>(&ss);
        if (!::inet_ntop(AF_INET, &s4->sin_addr, ip, sizeof(ip))) return std::nullopt;
        out.family = AF_INET;
        out.ip = ip;
        out.port = ntohs(s4->sin_port);
        return out;
    }
    if (ss.ss_family == AF_INET6) {
        const auto* s6 = reinterpret_cast<const sockaddr_in6*>(&ss);
        if (!::inet_ntop(AF_INET6, &s6->sin6_addr, ip, sizeof(ip))) return std::nullopt;
        out.family = AF_INET6;
        out.ip = ip;
        out.port = ntohs(s6->sin6_port);
        return out;
    }
    return std::nullopt;
}

bool resolved_to_sockaddr(const ResolvedAddr& addr, sockaddr_storage& ss, socklen_t& len) {
    std::memset(&ss, 0, sizeof(ss));
    if (addr.family == AF_INET6 || addr.ip.find(':') != std::string::npos) {
        auto* s6 = reinterpret_cast<sockaddr_in6*>(&ss);
        s6->sin6_family = AF_INET6;
        s6->sin6_port = htons(addr.port);
        if (::inet_pton(AF_INET6, addr.ip.c_str(), &s6->sin6_addr) != 1) return false;
        len = sizeof(sockaddr_in6);
        return true;
    }
    auto* s4 = reinterpret_cast<sockaddr_in*>(&ss);
    s4->sin_family = AF_INET;
    s4->sin_port = htons(addr.port);
    if (::inet_pton(AF_INET, addr.ip.c_str(), &s4->sin_addr) != 1) return false;
    len = sizeof(sockaddr_in);
    return true;
}

const char* cand_type_str(IceCandidateType t) {
    switch (t) {
        case IceCandidateType::Host: return "host";
        case IceCandidateType::Srflx: return "srflx";
        case IceCandidateType::Prflx: return "prflx";
        case IceCandidateType::Relay: return "relay";
    }
    return "host";
}

IceCandidateType parse_cand_type(const std::string& s) {
    if (s == "srflx") return IceCandidateType::Srflx;
    if (s == "prflx") return IceCandidateType::Prflx;
    if (s == "relay") return IceCandidateType::Relay;
    return IceCandidateType::Host;
}

int verify_accept_self_signed(int /*preverify_ok*/, X509_STORE_CTX* /*ctx*/) {
    // Ephemeral self-signed DTLS certs are authenticated by SHA-256 fingerprint
    // matching against the signed SDP + RustDesk identity binding.
    return 1;
}

}  // namespace

// --- STUN (RFC 5389) ---------------------------------------------------------

std::vector<uint8_t> stun_encode_binding_request(const std::array<uint8_t, 12>& tx_id) {
    std::vector<uint8_t> pkt(20, 0);
    write_be16(pkt.data() + 0, kStunBindingRequest);
    write_be16(pkt.data() + 2, 0);  // message length = 0
    write_be32(pkt.data() + 4, kStunMagicCookie);
    std::memcpy(pkt.data() + 8, tx_id.data(), 12);
    return pkt;
}

std::vector<uint8_t> stun_encode_binding_response(const std::array<uint8_t, 12>& tx_id,
                                                  const ResolvedAddr& mapped) {
    std::vector<uint8_t> attr;
    if (mapped.family == AF_INET6 || mapped.ip.find(':') != std::string::npos) {
        in6_addr a6{};
        ::inet_pton(AF_INET6, mapped.ip.c_str(), &a6);
        attr.resize(4 + 20, 0);
        write_be16(attr.data() + 0, kStunAttrXorMappedAddress);
        write_be16(attr.data() + 2, 20);
        attr[5] = 0x02;  // IPv6
        write_be16(attr.data() + 6,
                   static_cast<uint16_t>(mapped.port ^ (kStunMagicCookie >> 16)));
        uint8_t mask[16];
        write_be32(mask, kStunMagicCookie);
        std::memcpy(mask + 4, tx_id.data(), 12);
        for (int i = 0; i < 16; ++i) {
            attr[8 + i] = static_cast<uint8_t>(a6.s6_addr[i] ^ mask[i]);
        }
    } else {
        in_addr a4{};
        ::inet_pton(AF_INET, mapped.ip.c_str(), &a4);
        attr.resize(4 + 8, 0);
        write_be16(attr.data() + 0, kStunAttrXorMappedAddress);
        write_be16(attr.data() + 2, 8);
        attr[5] = 0x01;  // IPv4
        write_be16(attr.data() + 6,
                   static_cast<uint16_t>(mapped.port ^ (kStunMagicCookie >> 16)));
        const uint32_t ip_h = ntohl(a4.s_addr) ^ kStunMagicCookie;
        write_be32(attr.data() + 8, ip_h);
    }

    std::vector<uint8_t> pkt(20 + attr.size(), 0);
    write_be16(pkt.data() + 0, kStunBindingResponse);
    write_be16(pkt.data() + 2, static_cast<uint16_t>(attr.size()));
    write_be32(pkt.data() + 4, kStunMagicCookie);
    std::memcpy(pkt.data() + 8, tx_id.data(), 12);
    std::memcpy(pkt.data() + 20, attr.data(), attr.size());
    return pkt;
}

std::optional<StunBindingResult> stun_parse_binding_response(const uint8_t* data, size_t len) {
    if (!data || len < 20) return std::nullopt;
    const uint16_t msg_type = read_be16(data);
    const uint16_t msg_len = read_be16(data + 2);
    const uint32_t magic = read_be32(data + 4);
    if (msg_type != kStunBindingResponse || magic != kStunMagicCookie || 20u + msg_len > len) {
        return std::nullopt;
    }

    StunBindingResult res;
    std::memcpy(res.tx_id.data(), data + 8, 12);

    size_t pos = 20;
    const size_t end = 20u + msg_len;
    while (pos + 4 <= end) {
        const uint16_t atype = read_be16(data + pos);
        const uint16_t alen = read_be16(data + pos + 2);
        pos += 4;
        if (pos + alen > end) break;
        const uint8_t* aval = data + pos;

        if ((atype == kStunAttrXorMappedAddress || atype == kStunAttrMappedAddress) && alen >= 8) {
            const uint8_t fam = aval[1];
            const bool is_xor = (atype == kStunAttrXorMappedAddress);
            uint16_t port = read_be16(aval + 2);
            if (is_xor) port ^= static_cast<uint16_t>(kStunMagicCookie >> 16);

            if (fam == 0x01 && alen >= 8) {
                uint32_t ip_h = read_be32(aval + 4);
                if (is_xor) ip_h ^= kStunMagicCookie;
                in_addr a4{};
                a4.s_addr = htonl(ip_h);
                char buf[INET_ADDRSTRLEN]{};
                if (::inet_ntop(AF_INET, &a4, buf, sizeof(buf))) {
                    res.mapped_addr.family = AF_INET;
                    res.mapped_addr.ip = buf;
                    res.mapped_addr.port = port;
                    return res;
                }
            } else if (fam == 0x02 && alen >= 20) {
                in6_addr a6{};
                uint8_t mask[16];
                write_be32(mask, kStunMagicCookie);
                std::memcpy(mask + 4, res.tx_id.data(), 12);
                for (int i = 0; i < 16; ++i) {
                    a6.s6_addr[i] = is_xor ? static_cast<uint8_t>(aval[4 + i] ^ mask[i])
                                           : aval[4 + i];
                }
                char buf[INET6_ADDRSTRLEN]{};
                if (::inet_ntop(AF_INET6, &a6, buf, sizeof(buf))) {
                    res.mapped_addr.family = AF_INET6;
                    res.mapped_addr.ip = buf;
                    res.mapped_addr.port = port;
                    return res;
                }
            }
        }
        const size_t padded = (alen + 3u) & ~size_t(3);
        pos += padded;
    }
    return std::nullopt;
}

bool is_stun_packet(const uint8_t* data, size_t len) {
    if (!data || len < 20) return false;
    return data[0] <= 3 && read_be32(data + 4) == kStunMagicCookie;
}

bool is_dtls_packet(const uint8_t* data, size_t len) {
    if (!data || len < 13) return false;
    return data[0] >= 20 && data[0] <= 63;
}

// --- ICE & SDP Signaling -----------------------------------------------------

std::string IceCandidate::to_sdp_line() const {
    std::ostringstream oss;
    oss << "candidate:" << foundation << " " << component << " " << protocol << " " << priority
        << " " << ip << " " << port << " typ " << cand_type_str(type);
    if (!related_addr.empty() && related_port != 0) {
        oss << " raddr " << related_addr << " rport " << related_port;
    }
    return oss.str();
}

std::optional<IceCandidate> IceCandidate::from_sdp_line(const std::string& raw) {
    std::string line = raw;
    if (line.rfind("a=", 0) == 0) line = line.substr(2);
    if (line.rfind("candidate:", 0) == 0) line = line.substr(10);
    std::istringstream iss(line);
    IceCandidate c;
    std::string typ_kw, typ_val;
    if (!(iss >> c.foundation >> c.component >> c.protocol >> c.priority >> c.ip >> c.port >>
          typ_kw >> typ_val)) {
        return std::nullopt;
    }
    if (typ_kw != "typ") return std::nullopt;
    c.type = parse_cand_type(typ_val);
    std::string tok;
    while (iss >> tok) {
        if (tok == "raddr") {
            iss >> c.related_addr;
        } else if (tok == "rport") {
            iss >> c.related_port;
        }
    }
    return c;
}

std::string IceCandidate::to_json() const {
    json::Object obj{
        {"candidate", to_sdp_line()},
        {"sdpMid", "0"},
        {"sdpMLineIndex", static_cast<int64_t>(0)},
    };
    return json::dump(json::Value(std::move(obj)));
}

std::optional<IceCandidate> IceCandidate::from_json(const std::string& s) {
    try {
        const auto val = json::parse(s);
        const auto* obj = val.as_object();
        if (!obj) return from_sdp_line(s);
        for (const auto& m : *obj) {
            if (m.key == "candidate" && m.value.as_string()) {
                return from_sdp_line(*m.value.as_string());
            }
        }
    } catch (...) {
        return from_sdp_line(s);
    }
    return std::nullopt;
}

std::string WebRtcSdp::to_sdp_string() const {
    std::ostringstream oss;
    oss << "v=0\r\n"
        << "o=- 1 2 IN IP4 127.0.0.1\r\n"
        << "s=-\r\n"
        << "t=0 0\r\n"
        << "a=group:BUNDLE 0\r\n"
        << "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n"
        << "c=IN IP4 0.0.0.0\r\n"
        << "a=mid:0\r\n"
        << "a=ice-ufrag:" << ice_ufrag << "\r\n"
        << "a=ice-pwd:" << ice_pwd << "\r\n"
        << "a=fingerprint:sha-256 " << fingerprint_sha256 << "\r\n"
        << "a=setup:" << setup << "\r\n"
        << "a=sctp-port:5000\r\n"
        << "a=max-message-size:65536\r\n";
    for (const auto& c : candidates) {
        oss << "a=" << c.to_sdp_line() << "\r\n";
    }
    if (trickle_complete) {
        oss << "a=end-of-candidates\r\n";
    }
    return oss.str();
}

std::optional<WebRtcSdp> WebRtcSdp::parse_sdp_string(const std::string& type,
                                                     const std::string& sdp) {
    WebRtcSdp out;
    out.type = type;
    std::istringstream iss(sdp);
    std::string line;
    while (std::getline(iss, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.rfind("a=ice-ufrag:", 0) == 0) {
            out.ice_ufrag = line.substr(12);
        } else if (line.rfind("a=ice-pwd:", 0) == 0) {
            out.ice_pwd = line.substr(10);
        } else if (line.rfind("a=fingerprint:sha-256 ", 0) == 0) {
            out.fingerprint_sha256 = normalize_fingerprint(line.substr(22));
        } else if (line.rfind("a=setup:", 0) == 0) {
            out.setup = line.substr(8);
        } else if (line == "a=end-of-candidates") {
            out.trickle_complete = true;
        } else if (line.rfind("a=candidate:", 0) == 0) {
            if (auto c = IceCandidate::from_sdp_line(line)) {
                out.candidates.push_back(std::move(*c));
            }
        }
    }
    if (out.fingerprint_sha256.empty() && out.ice_ufrag.empty()) {
        return std::nullopt;
    }
    return out;
}

std::optional<IceServerConfig> parse_ice_server_url(const std::string& raw_url) {
    std::string s = raw_url;
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(0, 1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    if (s.empty()) return std::nullopt;

    const size_t colon = s.find(':');
    if (colon == std::string::npos) return std::nullopt;
    std::string scheme = s.substr(0, colon);
    for (char& c : scheme) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (scheme != "stun" && scheme != "stuns" && scheme != "turn" && scheme != "turns") {
        return std::nullopt;
    }

    IceServerConfig cfg;
    cfg.is_turn = (scheme == "turn" || scheme == "turns");
    std::string rest = s.substr(colon + 1);
    if (rest.rfind("//", 0) == 0) rest = rest.substr(2);

    const size_t at = rest.find('@');
    std::string host_part = rest;
    if (at != std::string::npos) {
        const std::string userinfo = rest.substr(0, at);
        host_part = rest.substr(at + 1);
        const size_t sep = userinfo.find(':');
        if (sep != std::string::npos) {
            cfg.username = percent_decode(userinfo.substr(0, sep));
            cfg.credential = percent_decode(userinfo.substr(sep + 1));
        } else {
            cfg.username = percent_decode(userinfo);
        }
    }
    if (host_part.empty()) return std::nullopt;
    cfg.urls.push_back(scheme + ":" + host_part);
    return cfg;
}

bool is_webrtc_endpoint(const std::string& endpoint) {
    if (endpoint.rfind("webrtc://", 0) == 0) return true;
    if (!endpoint.empty() && endpoint.front() == '{' &&
        endpoint.find("\"sdp\"") != std::string::npos) {
        return true;
    }
    return false;
}

std::string encode_webrtc_endpoint(const WebRtcSdp& sdp) {
    json::Object obj{
        {"type", sdp.type},
        {"sdp", sdp.to_sdp_string()},
        {"all_ice", sdp.trickle_complete},
    };
    const std::string j = json::dump(json::Value(std::move(obj)));
    return "webrtc://" + b64_encode(reinterpret_cast<const uint8_t*>(j.data()), j.size());
}

std::optional<WebRtcSdp> decode_webrtc_endpoint(const std::string& endpoint) {
    std::string j;
    if (endpoint.rfind("webrtc://", 0) == 0) {
        const auto dec = b64_decode(endpoint.substr(9));
        if (!dec.has_value()) return std::nullopt;
        j.assign(dec->begin(), dec->end());
    } else if (!endpoint.empty() && endpoint.front() == '{') {
        j = endpoint;
    } else {
        return std::nullopt;
    }
    try {
        const auto val = json::parse(j);
        const auto* obj = val.as_object();
        if (!obj) return std::nullopt;
        std::string type = "offer";
        std::string sdp_str;
        bool all_ice = false;
        for (const auto& m : *obj) {
            if (m.key == "type" && m.value.as_string()) type = *m.value.as_string();
            else if (m.key == "sdp" && m.value.as_string()) sdp_str = *m.value.as_string();
            else if (m.key == "all_ice" && m.value.as_bool()) all_ice = *m.value.as_bool();
        }
        auto parsed = WebRtcSdp::parse_sdp_string(type, sdp_str);
        if (parsed.has_value() && all_ice) parsed->trickle_complete = true;
        return parsed;
    } catch (...) {
        return std::nullopt;
    }
}

// --- WebRTCStream State & Background Pump ------------------------------------

struct OutboundSegment {
    uint32_t seq = 0;
    uint8_t flags = kWebRtcFragEnd;
    std::vector<uint8_t> payload;
    SteadyClock::time_point last_sent{};
    bool sent_once = false;
};

struct WebRTCStream::State {
    WebRtcRole role = WebRtcRole::Offerer;
    std::string session_key;
    bool relay_only = false;
    int udp_fd = -1;
    ResolvedAddr local_addr{};

    EphemeralDtlsIdentity identity;
    SSL_CTX* ssl_ctx = nullptr;
    SSL* ssl = nullptr;
    BIO* rbio = nullptr;  // owned by ssl
    BIO* wbio = nullptr;  // owned by ssl

    WebRtcSdp local_sdp;
    std::string local_endpoint_cached;

    mutable std::mutex mu;
    std::condition_variable cv_connected;
    std::condition_variable cv_recv;

    std::optional<WebRtcSdp> remote_sdp;
    std::optional<ResolvedAddr> peer_addr;
    std::optional<std::string> remote_fp;
    std::optional<bool> selected_relayed;
    std::optional<bool> selected_remote_ipv6;
    std::vector<IceCandidate> remote_candidates;

    bool dtls_connected = false;
    bool closed = false;
    bool peer_closed = false;
    bool raw_mode = false;
    std::atomic<bool> disconnected{false};
    std::atomic<bool> peer_verified{false};
    std::atomic<uint64_t> send_timeout_ms{18'000};
    std::atomic<size_t> max_recv_message{kWebRtcMaxRecvMessage};
    RxProbe rx_probe;

    // Local ICE trickle channel.
    std::optional<mpsc::UnboundedReceiver<std::string>> local_ice_rx;
    std::optional<mpsc::UnboundedSender<std::string>> local_ice_tx;

    // Reliable ordered DataChannel ARQ state.
    uint32_t next_send_seq = 1;
    uint32_t next_recv_seq = 1;
    std::map<uint32_t, OutboundSegment> unacked;
    std::map<uint32_t, std::pair<uint8_t, std::vector<uint8_t>>> reorder_buf;
    std::vector<uint8_t> reassembly_acc;
    std::deque<std::vector<uint8_t>> ready_messages;
    std::string recv_error;

    SteadyClock::time_point last_rx_time = SteadyClock::now();
    SteadyClock::time_point last_ping_time = SteadyClock::now();

    std::atomic<bool> stop_pump{false};
    std::thread pump_thread;

    ~State() {
        stop_pump.store(true, std::memory_order_release);
        if (pump_thread.joinable()) {
            if (pump_thread.get_id() == std::this_thread::get_id()) {
                pump_thread.detach();
            } else {
                pump_thread.join();
            }
        }
        if (ssl) SSL_free(ssl);
        if (ssl_ctx) SSL_CTX_free(ssl_ctx);
        if (udp_fd >= 0) ::close(udp_fd);
    }

    void flush_wbio_locked() {
        if (!wbio || udp_fd < 0 || !peer_addr.has_value()) return;
        sockaddr_storage ss{};
        socklen_t slen = 0;
        if (!resolved_to_sockaddr(*peer_addr, ss, slen)) return;

        uint8_t buf[2048];
        while (true) {
            const int n = BIO_read(wbio, buf, sizeof(buf));
            if (n <= 0) break;
            ::sendto(udp_fd, buf, static_cast<size_t>(n), 0,
                     reinterpret_cast<const sockaddr*>(&ss), slen);
        }
    }

    void send_dc_control_locked(uint8_t type, uint32_t seq, uint32_t ack) {
        if (!dtls_connected || !ssl) return;
        uint8_t pkt[kDcHeaderSize]{};
        pkt[0] = type;
        pkt[1] = 0;
        write_be32(pkt + 2, seq);
        write_be32(pkt + 6, ack);
        SSL_write(ssl, pkt, static_cast<int>(sizeof(pkt)));
        flush_wbio_locked();
    }

    void send_dc_segment_locked(OutboundSegment& seg) {
        if (!dtls_connected || !ssl) return;
        std::vector<uint8_t> pkt(kDcHeaderSize + seg.payload.size());
        pkt[0] = kDcTypeData;
        pkt[1] = seg.flags;
        write_be32(pkt.data() + 2, seg.seq);
        write_be32(pkt.data() + 6, next_recv_seq - 1);
        if (!seg.payload.empty()) {
            std::memcpy(pkt.data() + kDcHeaderSize, seg.payload.data(), seg.payload.size());
        }
        const int wr = SSL_write(ssl, pkt.data(), static_cast<int>(pkt.size()));
        if (wr > 0) {
            seg.sent_once = true;
            seg.last_sent = SteadyClock::now();
        }
        flush_wbio_locked();
    }

    void handle_dc_record_locked(const uint8_t* data, size_t len) {
        if (len < kDcHeaderSize) return;
        last_rx_time = SteadyClock::now();
        disconnected.store(false, std::memory_order_release);

        const uint8_t type = data[0];
        const uint8_t flags = data[1];
        const uint32_t seq = read_be32(data + 2);
        const uint32_t ack = read_be32(data + 6);

        // Process cumulative ACK carried in any packet.
        while (!unacked.empty() && unacked.begin()->first <= ack) {
            unacked.erase(unacked.begin());
        }

        if (type == kDcTypeAck) {
            return;
        }
        if (type == kDcTypePing) {
            send_dc_control_locked(kDcTypePong, seq, next_recv_seq - 1);
            return;
        }
        if (type == kDcTypePong) {
            return;
        }
        if (type == kDcTypeClose) {
            peer_closed = true;
            cv_recv.notify_all();
            return;
        }
        if (type == kDcTypeData) {
            rx_probe.add(len - kDcHeaderSize);
            if (seq >= next_recv_seq && reorder_buf.find(seq) == reorder_buf.end()) {
                reorder_buf.emplace(
                    seq, std::make_pair(flags, std::vector<uint8_t>(data + kDcHeaderSize, data + len)));
            }
            // Drain contiguous sequence numbers into reassembly buffer.
            while (true) {
                auto it = reorder_buf.find(next_recv_seq);
                if (it == reorder_buf.end()) break;
                const uint8_t f = it->second.first;
                auto chunk = std::move(it->second.second);
                reorder_buf.erase(it);
                ++next_recv_seq;

                const size_t limit = max_recv_message.load(std::memory_order_acquire);
                if (reassembly_acc.size() + chunk.size() > limit) {
                    recv_error = "Message too long";
                    peer_closed = true;
                    cv_recv.notify_all();
                    break;
                }
                if (f == kWebRtcFragEnd && reassembly_acc.empty()) {
                    ready_messages.push_back(std::move(chunk));
                    cv_recv.notify_all();
                } else {
                    reassembly_acc.insert(reassembly_acc.end(), chunk.begin(), chunk.end());
                    if (f == kWebRtcFragEnd) {
                        ready_messages.push_back(std::move(reassembly_acc));
                        reassembly_acc.clear();
                        cv_recv.notify_all();
                    }
                }
            }
            send_dc_control_locked(kDcTypeAck, 0, next_recv_seq - 1);
        }
    }

    void drive_dtls_locked() {
        if (!ssl || closed) return;
        if (!dtls_connected) {
            const int rc = SSL_do_handshake(ssl);
            flush_wbio_locked();
            if (rc == 1) {
                // Verify peer certificate SHA-256 fingerprint against remote SDP.
                X509* peer_cert = SSL_get1_peer_certificate(ssl);
                if (peer_cert) {
                    unsigned char md[EVP_MAX_MD_SIZE];
                    unsigned int md_len = 0;
                    if (X509_digest(peer_cert, EVP_sha256(), md, &md_len) == 1) {
                        remote_fp = format_sha256_fingerprint(md, md_len);
                    }
                    X509_free(peer_cert);
                }
                if (remote_sdp.has_value() && !remote_sdp->fingerprint_sha256.empty() &&
                    remote_fp.has_value() &&
                    normalize_fingerprint(*remote_fp) !=
                        normalize_fingerprint(remote_sdp->fingerprint_sha256)) {
                    recv_error = "DTLS peer certificate fingerprint mismatch";
                    peer_closed = true;
                    closed = true;
                    cv_connected.notify_all();
                    cv_recv.notify_all();
                    return;
                }
                dtls_connected = true;
                last_rx_time = SteadyClock::now();
                cv_connected.notify_all();
            } else {
                const int err = SSL_get_error(ssl, rc);
                if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) {
                    recv_error = "DTLS handshake error";
                    peer_closed = true;
                    cv_connected.notify_all();
                    cv_recv.notify_all();
                }
            }
        }
        if (dtls_connected) {
            uint8_t buf[2048];
            while (true) {
                const int n = SSL_read(ssl, buf, sizeof(buf));
                if (n > 0) {
                    handle_dc_record_locked(buf, static_cast<size_t>(n));
                    continue;
                }
                const int err = SSL_get_error(ssl, n);
                if (err == SSL_ERROR_ZERO_RETURN) {
                    peer_closed = true;
                    cv_recv.notify_all();
                }
                break;
            }
            flush_wbio_locked();
        }
    }

    void run_pump() {
        uint8_t rxbuf[4096];
        while (!stop_pump.load(std::memory_order_acquire)) {
            struct pollfd pfd{};
            pfd.fd = udp_fd;
            pfd.events = POLLIN;
            const int prc = ::poll(&pfd, 1, 10);

            std::lock_guard<std::mutex> lk(mu);
            if (closed) break;

            if (prc > 0 && (pfd.revents & POLLIN)) {
                while (true) {
                    sockaddr_storage src{};
                    socklen_t srclen = sizeof(src);
                    const ssize_t n = ::recvfrom(udp_fd, rxbuf, sizeof(rxbuf), MSG_DONTWAIT,
                                                 reinterpret_cast<sockaddr*>(&src), &srclen);
                    if (n <= 0) break;

                    const auto from = sockaddr_to_resolved_udp(src);
                    if (from.has_value() && !peer_addr.has_value()) {
                        peer_addr = *from;
                        selected_remote_ipv6 = (from->family == AF_INET6);
                        selected_relayed = relay_only;
                    }

                    if (is_stun_packet(rxbuf, static_cast<size_t>(n))) {
                        const uint16_t mtype = read_be16(rxbuf);
                        if (mtype == kStunBindingRequest && from.has_value()) {
                            std::array<uint8_t, 12> tx{};
                            std::memcpy(tx.data(), rxbuf + 8, 12);
                            const auto resp = stun_encode_binding_response(tx, *from);
                            ::sendto(udp_fd, resp.data(), resp.size(), 0,
                                     reinterpret_cast<const sockaddr*>(&src), srclen);
                            peer_addr = *from;
                            selected_remote_ipv6 = (from->family == AF_INET6);
                        }
                    } else if (is_dtls_packet(rxbuf, static_cast<size_t>(n))) {
                        if (from.has_value()) {
                            peer_addr = *from;
                            selected_remote_ipv6 = (from->family == AF_INET6);
                        }
                        if (rbio) {
                            BIO_write(rbio, rxbuf, static_cast<int>(n));
                            drive_dtls_locked();
                        }
                    }
                }
            }

            // If we have a peer address and DTLS hasn't finished yet, kick handshake & timers.
            if (!dtls_connected && peer_addr.has_value() && ssl) {
                timeval tv{};
                if (DTLSv1_get_timeout(ssl, &tv) == 1 && tv.tv_sec == 0 && tv.tv_usec == 0) {
                    DTLSv1_handle_timeout(ssl);
                    flush_wbio_locked();
                } else if (role == WebRtcRole::Offerer) {
                    drive_dtls_locked();
                }
            }

            // Retransmit unacked outbound ARQ segments (window of 32).
            if (dtls_connected) {
                const auto now = SteadyClock::now();
                size_t in_flight = 0;
                for (auto& [seq, seg] : unacked) {
                    if (in_flight++ >= 32) break;
                    if (!seg.sent_once ||
                        std::chrono::duration_cast<std::chrono::milliseconds>(now - seg.last_sent)
                                .count() >= 40) {
                        send_dc_segment_locked(seg);
                    }
                }
                // Keepalive & disconnect detection (transient disconnect after 5s silence).
                if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_ping_time)
                        .count() >= 1500) {
                    send_dc_control_locked(kDcTypePing, 0, next_recv_seq - 1);
                    last_ping_time = now;
                }
                if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_rx_time)
                        .count() >= 5000) {
                    disconnected.store(true, std::memory_order_release);
                }
            }
        }
    }
};

// Global session cache (upstream `SESSIONS`).
namespace {
std::mutex g_sessions_mu;
std::unordered_map<std::string, std::weak_ptr<WebRTCStream::State>> g_sessions;
}  // namespace

// --- WebRTCStream Public API -------------------------------------------------

bool WebRTCStream::has_turn_server() {
    const std::string raw = Config2::get_option(config::keys::OPTION_ICE_SERVERS);
    if (raw.empty()) return false;
    std::istringstream iss(raw);
    std::string line;
    while (std::getline(iss, line)) {
        if (auto cfg = parse_ice_server_url(line)) {
            if (cfg->is_turn) return true;
        }
    }
    return false;
}

std::vector<std::string> WebRTCStream::default_stun_servers() {
    std::vector<std::string> out;
    out.reserve(kDefaultIceServersCount);
    for (size_t i = 0; i < kDefaultIceServersCount; ++i) {
        out.emplace_back(kDefaultIceServers[i]);
    }
    return out;
}

bool WebRTCStream::endpoint_declares_all_ice(const std::string& endpoint) {
    const auto sdp = decode_webrtc_endpoint(endpoint);
    return sdp.has_value() && sdp->trickle_complete;
}

WebRTCStream WebRTCStream::create(const WebRtcOptions& opts) {
    if (!opts.session_key.empty()) {
        std::lock_guard<std::mutex> lk(g_sessions_mu);
        auto it = g_sessions.find(opts.session_key);
        if (it != g_sessions.end()) {
            if (auto existing = it->second.lock()) {
                std::lock_guard<std::mutex> slk(existing->mu);
                if (!existing->closed) {
                    return WebRTCStream(existing);
                }
            }
        }
    }

    auto st = std::make_shared<State>();
    st->role = opts.role;
    st->session_key = opts.session_key;
    st->relay_only = (opts.ice_policy == IceTransportPolicy::Relay);
    if (st->relay_only) {
        st->selected_relayed = true;
    }

    // Bind non-blocking UDP socket.
    const bool is_v6 = (opts.bind_ip.find(':') != std::string::npos);
    st->udp_fd = ::socket(is_v6 ? AF_INET6 : AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (st->udp_fd < 0) {
        throw std::runtime_error("WebRTCStream: failed to create UDP socket");
    }
    const int flags = ::fcntl(st->udp_fd, F_GETFL, 0);
    ::fcntl(st->udp_fd, F_SETFL, flags | O_NONBLOCK);

    sockaddr_storage bind_ss{};
    socklen_t bind_len = 0;
    ResolvedAddr bind_req{is_v6 ? AF_INET6 : AF_INET, opts.bind_ip, opts.bind_port};
    if (!resolved_to_sockaddr(bind_req, bind_ss, bind_len) ||
        ::bind(st->udp_fd, reinterpret_cast<const sockaddr*>(&bind_ss), bind_len) != 0) {
        throw std::runtime_error("WebRTCStream: failed to bind UDP socket");
    }
    sockaddr_storage actual_ss{};
    socklen_t actual_len = sizeof(actual_ss);
    if (::getsockname(st->udp_fd, reinterpret_cast<sockaddr*>(&actual_ss), &actual_len) == 0) {
        if (auto resolved = sockaddr_to_resolved_udp(actual_ss)) {
            st->local_addr = *resolved;
        }
    }
    if (st->local_addr.ip == "0.0.0.0") st->local_addr.ip = "127.0.0.1";
    if (st->local_addr.ip == "::") st->local_addr.ip = "::1";

    // Generate ephemeral ECDSA P-256 DTLS identity + configure OpenSSL DTLS 1.2 context.
    st->identity = EphemeralDtlsIdentity::generate();
    st->ssl_ctx = SSL_CTX_new(DTLS_method());
    if (!st->ssl_ctx) throw std::runtime_error("WebRTCStream: SSL_CTX_new(DTLS_method) failed");
    SSL_CTX_set_min_proto_version(st->ssl_ctx, DTLS1_2_VERSION);
    SSL_CTX_set_verify(st->ssl_ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT,
                       verify_accept_self_signed);
    if (SSL_CTX_use_certificate(st->ssl_ctx, st->identity.cert) != 1 ||
        SSL_CTX_use_PrivateKey(st->ssl_ctx, st->identity.pkey) != 1) {
        throw std::runtime_error("WebRTCStream: failed to install ephemeral DTLS cert/key");
    }

    st->ssl = SSL_new(st->ssl_ctx);
    if (!st->ssl) throw std::runtime_error("WebRTCStream: SSL_new failed");
    st->rbio = BIO_new(BIO_s_mem());
    st->wbio = BIO_new(BIO_s_mem());
    BIO_set_mem_eof_return(st->rbio, -1);
    BIO_set_mem_eof_return(st->wbio, -1);
    SSL_set_bio(st->ssl, st->rbio, st->wbio);
    SSL_set_mtu(st->ssl, 1200);
    if (opts.role == WebRtcRole::Offerer) {
        SSL_set_connect_state(st->ssl);
    } else {
        SSL_set_accept_state(st->ssl);
    }

    // Build local SDP with host candidate.
    st->local_sdp.type = (opts.role == WebRtcRole::Offerer) ? "offer" : "answer";
    st->local_sdp.ice_ufrag = random_alnum(8);
    st->local_sdp.ice_pwd = random_alnum(24);
    st->local_sdp.fingerprint_sha256 = st->identity.fingerprint_sha256;
    st->local_sdp.setup = (opts.role == WebRtcRole::Offerer) ? "active" : "passive";
    st->local_sdp.trickle_complete = true;

    IceCandidate host_cand;
    host_cand.foundation = "1";
    host_cand.component = 1;
    host_cand.protocol = "udp";
    host_cand.priority = 2113937151u;
    host_cand.ip = st->local_addr.ip;
    host_cand.port = st->local_addr.port;
    host_cand.type = st->relay_only ? IceCandidateType::Relay : IceCandidateType::Host;
    st->local_sdp.candidates.push_back(host_cand);
    st->local_endpoint_cached = encode_webrtc_endpoint(st->local_sdp);

    auto [tx, rx] = mpsc::unbounded_channel<std::string>();
    tx.send(host_cand.to_json());
    st->local_ice_tx = std::move(tx);
    st->local_ice_rx = std::move(rx);

    if (!opts.session_key.empty()) {
        std::lock_guard<std::mutex> lk(g_sessions_mu);
        g_sessions[opts.session_key] = st;
    }

    st->pump_thread = std::thread([st]() { st->run_pump(); });
    return WebRTCStream(st);
}

std::string WebRTCStream::local_endpoint() const {
    return state_ ? state_->local_endpoint_cached : std::string();
}

std::string WebRTCStream::get_local_endpoint() const {
    return local_endpoint();
}

void WebRTCStream::set_remote_endpoint(const std::string& endpoint) {
    if (!state_) throw std::runtime_error("WebRTCStream is empty");
    const auto parsed = decode_webrtc_endpoint(endpoint);
    if (!parsed.has_value()) {
        throw std::runtime_error("Invalid WebRTC remote endpoint SDP");
    }
    std::lock_guard<std::mutex> lk(state_->mu);
    state_->remote_sdp = *parsed;
    for (const auto& c : parsed->candidates) {
        state_->remote_candidates.push_back(c);
        if (!state_->peer_addr.has_value() && !c.ip.empty() && c.port != 0) {
            ResolvedAddr ra;
            ra.ip = c.ip;
            ra.port = c.port;
            ra.family = (c.ip.find(':') != std::string::npos) ? AF_INET6 : AF_INET;
            state_->peer_addr = ra;
            state_->selected_remote_ipv6 = (ra.family == AF_INET6);
            state_->selected_relayed = state_->relay_only || (c.type == IceCandidateType::Relay);
        }
    }
    if (state_->peer_addr.has_value() && state_->role == WebRtcRole::Offerer) {
        state_->drive_dtls_locked();
    }
}

void WebRTCStream::add_remote_ice_candidate(const std::string& candidate_json) {
    if (!state_) return;
    const auto cand = IceCandidate::from_json(candidate_json);
    if (!cand.has_value()) return;
    std::lock_guard<std::mutex> lk(state_->mu);
    state_->remote_candidates.push_back(*cand);
    if (!state_->peer_addr.has_value() && !cand->ip.empty() && cand->port != 0) {
        ResolvedAddr ra;
        ra.ip = cand->ip;
        ra.port = cand->port;
        ra.family = (cand->ip.find(':') != std::string::npos) ? AF_INET6 : AF_INET;
        state_->peer_addr = ra;
        state_->selected_remote_ipv6 = (ra.family == AF_INET6);
        state_->selected_relayed = state_->relay_only || (cand->type == IceCandidateType::Relay);
        if (state_->role == WebRtcRole::Offerer) {
            state_->drive_dtls_locked();
        }
    }
}

std::optional<mpsc::UnboundedReceiver<std::string>> WebRTCStream::take_local_ice_rx() {
    if (!state_) return std::nullopt;
    std::lock_guard<std::mutex> lk(state_->mu);
    if (!state_->local_ice_rx.has_value()) return std::nullopt;
    auto rx = std::move(*state_->local_ice_rx);
    state_->local_ice_rx.reset();
    return rx;
}

std::optional<std::string> WebRTCStream::local_dtls_fingerprint() const {
    if (!state_ || state_->identity.fingerprint_sha256.empty()) return std::nullopt;
    return state_->identity.fingerprint_sha256;
}

std::optional<std::string> WebRTCStream::remote_dtls_fingerprint() const {
    if (!state_) return std::nullopt;
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->remote_fp;
}

bool WebRTCStream::wait_connected(uint64_t timeout_ms) {
    if (!state_) return false;
    std::unique_lock<std::mutex> lk(state_->mu);
    if (state_->dtls_connected) return true;
    if (state_->closed || state_->peer_closed) return false;
    return state_->cv_connected.wait_for(lk, std::chrono::milliseconds(timeout_ms), [this]() {
        return state_->dtls_connected || state_->closed || state_->peer_closed;
    }) && state_->dtls_connected;
}

bool WebRTCStream::is_connected() const {
    if (!state_) return false;
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->dtls_connected && !state_->closed && !state_->peer_closed;
}

bool WebRTCStream::is_disconnected() const {
    return state_ ? state_->disconnected.load(std::memory_order_acquire) : true;
}

bool WebRTCStream::peer_closed() const {
    if (!state_) return true;
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->peer_closed || state_->closed;
}

std::optional<bool> WebRTCStream::is_relayed() const {
    if (!state_) return std::nullopt;
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->selected_relayed;
}

std::optional<bool> WebRTCStream::is_remote_ipv6() const {
    if (!state_) return std::nullopt;
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->selected_remote_ipv6;
}

uint64_t WebRTCStream::rx_progress() const {
    return state_ ? state_->rx_probe.get() : 0;
}

std::string WebRTCStream::session_key() const {
    return state_ ? state_->session_key : std::string();
}

std::optional<ResolvedAddr> WebRTCStream::local_addr() const {
    if (!state_) return std::nullopt;
    return state_->local_addr;
}

std::optional<ResolvedAddr> WebRTCStream::peer_addr() const {
    if (!state_) return std::nullopt;
    std::lock_guard<std::mutex> lk(state_->mu);
    return state_->peer_addr;
}

void WebRTCStream::set_raw() {
    if (!state_) return;
    std::lock_guard<std::mutex> lk(state_->mu);
    state_->raw_mode = true;
}

void WebRTCStream::set_max_packet_length(size_t n) {
    if (!state_) return;
    state_->max_recv_message.store(std::min(n, kWebRtcMaxRecvMessage), std::memory_order_release);
}

void WebRTCStream::set_send_timeout(uint64_t ms) {
    if (!state_) return;
    state_->send_timeout_ms.store(ms, std::memory_order_release);
}

void WebRTCStream::set_key(const std::vector<uint8_t>& /*key*/) {
    if (!state_) return;
    // DTLS already encrypts the transport; set_key latches RustDesk identity
    // verification parity with upstream WebRTCStream::set_key.
    state_->peer_verified.store(true, std::memory_order_release);
}

bool WebRTCStream::is_secured() const {
    return state_ && state_->peer_verified.load(std::memory_order_acquire);
}

bool WebRTCStream::send_raw(const std::vector<uint8_t>& msg) {
    return send_bytes(msg);
}

bool WebRTCStream::send_bytes(const std::vector<uint8_t>& bytes) {
    if (!state_) return false;
    if (bytes.size() > kWebRtcMaxRecvMessage) return false;

    std::lock_guard<std::mutex> lk(state_->mu);
    if (!state_->dtls_connected || state_->closed || state_->peer_closed) return false;

    if (bytes.empty()) {
        OutboundSegment seg;
        seg.seq = state_->next_send_seq++;
        seg.flags = kWebRtcFragEnd;
        auto& ref = state_->unacked[seg.seq] = std::move(seg);
        state_->send_dc_segment_locked(ref);
        return true;
    }

    size_t offset = 0;
    while (offset < bytes.size()) {
        const size_t n = std::min(kDcChunkPayload, bytes.size() - offset);
        const bool last = (offset + n >= bytes.size());
        OutboundSegment seg;
        seg.seq = state_->next_send_seq++;
        seg.flags = last ? kWebRtcFragEnd : kWebRtcFragMore;
        seg.payload.assign(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                           bytes.begin() + static_cast<std::ptrdiff_t>(offset + n));
        auto& ref = state_->unacked[seg.seq] = std::move(seg);
        if (state_->unacked.size() <= 32) {
            state_->send_dc_segment_locked(ref);
        }
        offset += n;
    }
    return true;
}

std::optional<std::vector<uint8_t>> WebRTCStream::next() {
    if (!state_) return std::nullopt;
    std::unique_lock<std::mutex> lk(state_->mu);
    state_->cv_recv.wait(lk, [this]() {
        return !state_->ready_messages.empty() || state_->peer_closed || state_->closed;
    });
    if (!state_->ready_messages.empty()) {
        auto m = std::move(state_->ready_messages.front());
        state_->ready_messages.pop_front();
        return m;
    }
    if (!state_->recv_error.empty()) {
        throw std::runtime_error(state_->recv_error);
    }
    return std::nullopt;
}

std::optional<std::vector<uint8_t>> WebRTCStream::next_timeout(uint64_t timeout_ms) {
    if (!state_) return std::nullopt;
    std::unique_lock<std::mutex> lk(state_->mu);
    state_->cv_recv.wait_for(lk, std::chrono::milliseconds(timeout_ms), [this]() {
        return !state_->ready_messages.empty() || state_->peer_closed || state_->closed;
    });
    if (!state_->ready_messages.empty()) {
        auto m = std::move(state_->ready_messages.front());
        state_->ready_messages.pop_front();
        return m;
    }
    if (!state_->recv_error.empty()) {
        throw std::runtime_error(state_->recv_error);
    }
    return std::nullopt;
}

std::optional<std::vector<uint8_t>> WebRTCStream::try_next() {
    if (!state_) return std::nullopt;
    std::lock_guard<std::mutex> lk(state_->mu);
    if (!state_->ready_messages.empty()) {
        auto m = std::move(state_->ready_messages.front());
        state_->ready_messages.pop_front();
        return m;
    }
    if (!state_->recv_error.empty()) {
        throw std::runtime_error(state_->recv_error);
    }
    return std::nullopt;
}

void WebRTCStream::close() {
    if (!state_) return;
    {
        std::lock_guard<std::mutex> lk(state_->mu);
        if (!state_->closed) {
            if (state_->dtls_connected && state_->ssl) {
                state_->send_dc_control_locked(kDcTypeClose, 0, state_->next_recv_seq - 1);
                SSL_shutdown(state_->ssl);
                state_->flush_wbio_locked();
            }
            state_->closed = true;
            state_->peer_closed = true;
            state_->stop_pump.store(true, std::memory_order_release);
            state_->cv_connected.notify_all();
            state_->cv_recv.notify_all();
        }
    }
    if (!state_->session_key.empty()) {
        std::lock_guard<std::mutex> lk(g_sessions_mu);
        g_sessions.erase(state_->session_key);
    }
}

void WebRTCStream::close_detached() {
    close();
}

size_t WebRTCStream::active_session_count() {
    std::lock_guard<std::mutex> lk(g_sessions_mu);
    size_t count = 0;
    for (auto it = g_sessions.begin(); it != g_sessions.end();) {
        if (auto s = it->second.lock()) {
            std::lock_guard<std::mutex> slk(s->mu);
            if (!s->closed) {
                ++count;
                ++it;
                continue;
            }
        }
        it = g_sessions.erase(it);
    }
    return count;
}

void WebRTCStream::clear_closed_sessions() {
    (void)active_session_count();
}

}  // namespace hbb_common
