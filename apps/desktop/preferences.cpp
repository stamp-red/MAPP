#include "preferences.hpp"
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <stdexcept>

namespace desktop {
namespace {
constexpr auto user = "user";
constexpr auto malformed = "Invalid preferences. Check the local settings file before editing.";
constexpr auto failure = "Cannot save preferences. Check the settings folder and retry.";
constexpr auto stale = "Preferences changed on disk. Restart before editing.";
constexpr qint64 limit = 1024 * 1024;
bool projectId(const std::string& id) {
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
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
    if (auto p = std::get_if<bool>(&v))
        return *p;
    if (auto p = std::get_if<std::int64_t>(&v))
        return qint64(*p);
    return QString::fromStdString(std::get<std::string>(v));
}
} // namespace

QString sourceName(Source source) {
    if (source == Source::project)
        return "Project";
    if (source == Source::user)
        return "User";
    return "Built-in";
}
Preferences& Preferences::local() {
    static Preferences preferences(
        QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + "/preferences.json");
    return preferences;
}
Preferences::Preferences(QString filename) : path(std::move(filename)) {
    QFile file(path);
    if (!file.exists())
        return;
    problem = malformed;
    if (!file.open(QIODevice::ReadOnly) || file.size() > limit)
        return;
    original = file.read(limit + 1);
    if (file.error() != QFile::NoError || original.size() > limit)
        return;
    auto root = QJsonDocument::fromJson(original).object();
    if (root.size() != 2 || !root["schema"].isDouble() || !root["values"].isObject())
        return;
    if (root["schema"].toInteger(-1) != mapp::SettingsRegistry::schema_version) {
        problem = "Unsupported preferences version. Use a compatible version before editing.";
        return;
    }
    problem.clear();
    auto layers = root["values"].toObject();
    for (auto i = layers.begin(); i != layers.end(); ++i) {
        auto id = i.key().toStdString();
        if ((id != user && !projectId(id)) || !i.value().isObject()) {
            problem = malformed;
            continue;
        }
        const auto scope = id == user ? Scope::user : Scope::project;
        const auto layer = i.value().toObject();
        for (auto j = layer.begin(); j != layer.end(); ++j) {
            auto key = j.key().toStdString();
            auto value = decode(j.value());
            if (!value || registry.validate(key, scope, *value)) {
                problem = malformed;
                continue;
            }
            values[id][key] = *value;
        }
    }
}
std::optional<Value> Preferences::stored(const std::string& key, Scope scope,
                                         const std::string& project) const {
    if (scope == Scope::project && !projectId(project))
        return {};
    auto layer = values.find(scope == Scope::user ? user : project);
    if (layer == values.end())
        return {};
    auto entry = layer->second.find(key);
    if (entry == layer->second.end())
        return {};
    return entry->second;
}
Effective Preferences::resolve(const std::string& key, const std::string& project) const {
    if (auto value = stored(key, Scope::project, project))
        return {*value, Source::project};
    if (auto value = stored(key, Scope::user, project))
        return {*value, Source::user};
    auto* def = registry.find(key);
    if (!def)
        throw std::invalid_argument("Unknown preference");
    return {def->default_value, Source::builtin};
}
QString Preferences::edit(const std::string& key, Scope scope, const std::string& project,
                          std::optional<Value> value) {
    if (!problem.isEmpty())
        return problem;
    auto* def = registry.find(key);
    if (!def || registry.validate(key, scope, value.value_or(def->default_value)))
        return "Check the preference value and scope.";
    if (scope == Scope::project && !projectId(project))
        return "Open a project first.";
    auto next = values;
    const std::string id = scope == Scope::user ? user : project;
    if (value)
        next[id][key] = *value;
    else {
        next[id].erase(key);
        if (next[id].empty())
            next.erase(id);
    }
    if (next == values)
        return {};
    auto error = save(next);
    if (error.isEmpty()) {
        values = std::move(next);
        emit changed();
    }
    return error;
}
QString Preferences::save(const Store& next) {
    QJsonObject layers;
    for (const auto& [id, items] : next) {
        QJsonObject layer;
        for (const auto& [k, v] : items)
            layer.insert(QString::fromStdString(k), encode(v));
        layers.insert(QString::fromStdString(id), layer);
    }
    QJsonObject root{{"schema", int(mapp::SettingsRegistry::schema_version)}, {"values", layers}};
    auto data = QJsonDocument(root).toJson(QJsonDocument::Compact);
    if (data.size() > limit || !QDir().mkpath(QFileInfo(path).absolutePath()))
        return failure;
    QLockFile lock(path + ".lock");
    if (!lock.tryLock())
        return failure;
    // A second process may have replaced the file since startup.
    QFile current(path);
    if (current.exists()) {
        if (!current.open(QIODevice::ReadOnly))
            return failure;
        if (original.isNull() || current.read(limit + 1) != original ||
            current.error() != QFile::NoError)
            return stale;
        current.close();
    } else if (!original.isNull())
        return stale;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
        return failure;
    original = data;
    return {};
}
} // namespace desktop
