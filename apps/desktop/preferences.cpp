#include "preferences.hpp"
#include "settings_migration.hpp"
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <filesystem>
#include <stdexcept>

namespace desktop {
namespace {
constexpr auto user = "user";
constexpr auto malformed = "Invalid preferences. Check the local settings file before editing.";
constexpr auto failure = "Cannot save preferences. Check the settings folder and retry.";
constexpr auto stale = "Preferences changed on disk. Restart before editing.";
constexpr auto legacyDefaultHistoryKey = "project.history_default_rows";
constexpr std::int64_t legacyDefaultHistoryRows = 1000;
constexpr qint64 limit = 1024 * 1024;
bool projectId(const std::string& id) {
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == std::string::npos;
}
// Resolve existing ancestors without prematurely collapsing symlink/..
// components. A first-run preferences directory may not exist yet.
std::optional<QString> resolvedPath(const QString& input) {
    std::error_code error;
    const auto absolute = std::filesystem::absolute(QFile(input).filesystemFileName(), error);
    if (error)
        return {};
    const auto canonical = std::filesystem::weakly_canonical(absolute, error);
    if (error)
        return {};
    return QFileInfo(canonical).absoluteFilePath();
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
    // Close the original file before atomic replacement, especially on Windows.
    // Its exact bytes remain the compare-and-save precondition under the lock.
    file.close();
    if (!strictSettingsDocument(original))
        return;
    auto root = QJsonDocument::fromJson(original).object();
    if (!root["schema"].isDouble())
        return;
    const auto schema = root["schema"].toInteger(-1);
    const bool migrating = schema == 1 && mapp::SettingsRegistry::schema_version == 2;
    if (!migrating && schema != mapp::SettingsRegistry::schema_version) {
        problem = "Unsupported preferences version. Use a compatible version before editing.";
        return;
    }
    if (root.size() != 2 || !root["values"].isObject())
        return;
    if (migrating) {
        auto result = migratePreferencesV1(original, registry);
        if (auto* error = std::get_if<QString>(&result)) {
            problem = *error;
            return;
        }
        root = std::get<QJsonObject>(std::move(result));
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
    if (migrating) {
        if (!problem.isEmpty()) {
            // The v1 codec must supply a fully validated canonical document.
            // Never expose or persist a partial migration.
            values.clear();
            return;
        }
        if (const auto error = save(values); !error.isEmpty()) {
            legacyRecovery = true;
            problem = "Preferences migration could not be saved. Previous preferences are "
                      "available read-only. Reopen MAPP to retry. " +
                      error;
        }
    }
}
QString Preferences::retentionPath(const std::string& project) const {
    if (path.isEmpty() || !projectId(project))
        return {};
    return path + ".retention/" + QString::fromStdString(project) + ".json";
}

QString Preferences::searchPath(const std::string& project) const {
    if (path.isEmpty() || !projectId(project))
        return {};
    return path + ".searches/" + QString::fromStdString(project) + ".json";
}

QString Preferences::collectionPath(const std::string& project) const {
    if (path.isEmpty() || !projectId(project))
        return {};
    return path + ".collections/" + QString::fromStdString(project) + ".json";
}

QString Preferences::reviewPath(const std::string& project) const {
    if (path.isEmpty() || !projectId(project))
        return {};
    return path + ".reviews/" + QString::fromStdString(project) + ".json";
}

QString Preferences::receiptPath(const std::string& project) const {
    if (path.isEmpty() || !projectId(project))
        return {};
    return path + ".receipts/" + QString::fromStdString(project) + ".json";
}

QString Preferences::workspacePath(const std::string& project) const {
    if (path.isEmpty() || !projectId(project))
        return {};
    return path + ".workspaces/" + QString::fromStdString(project) + ".json";
}
bool Preferences::isStoragePath(const QString& candidate) const {
    const auto normalized = resolvedPath(candidate);
    if (!normalized)
        return true;
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    constexpr auto sensitivity = Qt::CaseInsensitive;
#else
    constexpr auto sensitivity = Qt::CaseSensitive;
#endif
    for (const auto& file : {path, path + ".lock", shortcutPath(), shortcutPath() + ".lock"}) {
        const auto reserved = resolvedPath(file);
        if (!reserved || normalized->compare(*reserved, sensitivity) == 0)
            return true;
    }
    for (const auto& directory : {path + ".retention", path + ".workspaces", path + ".searches",
                                  path + ".collections", path + ".reviews", path + ".receipts"}) {
        const auto reserved = resolvedPath(directory);
        if (!reserved || normalized->compare(*reserved, sensitivity) == 0 ||
            normalized->startsWith(*reserved + "/", sensitivity))
            return true;
    }
    return false;
}
std::optional<Value> Preferences::storedIn(const Store& store, const std::string& key, Scope scope,
                                           const std::string& project) {
    if (scope == Scope::project && !projectId(project))
        return {};
    auto layer = store.find(scope == Scope::user ? user : project);
    if (layer == store.end())
        return {};
    auto entry = layer->second.find(key);
    if (entry == layer->second.end())
        return {};
    return entry->second;
}
std::optional<Value> Preferences::stored(const std::string& key, Scope scope,
                                         const std::string& project) const {
    return storedIn(values, key, scope, project);
}
Effective Preferences::resolveIn(const Store& store, const std::string& key,
                                 const std::string& project) const {
    if (auto value = storedIn(store, key, Scope::project, project))
        return {*value, Source::project};
    if (auto value = storedIn(store, key, Scope::user, project))
        return {*value, Source::user};
    // An unsuccessful migration must resolve the previous effective default,
    // not silently adopt the v2 default while the persisted document is v1.
    if (legacyRecovery && key == legacyDefaultHistoryKey)
        return {legacyDefaultHistoryRows, Source::builtin};
    auto* def = registry.find(key);
    if (!def)
        throw std::invalid_argument("Unknown preference");
    return {def->default_value, Source::builtin};
}
Effective Preferences::resolve(const std::string& key, const std::string& project) const {
    return resolveIn(values, key, project);
}
Preferences::Draft Preferences::begin(const std::string& project) const {
    Draft result;
    result.owner = this;
    result.project = project;
    result.revision = revision;
    result.before = values;
    result.next = values;
    return result;
}
std::optional<Value> Preferences::stored(const Draft& draft, const std::string& key, Scope scope,
                                         bool before) const {
    if (draft.owner != this)
        throw std::invalid_argument("Foreign preferences draft");
    return storedIn(before ? draft.before : draft.next, key, scope, draft.project);
}
Effective Preferences::resolve(const Draft& draft, const std::string& key, Scope scope,
                               bool before) const {
    if (draft.owner != this)
        throw std::invalid_argument("Foreign preferences draft");
    return resolveIn(before ? draft.before : draft.next, key,
                     scope == Scope::user ? "" : draft.project);
}
QString Preferences::stage(Draft& draft, const std::string& key, Scope scope,
                           std::optional<Value> value) const {
    if (!problem.isEmpty())
        return problem;
    if (draft.owner != this || draft.revision != revision)
        return "Preferences changed while editing. Cancel and reopen Preferences.";
    auto* def = registry.find(key);
    if (!def || registry.validate(key, scope, value.value_or(def->default_value)))
        return "Check the preference value and scope.";
    if (scope == Scope::project && !projectId(draft.project))
        return "Open a project first.";
    const std::string id = scope == Scope::user ? user : draft.project;
    if (value)
        draft.next[id][key] = *value;
    else if (auto layer = draft.next.find(id); layer != draft.next.end()) {
        layer->second.erase(key);
        if (layer->second.empty())
            draft.next.erase(layer);
    }
    return {};
}
QString Preferences::resetCategory(Draft& draft, mapp::SettingCategory category,
                                   Scope scope) const {
    auto next = draft;
    bool found = false;
    for (const auto& def : registry.definitions()) {
        if (def.category != category || registry.validate(def.key, scope, def.default_value))
            continue;
        found = true;
        if (auto error = stage(next, def.key, scope, {}); !error.isEmpty())
            return error;
    }
    if (!found)
        return "Check the preference category and scope.";
    draft = std::move(next);
    return {};
}
QString Preferences::apply(Draft draft) {
    if (!problem.isEmpty())
        return problem;
    if (draft.owner != this || draft.revision != revision)
        return "Preferences changed while editing. Cancel and reopen Preferences.";
    if (draft.next == values)
        return verifyOriginal();
    auto error = save(draft.next);
    if (error.isEmpty()) {
        values = std::move(draft.next);
        ++revision;
        emit changed();
    }
    return error;
}
QString Preferences::forgetProject(const std::string& project) {
    if (!projectId(project))
        return "Invalid project identifier.";
    auto draft = begin(project);
    draft.next.erase(project);
    return apply(std::move(draft));
}
QString Preferences::edit(const std::string& key, Scope scope, const std::string& project,
                          std::optional<Value> value) {
    auto draft = begin(project);
    if (auto error = stage(draft, key, scope, std::move(value)); !error.isEmpty())
        return error;
    return apply(std::move(draft));
}
QString Preferences::verifyOriginal() const {
    // A second process may have replaced the file since startup. Even a
    // no-op import must not report a stale preview as confirmed.
    QFile current(path);
    if (current.exists()) {
        if (!current.open(QIODevice::ReadOnly))
            return failure;
        if (original.isNull() || current.read(limit + 1) != original ||
            current.error() != QFile::NoError)
            return stale;
    } else if (!original.isNull())
        return stale;
    return {};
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
    if (auto error = verifyOriginal(); !error.isEmpty())
        return error;
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
        return failure;
    original = data;
    return {};
}
} // namespace desktop
