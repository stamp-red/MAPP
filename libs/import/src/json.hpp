#pragma once

#include "mapp/har.hpp"
#include "mapp/utf8.hpp"

#include <istream>
#include <set>
#include <stop_token>
#include <string_view>

namespace mapp::har::detail {
// Forward-only reader. Bound discarded subtrees as well as selected values.
class Json {
    std::istream& in;
    std::size_t limit;
    std::size_t consumed = 0;
    unsigned depth = 0;
    std::stop_token stop;

    static constexpr int eof = std::char_traits<char>::eof();
    [[noreturn]] static void invalid() {
        throw ArchiveError::malformed;
    }

    int peek() {
        if ((consumed & 4095u) == 0 && stop.stop_requested()) {
            throw ArchiveError::cancelled;
        }
        const auto c = in.peek();
        if (in.bad() || (in.fail() && !in.eof())) {
            throw ArchiveError::read_failure;
        }
        if (c != eof && consumed == limit) {
            throw ArchiveError::limit;
        }
        return c;
    }

    char take() {
        if (peek() == eof) {
            invalid();
        }
        ++consumed;
        const auto c = in.get();
        if (c == eof) {
            throw ArchiveError::read_failure;
        }
        return static_cast<char>(c);
    }

    void expect(char c) {
        if (take() != c) {
            invalid();
        }
    }

    void enter(char delimiter) {
        if (++depth > 32) {
            throw ArchiveError::limit;
        }
        expect(delimiter);
    }

    unsigned code_unit() {
        unsigned value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = take();
            value *= 16;
            if (c >= '0' && c <= '9') {
                value += c - '0';
            } else if (c >= 'a' && c <= 'f') {
                value += c - 'a' + 10;
            } else if (c >= 'A' && c <= 'F') {
                value += c - 'A' + 10;
            } else {
                invalid();
            }
        }
        return value;
    }

    void escape(std::string& value) {
        constexpr std::string_view names = "\"\\/bfnrt";
        constexpr std::string_view decoded = "\"\\/\b\f\n\r\t";
        const auto code = take();
        if (auto i = names.find(code); i != names.npos) {
            value += decoded[i];
            return;
        }
        if (code != 'u') {
            invalid();
        }
        auto cp = code_unit();
        if (cp >= 0xd800 && cp <= 0xdbff) {
            expect('\\');
            expect('u');
            auto low = code_unit();
            if (low < 0xdc00 || low > 0xdfff) {
                invalid();
            }
            cp = 0x10000 + ((cp - 0xd800) << 10) + low - 0xdc00;
        } else if (cp >= 0xdc00 && cp <= 0xdfff) {
            invalid();
        }
        auto append = [&](unsigned byte) { value += static_cast<char>(byte); };
        if (cp < 0x80) {
            append(cp);
        } else {
            if (cp < 0x800) {
                append(0xc0 | (cp >> 6));
            } else {
                if (cp < 0x10000) {
                    append(0xe0 | (cp >> 12));
                } else {
                    append(0xf0 | (cp >> 18));
                    append(0x80 | ((cp >> 12) & 63));
                }
                append(0x80 | ((cp >> 6) & 63));
            }
            append(0x80 | (cp & 63));
        }
    }

  public:
    Json(std::istream& stream, std::size_t bytes, std::stop_token cancellation = {})
        : in(stream), limit(bytes), stop(cancellation) {}
    std::size_t position() const {
        return consumed;
    }

    int next() {
        while (true) {
            const auto c = peek();
            if (c != ' ' && c != '\n' && c != '\r' && c != '\t') {
                return c;
            }
            take();
        }
    }

    std::string string() {
        expect('"');
        std::string value;
        while (true) {
            const char c = take();
            if (c == '"') {
                break;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                invalid();
            }
            if (c == '\\') {
                escape(value);
            } else {
                value += c;
            }
            if (value.size() > 2 * 1024 * 1024) {
                throw ArchiveError::limit;
            }
        }
        std::string_view remaining(value);
        while (!remaining.empty()) {
            const auto width = scalar_width(remaining);
            if (!width) {
                invalid();
            }
            remaining.remove_prefix(width);
        }
        return value;
    }

    std::string number() {
        std::string value;
        auto consume = [&] {
            if (value.size() == 128) {
                throw ArchiveError::limit;
            }
            value += take();
        };
        auto digits = [&] {
            const auto start = value.size();
            while (peek() >= '0' && peek() <= '9') {
                consume();
            }
            if (start == value.size()) {
                invalid();
            }
        };
        if (peek() == '-') {
            consume();
        }
        if (peek() == '0') {
            consume();
        } else {
            digits();
        }
        if (peek() == '.') {
            consume();
            digits();
        }
        if (peek() == 'e' || peek() == 'E') {
            consume();
            if (peek() == '+' || peek() == '-') {
                consume();
            }
            digits();
        }
        return value;
    }

    template <class Member> void object(Member member) {
        enter('{');
        std::set<std::string> keys;
        if (next() != '}') {
            while (true) {
                if (keys.size() >= 4096) {
                    throw ArchiveError::limit;
                }
                auto key = string();
                if (key.size() > 256) {
                    throw ArchiveError::limit;
                }
                if (!keys.insert(key).second) {
                    invalid();
                }
                next();
                expect(':');
                next();
                member(key);
                if (next() != ',') {
                    break;
                }
                take();
                next();
            }
        }
        expect('}');
        --depth;
    }

    template <class Item> void array(Item item) {
        enter('[');
        if (next() != ']') {
            while (true) {
                item();
                if (next() != ',') {
                    break;
                }
                take();
                next();
            }
        }
        expect(']');
        --depth;
    }

    void skip() {
        switch (next()) {
        case '{':
            return object([&](const auto&) { skip(); });
        case '[':
            return array([&] { skip(); });
        case '"':
            string();
            return;
        case 't':
        case 'f':
        case 'n': {
            const auto c = peek();
            const std::string_view word = c == 't' ? "true" : c == 'f' ? "false" : "null";
            for (char letter : word) {
                expect(letter);
            }
            return;
        }
        default:
            number();
        }
    }
};
} // namespace mapp::har::detail
