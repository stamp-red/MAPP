#include "mapp/profiles.hpp"

#include "mapp/input.hpp"
#include "mapp/utf8.hpp"

#include <algorithm>
#include <map>
#include <utility>
#include <vector>

namespace mapp {
namespace {
// Keep control characters visible, including embedded NUL and literal backslashes.
std::string visible(std::string_view input, bool split = false) {
    constexpr char hex[] = "0123456789abcdef";
    std::string out;
    while (!input.empty()) {
        // Input is valid UTF-8. Keep separators and direction controls from
        // changing the layout of text and its occurrence count in a widget.
        const auto width = scalar_width(input);
        if (width > 1) {
            const auto scalar = input.substr(0, width);
            input.remove_prefix(width);
            unsigned cp = static_cast<unsigned char>(scalar.front()) & (0x7f >> width);
            for (char byte : scalar.substr(1))
                cp = (cp << 6) | (byte & 63);
            if (cp <= 0xa0 || cp == 0x061c || cp == 0x200e || cp == 0x200f ||
                (cp >= 0x2028 && cp <= 0x202e) || (cp >= 0x2066 && cp <= 0x2069) || cp == 0xfeff) {
                out += "\\u";
                for (auto shift : {12, 8, 4, 0})
                    out += hex[(cp >> shift) & 15];
            } else {
                out += scalar;
            }
            continue;
        }
        auto c = static_cast<unsigned char>(input.front());
        input.remove_prefix(1);
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += split ? "\\n\n" : "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (c < 32 || c == 127) {
                out += "\\u00";
                out += hex[c / 16];
                out += hex[c % 16];
            } else {
                out += static_cast<char>(c);
            }
        }
    }
    return out;
}

using Counts = std::map<std::string, std::size_t>;
Counts distinct(Side side, std::string_view text) {
    auto parsed = parse_lines(side, text);
    if (const auto* error = std::get_if<InputFailure>(&parsed))
        throw error->reason == InputError::invalid_utf8 ? ProfileError::invalid_text
                                                        : ProfileError::limit;
    Counts counts;
    for (auto& line : *std::get<Source>(parsed))
        ++counts[std::move(line.text)];
    return counts;
}

std::string list(const Counts& counts) {
    std::string out;
    for (const auto& [line, count] : counts) {
        if (!out.empty())
            out += '\n';
        out += line.empty() ? "\"\"" : visible(line);
        out += " × " + std::to_string(count);
    }
    return out;
}

// An object stores children in decoded key order. An array keeps source order.
// Scalar tokens include quotes for strings, so a number cannot equal a string.
struct JsonValue {
    enum class Kind { scalar, object, array };
    Kind kind;
    std::string token;
    std::string name;
    std::vector<JsonValue> children;

    explicit JsonValue(Kind type) : kind(type) {}
    explicit JsonValue(std::string text) : kind(Kind::scalar), token(std::move(text)) {}

    void append(std::string& out) const {
        if (kind == Kind::scalar) {
            out += token;
            return;
        }
        const bool object = kind == Kind::object;
        out += object ? '{' : '[';
        for (std::size_t i = 0; i < children.size(); ++i) {
            if (i)
                out += ',';
            if (object)
                out += '"' + visible(children[i].name) + "\":";
            children[i].append(out);
        }
        out += object ? '}' : ']';
    }
};

std::string member_step(const std::string& key) {
    return "[\"" + visible(key) + "\"]";
}

JsonDisplay display(const JsonValue& item, std::string step) {
    using enum JsonValue::Kind;
    if (item.kind == scalar)
        return {std::move(step), item.token, {}};
    JsonDisplay out{std::move(step), item.kind == object ? "{}" : "[]", {}};
    out.children.reserve(item.children.size());
    for (std::size_t i = 0; i < item.children.size(); ++i) {
        const auto& child = item.children[i];
        out.children.push_back(display(child, item.kind == object ? member_step(child.name)
                                                                  : '[' + std::to_string(i) + ']'));
    }
    return out;
}

// Traverse the union of keys (or indices) in the same order in either direction.
// A missing child is a difference at that child's path, even for JSON null.
bool differs(const JsonValue& a, const JsonValue& b, std::string& path) {
    if (a.kind != b.kind || a.token != b.token)
        return true;
    const auto base = path.size();
    for (std::size_t i = 0; i < std::max(a.children.size(), b.children.size()); ++i) {
        const auto* x = i < a.children.size() ? &a.children[i] : nullptr;
        const auto* y = i < b.children.size() ? &b.children[i] : nullptr;
        if (a.kind == JsonValue::Kind::object) {
            const auto& key = !x ? y->name : !y ? x->name : std::min(x->name, y->name);
            path += member_step(key);
        } else {
            path += '[' + std::to_string(i) + ']';
        }
        if (!x || !y || x->name != y->name || differs(*x, *y, path))
            return true;
        path.resize(base);
    }
    return false;
}

// Bounded, in-memory JSON projection. Decode names before insertion so a map
// cannot silently discard a duplicate. No number passes through floating point.
class JsonValues {
    std::string_view rest;
    std::size_t values = 0;

    [[noreturn]] static void invalid() {
        throw ProfileError::invalid_json;
    }
    bool take(char c) {
        if (!rest.starts_with(c))
            return false;
        rest.remove_prefix(1);
        return true;
    }
    void spaces() {
        rest.remove_prefix(std::min(rest.size(), rest.find_first_not_of(" \n\r\t")));
    }

    unsigned unit() {
        unsigned u = 0;
        for (int i = 0; i < 4; ++i) {
            if (rest.empty())
                invalid();
            char c = rest.front();
            rest.remove_prefix(1);
            u *= 16;
            if (c >= '0' && c <= '9')
                u += c - '0';
            else if (c >= 'a' && c <= 'f')
                u += c - 'a' + 10;
            else if (c >= 'A' && c <= 'F')
                u += c - 'A' + 10;
            else
                invalid();
        }
        return u;
    }

    void unicode(std::string& out) {
        unsigned cp = unit();
        if (cp >= 0xd800 && cp <= 0xdbff) {
            if (!take('\\') || !take('u'))
                invalid();
            unsigned low = unit();
            if (low < 0xdc00 || low > 0xdfff)
                invalid();
            cp = 0x10000 + (cp - 0xd800) * 1024 + low - 0xdc00;
        } else if (cp >= 0xdc00 && cp <= 0xdfff) {
            invalid();
        }
        auto byte = [&](unsigned b) { out += static_cast<char>(b); };
        if (cp < 128) {
            byte(cp);
            return;
        }
        if (cp >= 0x10000) {
            byte(0xf0 | (cp >> 18));
            byte(0x80 | ((cp >> 12) & 63));
        } else if (cp >= 0x800) {
            byte(0xe0 | (cp >> 12));
        } else {
            byte(0xc0 | (cp >> 6));
        }
        if (cp >= 0x800)
            byte(0x80 | ((cp >> 6) & 63));
        byte(0x80 | (cp & 63));
    }
    std::string string() {
        if (!take('"'))
            invalid();
        std::string out;
        while (!take('"')) {
            if (rest.empty() || static_cast<unsigned char>(rest.front()) < 32)
                invalid();
            if (!take('\\')) {
                out += rest.front();
                rest.remove_prefix(1);
            } else if (take('u')) {
                unicode(out);
            } else {
                constexpr std::string_view escapes = "\"\\/bfnrt";
                constexpr std::string_view decoded = "\"\\/\b\f\n\r\t";
                if (rest.empty())
                    invalid();
                auto i = escapes.find(rest.front());
                if (i == escapes.npos)
                    invalid();
                out += decoded[i];
                rest.remove_prefix(1);
            }
        }
        return out;
    }

    std::string_view takeDigits() {
        const auto end = std::min(rest.size(), rest.find_first_not_of("0123456789"));
        if (!end)
            invalid();
        const auto digits = rest.substr(0, end);
        rest.remove_prefix(end);
        return digits;
    }

    std::string integer() {
        const bool negative = take('-');
        const auto digits = takeDigits();
        if (digits.size() > 1 && digits.starts_with('0'))
            invalid();
        // Recognize the entire token before reporting an unsupported number.
        const bool fraction = take('.');
        if (fraction)
            takeDigits();
        const bool exponent = take('e') || take('E');
        if (exponent) {
            if (!take('+'))
                take('-');
            takeDigits();
        }
        if (!rest.empty() && rest.find_first_of(" \n\r\t,]}") != 0)
            invalid();
        // Canonical decimal magnitudes have no leading zeros. Check the asymmetric
        // signed 64-bit bounds by length and digit order without rounding.
        const std::string_view limit = negative ? "9223372036854775808" : "9223372036854775807";
        if (fraction || exponent || digits.size() > limit.size() ||
            (digits.size() == limit.size() && digits > limit))
            throw ProfileError::unsupported_number;
        return (negative && digits != "0" ? "-" : "") + std::string(digits);
    }

    JsonValue value(unsigned depth) {
        if (++values > 65536 || depth > 32)
            throw ProfileError::limit;
        spaces();
        if (rest.starts_with('"'))
            return JsonValue('"' + visible(string()) + '"');
        if (take('{')) {
            std::map<std::string, JsonValue> members;
            spaces();
            if (!take('}')) {
                do {
                    spaces();
                    auto [it, inserted] = members.try_emplace(string(), JsonValue::Kind::scalar);
                    if (!inserted)
                        throw ProfileError::duplicate_key;
                    spaces();
                    if (!take(':'))
                        invalid();
                    it->second = value(depth + 1);
                    spaces();
                } while (take(','));
                if (!take('}'))
                    invalid();
            }
            JsonValue out(JsonValue::Kind::object);
            out.children.reserve(members.size());
            for (auto& [key, item] : members) {
                item.name = key;
                out.children.push_back(std::move(item));
            }
            return out;
        }
        if (take('[')) {
            spaces();
            JsonValue out(JsonValue::Kind::array);
            if (!take(']')) {
                do {
                    out.children.push_back(value(depth + 1));
                    spaces();
                } while (take(','));
                if (!take(']'))
                    invalid();
            }
            return out;
        }
        for (std::string_view word : {"null", "true", "false"}) {
            if (rest.starts_with(word)) {
                rest.remove_prefix(word.size());
                return JsonValue(std::string(word));
            }
        }
        return JsonValue(integer());
    }

  public:
    explicit JsonValues(std::string_view text) : rest(text) {}
    JsonValue read() {
        auto out = value(0);
        spaces();
        if (!rest.empty())
            invalid();
        return out;
    }
    std::size_t count() const {
        return values;
    }
};

void validate(std::string_view input) {
    if (input.size() > 1024 * 1024)
        throw ProfileError::limit;
    while (!input.empty()) {
        auto n = scalar_width(input);
        if (!n)
            throw ProfileError::invalid_text;
        input.remove_prefix(n);
    }
}
} // namespace

std::variant<JsonDisplay, ProfileError> display_json(std::string_view input) {
    try {
        validate(input);
        return display(JsonValues(input).read(), "$");
    } catch (ProfileError reason) {
        return reason;
    }
}

ValueResult compare_values(ValueProfile profile, std::string_view before, std::string_view after) {
    Side side = Side::left;
    try {
        validate(before);
        side = Side::right;
        validate(after);
        side = Side::left;
        if (profile == ValueProfile::preserved)
            return ValueView{before == after, visible(before, true), visible(after, true),
                             before.size(), after.size()};
        if (profile == ValueProfile::distinct) {
            auto a = distinct(side, before);
            side = Side::right;
            auto b = distinct(side, after);
            bool same = a.size() == b.size() &&
                        std::equal(a.begin(), a.end(), b.begin(),
                                   [](const auto& x, const auto& y) { return x.first == y.first; });
            return ValueView{same, list(a), list(b), a.size(), b.size()};
        }
        JsonValues a(before), b(after);
        auto left = a.read();
        side = Side::right;
        auto right = b.read();
        // Validate both complete inputs before offering any path or verdict.
        std::string path = "$";
        const bool same = !differs(left, right, path);
        if (same)
            path.clear();
        ValueView view{same, {}, {}, a.count(), b.count(), std::move(path)};
        left.append(view.before);
        right.append(view.after);
        return view;
    } catch (ProfileError reason) {
        return ProfileFailure{side, reason};
    }
}
} // namespace mapp
