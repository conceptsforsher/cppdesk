// SPDX-License-Identifier: AGPL-3.0-only
// dsl.cpp — port of libs/enigo/src/dsl.rs (1:1 with tests and parsing rules).
#include <enigo/enigo.hpp>

#include <string>
#include <vector>

namespace enigo::dsl {
namespace {

const char* error_description(ParseErrorKind k) {
    switch (k) {
        case ParseErrorKind::UnknownTag:
            return "Unknown tag";
        case ParseErrorKind::UnexpectedOpen:
            return "Unescaped open bracket ({) found inside tag name";
        case ParseErrorKind::UnmatchedOpen:
            return "Unmatched open bracket ({). No matching close (})";
        case ParseErrorKind::UnmatchedClose:
            return "Unmatched close bracket (}). No previous open ({)";
    }
    return "Parse error";
}

void flush_buf(std::vector<Token>& tokens, std::string& buffer, bool unicode) {
    if (!buffer.empty()) {
        Token tok;
        tok.kind = unicode ? TokenKind::Unicode : TokenKind::Sequence;
        tok.text = std::move(buffer);
        buffer.clear();
        tokens.push_back(std::move(tok));
    }
}

// Decode a single UTF-8 character into a Unicode code point for Key::layout.
uint32_t next_utf8_char(const std::string& s, size_t& i) {
    const unsigned char c0 = static_cast<unsigned char>(s[i]);
    if (c0 < 0x80) {
        ++i;
        return c0;
    }
    if ((c0 & 0xE0) == 0xC0 && i + 1 < s.size()) {
        uint32_t cp = (static_cast<uint32_t>(c0 & 0x1F) << 6) |
                      (static_cast<uint32_t>(static_cast<unsigned char>(s[i + 1]) & 0x3F));
        i += 2;
        return cp;
    }
    if ((c0 & 0xF0) == 0xE0 && i + 2 < s.size()) {
        uint32_t cp = (static_cast<uint32_t>(c0 & 0x0F) << 12) |
                      (static_cast<uint32_t>(static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) |
                      (static_cast<uint32_t>(static_cast<unsigned char>(s[i + 2]) & 0x3F));
        i += 3;
        return cp;
    }
    if ((c0 & 0xF8) == 0xF0 && i + 3 < s.size()) {
        uint32_t cp = (static_cast<uint32_t>(c0 & 0x07) << 18) |
                      (static_cast<uint32_t>(static_cast<unsigned char>(s[i + 1]) & 0x3F) << 12) |
                      (static_cast<uint32_t>(static_cast<unsigned char>(s[i + 2]) & 0x3F) << 6) |
                      (static_cast<uint32_t>(static_cast<unsigned char>(s[i + 3]) & 0x3F));
        i += 4;
        return cp;
    }
    ++i;
    return c0;
}

}  // namespace

ParseError::ParseError(ParseErrorKind k, std::string t)
    : std::runtime_error(error_description(k)), kind(k), tag(std::move(t)) {}

std::vector<Token> tokenize(const std::string& input) {
    bool unicode = false;
    std::vector<Token> tokens;
    std::string buffer;
    size_t i = 0;

    while (i < input.size()) {
        const char c = input[i++];
        if (c == '{') {
            if (i >= input.size()) {
                throw ParseError(ParseErrorKind::UnmatchedOpen);
            }
            char next = input[i++];
            if (next == '{') {
                buffer.push_back('{');
                continue;
            }
            flush_buf(tokens, buffer, unicode);
            std::string tag;
            char cur = next;
            while (true) {
                tag.push_back(cur);
                if (i >= input.size()) {
                    throw ParseError(ParseErrorKind::UnmatchedOpen);
                }
                const char ch = input[i++];
                if (ch == '{') {
                    if (i < input.size() && input[i] == '{') {
                        ++i;
                        cur = '{';
                    } else {
                        throw ParseError(ParseErrorKind::UnexpectedOpen);
                    }
                } else if (ch == '}') {
                    if (i < input.size() && input[i] == '}') {
                        ++i;
                        cur = '}';
                    } else {
                        break;
                    }
                } else {
                    cur = ch;
                }
            }

            if (tag == "+UNICODE") {
                unicode = true;
            } else if (tag == "-UNICODE") {
                unicode = false;
            } else if (tag == "+SHIFT") {
                tokens.push_back(Token{TokenKind::KeyDown, "", Key{KeyKind::Shift}});
            } else if (tag == "-SHIFT") {
                tokens.push_back(Token{TokenKind::KeyUp, "", Key{KeyKind::Shift}});
            } else if (tag == "+CTRL") {
                tokens.push_back(Token{TokenKind::KeyDown, "", Key{KeyKind::Control}});
            } else if (tag == "-CTRL") {
                tokens.push_back(Token{TokenKind::KeyUp, "", Key{KeyKind::Control}});
            } else if (tag == "+META") {
                tokens.push_back(Token{TokenKind::KeyDown, "", Key{KeyKind::Meta}});
            } else if (tag == "-META") {
                tokens.push_back(Token{TokenKind::KeyUp, "", Key{KeyKind::Meta}});
            } else if (tag == "+ALT") {
                tokens.push_back(Token{TokenKind::KeyDown, "", Key{KeyKind::Alt}});
            } else if (tag == "-ALT") {
                tokens.push_back(Token{TokenKind::KeyUp, "", Key{KeyKind::Alt}});
            } else {
                throw ParseError(ParseErrorKind::UnknownTag, std::move(tag));
            }
        } else if (c == '}') {
            if (i < input.size() && input[i] == '}') {
                ++i;
                buffer.push_back('}');
            } else {
                throw ParseError(ParseErrorKind::UnmatchedClose);
            }
        } else {
            buffer.push_back(c);
        }
    }

    flush_buf(tokens, buffer, unicode);
    return tokens;
}

void eval(Enigo& enigo, const std::string& input) {
    for (const auto& token : tokenize(input)) {
        switch (token.kind) {
            case TokenKind::Sequence: {
                size_t pos = 0;
                while (pos < token.text.size()) {
                    const uint32_t cp = next_utf8_char(token.text, pos);
                    enigo.key_click(Key::layout(cp));
                }
                break;
            }
            case TokenKind::Unicode:
                enigo.key_sequence(token.text);
                break;
            case TokenKind::KeyUp:
                enigo.key_up(token.key);
                break;
            case TokenKind::KeyDown:
                enigo.key_down(token.key);
                break;
        }
    }
}

}  // namespace enigo::dsl
