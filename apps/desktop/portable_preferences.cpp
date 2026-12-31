#include "portable_preferences.hpp"
#include "settings_migration.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>
#include <array>
#include <set>
#include <string_view>

namespace desktop {
namespace {
constexpr std::array<std::string_view, 6> allowed{
    "appearance.high_contrast", "appearance.theme",      "project.default_history_rows",
    "shortcuts.keymap",         "tables.history_layout", "tables.visible_rows"};
constexpr auto invalidDocument = "Invalid portable preferences document.";
constexpr auto invalidSelection = "Select explicit portable preferences in this scope.";
constexpr auto wrongScope = "Check the destination scope and open project.";

bool allowedKey(std::string_view key) {
    return std::find(allowed.begin(), allowed.end(), key) != allowed.end();
}
bool validScope(Scope scope, std::string_view project) {
    if (scope == Scope::user)
        return true;
    return scope == Scope::project && project.size() == 32 &&
           project.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

// Qt represents JSON numbers numerically. Reject fractional and exponent
// literals lexically before parsing so unsupported numeric syntax cannot round
// onto an accepted integer. Quoted strings (including escapes) remain inert.
bool integerTokens(const QByteArray& bytes) {
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    auto delimiter = [](char c) {
        return c == ',' || c == ']' || c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    bool quoted = false, escaped = false;
    for (qsizetype i = 0; i < bytes.size(); ++i) {
        const auto c = bytes.at(i);
        if (quoted) {
            if (escaped)
                escaped = false;
            else if (c == '\\')
                escaped = true;
            else if (c == '"')
                quoted = false;
            continue;
        }
        if (c == '"') {
            quoted = true;
        } else if (c == '-' || digit(c)) {
            if (c == '-')
                ++i;
            if (i == bytes.size() || !digit(bytes.at(i)))
                return false;
            if (bytes.at(i) == '0')
                ++i;
            else
                while (i < bytes.size() && digit(bytes.at(i)))
                    ++i;
            if (i < bytes.size() && !delimiter(bytes.at(i)))
                return false;
            --i;
        }
    }
    return true; // QJsonDocument validates the complete JSON syntax.
}

std::optional<Value> decode(const QJsonValue& v) {
    if (v.isBool())
        return v.toBool();
    if (v.isDouble() && v.toInteger(-1) == v.toDouble())
        return std::int64_t{v.toInteger()};
    if (v.isString())
        return v.toString().toStdString();
    return {};
}
QJsonValue encode(const Value& v) {
    if (auto b = std::get_if<bool>(&v))
        return *b;
    if (auto n = std::get_if<std::int64_t>(&v))
        return qint64(*n);
    return QString::fromStdString(std::get<std::string>(v));
}
} // namespace

std::vector<std::string> portablePreferenceKeys(const Preferences& prefs, Scope scope) {
    std::vector<std::string> result;
    for (const auto wire : allowed) {
        const auto key = currentKeyForV1(wire);
        if (!key)
            continue;
        const auto* def = prefs.registry.find(*key);
        if (def && !prefs.registry.validate(*key, scope, def->default_value))
            result.emplace_back(*key);
    }
    return result;
}

std::variant<QByteArray, QString>
exportPortablePreferences(const Preferences& prefs, Scope scope, const std::string& project,
                          const std::vector<std::string>& selected) {
    if (!prefs.warning().isEmpty())
        return prefs.warning();
    if (!validScope(scope, project) || selected.empty() || selected.size() > allowed.size())
        return QString(invalidSelection);
    const std::set<std::string> keys(selected.begin(), selected.end());
    if (keys.size() != selected.size())
        return QString(invalidSelection);
    QJsonArray entries;
    for (const auto& key : keys) {
        const auto wire = v1KeyForCurrent(key);
        if (!wire || !allowedKey(*wire))
            return QString(invalidSelection);
        const auto value = prefs.stored(key, scope, project);
        if (!value || prefs.registry.validate(key, scope, *value))
            return QString(invalidSelection);
        entries.append(
            QJsonArray{QString::fromLatin1(wire->data(), static_cast<qsizetype>(wire->size())),
                       encode(*value)});
    }
    // The tuple schema has no object members, anonymous metadata or source IDs.
    const QJsonArray root{QStringLiteral("mapp-preferences"), 1, entries};
    auto data = QJsonDocument(root).toJson(QJsonDocument::Compact);
    if (data.size() > portablePreferencesLimit)
        return QString(invalidSelection);
    return data;
}

std::variant<PortableImportPreview, QString>
previewPortablePreferences(const Preferences& prefs, const QByteArray& bytes, Scope destination,
                           const std::string& currentProject) {
    if (!prefs.warning().isEmpty())
        return prefs.warning();
    if (!validScope(destination, currentProject))
        return QString(wrongScope);
    if (bytes.isEmpty() || bytes.size() > portablePreferencesLimit || bytes.contains('\0') ||
        !integerTokens(bytes))
        return QString(invalidDocument);
    QJsonParseError parse;
    const auto document = QJsonDocument::fromJson(bytes, &parse);
    if (parse.error != QJsonParseError::NoError || !document.isArray())
        return QString(invalidDocument);
    const auto root = document.array();
    if (root.size() != 3 || !root.at(0).isString() ||
        root.at(0).toString() != QStringLiteral("mapp-preferences") || !root.at(2).isArray())
        return QString(invalidDocument);
    if (!root.at(1).isDouble() || root.at(1).toInteger(-1) != 1)
        return QString("Unsupported portable preferences version.");
    const auto entries = root.at(2).toArray();
    if (entries.isEmpty() || entries.size() > static_cast<qsizetype>(allowed.size()))
        return QString(invalidDocument);
    std::map<std::string, Value> values;
    for (const auto& item : entries) {
        if (!item.isArray())
            return QString(invalidDocument);
        const auto pair = item.toArray();
        if (pair.size() != 2 || !pair.at(0).isString())
            return QString(invalidDocument);
        const auto wire = pair.at(0).toString().toStdString();
        const auto key = currentKeyForV1(wire);
        const auto value = decode(pair.at(1));
        if (!allowedKey(wire) || !key || !value ||
            prefs.registry.validate(*key, destination, *value) ||
            !values.emplace(std::string(*key), *value).second)
            return QString(invalidDocument);
    }
    // All entries validated. Stage only a private draft; even a late error
    // discards it without saving or changing either logical preference layer.
    PortableImportPreview result{destination, currentProject, prefs.begin(currentProject), {}};
    for (const auto& [key, value] : values) {
        auto before = prefs.stored(result.draft, key, destination, true);
        auto effectiveBefore = prefs.resolve(result.draft, key, destination, true);
        if (auto error = prefs.stage(result.draft, key, destination, value); !error.isEmpty())
            return error;
        result.changes.push_back({key, before, value, effectiveBefore,
                                  prefs.resolve(result.draft, key, destination),
                                  before.has_value() && *before != value});
    }
    return result;
}

QString applyPortablePreferences(Preferences& prefs, const PortableImportPreview& preview,
                                 const std::string& currentProject) {
    if (preview.destinationProject != currentProject ||
        !validScope(preview.destination, currentProject) || preview.changes.empty())
        return wrongScope;
    return prefs.apply(preview.draft);
}
} // namespace desktop
