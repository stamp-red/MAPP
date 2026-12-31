#include "settings_migration.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <array>
#include <set>
#include <utility>
#include <vector>

namespace desktop {
namespace {
using KeyPair = std::pair<std::string_view, std::string_view>;
constexpr std::array<KeyPair, 6> keys{{
    {"appearance.high_contrast", "appearance.high_contrast"},
    {"appearance.theme", "appearance.theme"},
    {"project.default_history_rows", "project.history_default_rows"},
    {"shortcuts.keymap", "shortcuts.keymap"},
    {"tables.history_layout", "tables.history_layout"},
    {"tables.visible_rows", "tables.visible_rows"},
}};
constexpr qsizetype maxBytes = 1024 * 1024;
constexpr auto invalid = "Invalid legacy preferences. Original file preserved.";

bool projectId(std::string_view id) {
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}
bool whitespace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}
bool digit(char c) {
    return c >= '0' && c <= '9';
}

// The Qt object parser keeps only one occurrence of duplicate names and
// represents JSON numbers numerically. Reject ambiguous member names and
// noninteger number syntax before accepting the parsed value.
bool unambiguousStorage(const QByteArray& bytes, bool integerValues) {
    struct Frame {
        char opening;
        std::set<QString> names;
    };
    std::vector<Frame> frames;
    for (qsizetype i = 0; i < bytes.size(); ++i) {
        const char c = bytes.at(i);
        if (c == '{' || c == '[') {
            frames.push_back({c, {}});
        } else if (c == '}' || c == ']') {
            if (frames.empty() || frames.back().opening != (c == '}' ? '{' : '['))
                return false;
            frames.pop_back();
        } else if (c == '"') {
            const auto start = i;
            bool escaped = false, closed = false;
            for (++i; i < bytes.size(); ++i) {
                const auto ch = bytes.at(i);
                if (escaped)
                    escaped = false;
                else if (ch == '\\')
                    escaped = true;
                else if (ch == '"') {
                    closed = true;
                    break;
                }
            }
            if (!closed)
                return false;
            auto after = i + 1;
            while (after < bytes.size() && whitespace(bytes.at(after)))
                ++after;
            if (after < bytes.size() && bytes.at(after) == ':') {
                if (frames.empty() || frames.back().opening != '{')
                    return false;
                // Decode this one member name exactly as Qt decodes the
                // enclosing document, catching escaped equivalent names too.
                QJsonParseError error;
                const auto keyDoc = QJsonDocument::fromJson(
                    QByteArray("[") + bytes.mid(start, i - start + 1) + "]", &error);
                if (error.error != QJsonParseError::NoError || !keyDoc.isArray() ||
                    keyDoc.array().size() != 1 || !keyDoc.array().at(0).isString() ||
                    !frames.back().names.insert(keyDoc.array().at(0).toString()).second)
                    return false;
            }
        } else if (integerValues && (c == '-' || digit(c))) {
            if (c == '-')
                ++i;
            if (i == bytes.size() || !digit(bytes.at(i)))
                return false;
            if (bytes.at(i) == '0')
                ++i;
            else
                while (i < bytes.size() && digit(bytes.at(i)))
                    ++i;
            if (i < bytes.size()) {
                const auto ch = bytes.at(i);
                if (ch != ',' && ch != '}' && ch != ']' && !whitespace(ch))
                    return false;
            }
            --i;
        }
    }
    return frames.empty();
}

std::optional<mapp::SettingValue> decoded(const QJsonValue& v) {
    if (v.isBool())
        return v.toBool();
    if (v.isDouble() && v.toInteger(-1) == v.toDouble())
        return std::int64_t{v.toInteger()};
    if (v.isString())
        return v.toString().toStdString();
    return {};
}
} // namespace

bool strictSettingsDocument(const QByteArray& original) {
    if (original.isEmpty() || original.size() > maxBytes || original.contains('\0'))
        return false;
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(original, &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject())
        return false;
    // A newer storage schema may legitimately contain other JSON number
    // syntax. Recognize and preserve it without interpreting its values.
    // A fractional spelling that numerically rounds to v1/v2 still fails.
    const auto schema = document.object().value("schema").toInteger(-1);
    return unambiguousStorage(original, schema == 1 || schema == 2);
}

std::optional<std::string_view> currentKeyForV1(std::string_view key) {
    for (const auto& [v1, current] : keys)
        if (key == v1)
            return current;
    return {};
}
std::optional<std::string_view> v1KeyForCurrent(std::string_view key) {
    for (const auto& [v1, current] : keys)
        if (key == current)
            return v1;
    return {};
}

std::variant<QJsonObject, QString> migratePreferencesV1(const QByteArray& original,
                                                        const mapp::SettingsRegistry& registry) {
    if (!strictSettingsDocument(original))
        return QString(invalid);
    const auto root = QJsonDocument::fromJson(original).object();
    if (root.size() != 2 || !root.value("schema").isDouble() ||
        root.value("schema").toInteger(-1) != 1 || !root.value("values").isObject())
        return QString(invalid);
    QJsonObject next;
    const auto layers = root.value("values").toObject();
    for (auto layer = layers.begin(); layer != layers.end(); ++layer) {
        const auto id = layer.key().toStdString();
        if ((id != "user" && !projectId(id)) || !layer.value().isObject())
            return QString(invalid);
        const auto scope = id == "user" ? mapp::SettingScope::user : mapp::SettingScope::project;
        const auto entries = layer.value().toObject();
        QJsonObject mapped;
        for (auto entry = entries.begin(); entry != entries.end(); ++entry) {
            const auto oldKey = entry.key().toStdString();
            const auto currentKey = currentKeyForV1(oldKey);
            const auto value = decoded(entry.value());
            if (!currentKey || !value || registry.validate(*currentKey, scope, *value))
                return QString(invalid);
            const auto keyText =
                QString::fromLatin1(currentKey->data(), static_cast<qsizetype>(currentKey->size()));
            if (mapped.contains(keyText))
                return QString(invalid);
            // Explicit values, including an explicit old default, are retained.
            // Missing values are not materialized and will inherit v2 defaults.
            mapped.insert(keyText, entry.value());
        }
        if (!mapped.isEmpty())
            next.insert(layer.key(), mapped);
    }
    return QJsonObject{{"schema", 2}, {"values", next}};
}
} // namespace desktop
