// SPDX-License-Identifier: AGPL-3.0-only
#include <rustdesk/custom_server.hpp>

#include <sodium.h>

#include <algorithm>
#include <cctype>
#include <optional>
#include <vector>

namespace rustdesk {
namespace {

const unsigned char kPk[32] = {88, 168, 68, 104, 60, 5, 163, 198, 165, 38, 12, 85, 114,
                               203, 96, 163, 70, 48, 0, 131, 57, 12, 46, 129, 83, 17,
                               84, 193, 119, 197, 130, 103};

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

bool b64_decode(const std::string& in, std::vector<unsigned char>& out) {
    out.resize(in.size() * 3 / 4 + 8);
    size_t olen = 0;
    if (sodium_base642bin(out.data(), out.size(), in.c_str(), in.size(), nullptr, &olen, nullptr,
                          sodium_base64_VARIANT_URLSAFE) == 0 ||
        sodium_base642bin(out.data(), out.size(), in.c_str(), in.size(), nullptr, &olen, nullptr,
                          sodium_base64_VARIANT_URLSAFE_NO_PADDING) == 0) {
        out.resize(olen);
        return true;
    }
    return false;
}

std::optional<std::string> json_string(const std::string& s, size_t& i) {
    if (i >= s.size() || s[i] != '"') return std::nullopt;
    ++i;
    std::string out;
    while (i < s.size()) {
        char c = s[i++];
        if (c == '"') return out;
        if (c == '\\' && i < s.size()) {
            char e = s[i++];
            out += e == 'n' ? '\n' : e == 't' ? '\t' : e;
        } else {
            out += c;
        }
    }
    return std::nullopt;
}

std::optional<CustomServer> parse_json(const std::string& s) {
    size_t i = 0;
    auto ws = [&] { while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i; };
    ws();
    if (i >= s.size() || s[i] != '{') return std::nullopt;
    ++i;
    CustomServer c;
    while (true) {
        ws();
        if (i < s.size() && s[i] == '}') return c;
        auto key = json_string(s, i);
        if (!key) return std::nullopt;
        ws();
        if (i >= s.size() || s[i] != ':') return std::nullopt;
        ++i;
        ws();
        auto val = json_string(s, i);
        if (!val) return std::nullopt;
        if (*key == "key") c.key = *val;
        else if (*key == "host") c.host = *val;
        else if (*key == "api") c.api = *val;
        else if (*key == "relay") c.relay = *val;
        ws();
        if (i < s.size() && s[i] == ',') { ++i; continue; }
        if (i < s.size() && s[i] == '}') return c;
        return std::nullopt;
    }
}

std::optional<CustomServer> decode_payload(const std::string& raw) {
    const std::string rev(raw.rbegin(), raw.rend());
    std::vector<unsigned char> data;
    if (!b64_decode(trim(rev), data)) return std::nullopt;
    const std::string as_str(reinterpret_cast<const char*>(data.data()), data.size());
    if (auto c = parse_json(as_str)) return c;
    if (data.size() > crypto_sign_BYTES) {
        const unsigned char* sig = data.data();
        const unsigned char* msg = data.data() + crypto_sign_BYTES;
        const size_t msg_len = data.size() - crypto_sign_BYTES;
        if (crypto_sign_verify_detached(sig, msg, msg_len, kPk) == 0) {
            return parse_json(std::string(reinterpret_cast<const char*>(msg), msg_len));
        }
    }
    return std::nullopt;
}

}  // namespace

CustomServer get_custom_server_from_string(const std::string& input) {
    std::string s = input;
    std::string ls = lower(s);
    if (ls.size() >= 8 && ls.rfind(".exe.exe") == ls.size() - 8) {
        s.resize(s.size() - 8);
    } else if (ls.size() >= 4 && ls.rfind(".exe") == ls.size() - 4) {
        s.resize(s.size() - 4);
    }
    ls = lower(s);
    if (ls.find("host=") != std::string::npos) {
        const std::string stripped = s.substr(ls.find("host="));
        CustomServer c;
        size_t start = 0;
        while (start <= stripped.size()) {
            const size_t comma = stripped.find(',', start);
            const std::string el = trim(stripped.substr(start, comma == std::string::npos
                                                                   ? std::string::npos
                                                                   : comma - start));
            const std::string el_lower = lower(el);
            if (el_lower.rfind("host=", 0) == 0) c.host = el.substr(5);
            else if (el_lower.rfind("key=", 0) == 0) c.key = el.substr(4);
            else if (el_lower.rfind("api=", 0) == 0) c.api = el.substr(4);
            else if (el_lower.rfind("relay=", 0) == 0) c.relay = el.substr(6);
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
        return c;
    }
    auto replace_all = [](std::string& v, const std::string& from, const std::string& to) {
        for (size_t p = v.find(from); p != std::string::npos; p = v.find(from, p + to.size()))
            v.replace(p, from.size(), to);
    };
    replace_all(s, "-licensed---", "--");
    replace_all(s, "-licensed--", "--");
    replace_all(s, "-licensed-", "--");
    size_t start = 0;
    while (start <= s.size()) {
        const size_t sep = s.find("--", start);
        const std::string part = trim(s.substr(start, sep == std::string::npos ? std::string::npos
                                                                              : sep - start));
        if (auto c = decode_payload(part)) return *c;
        if (part.find('(') != std::string::npos) {
            size_t ps = 0;
            while (ps <= part.size()) {
                const size_t open = part.find('(', ps);
                const std::string sub =
                    trim(part.substr(ps, open == std::string::npos ? std::string::npos : open - ps));
                if (auto c = decode_payload(sub)) return *c;
                if (open == std::string::npos) break;
                ps = open + 1;
            }
        }
        if (sep == std::string::npos) break;
        start = sep + 2;
    }
    throw std::runtime_error("Failed to parse");
}

}  // namespace rustdesk
