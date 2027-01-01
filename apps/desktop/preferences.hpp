#pragma once
#include "mapp/settings.hpp"
#include <QObject>
#include <map>

namespace desktop {
using Value = mapp::SettingValue;
using Scope = mapp::SettingScope;
enum class Source { builtin, user, project };
struct Effective {
    Value value;
    Source source;
};
QString sourceName(Source source);
inline constexpr auto visibleRows = "tables.visible_rows";
inline constexpr auto historyLayout = "tables.history_layout";

class Preferences final : public QObject {
    Q_OBJECT
    using Values = std::map<std::string, Value>;
    using Store = std::map<std::string, Values>;

  public:
    // A draft is local to its originating Preferences instance and project. It
    // holds only preference data, never changes the live stores or emits signals.
    class Draft {
        friend class Preferences;
        const Preferences* owner = nullptr;
        std::string project;
        std::uint64_t revision = 0;
        Store before, next;
    };

    Draft begin(const std::string& project) const;
    std::optional<Value> stored(const Draft& draft, const std::string& key, Scope scope,
                                bool before = false) const;
    Effective resolve(const Draft& draft, const std::string& key, Scope scope,
                      bool before = false) const;
    QString stage(Draft& draft, const std::string& key, Scope scope,
                  std::optional<Value> value) const;
    QString resetCategory(Draft& draft, mapp::SettingCategory category, Scope scope) const;
    QString apply(Draft draft);
    QString forgetProject(const std::string& project);
    explicit Preferences(QString filename);
    static Preferences& local();
    const mapp::SettingsRegistry registry = mapp::SettingsRegistry::builtins();
    Effective resolve(const std::string& key, const std::string& project) const;
    std::optional<Value> stored(const std::string& key, Scope scope,
                                const std::string& project) const;
    // An absent value removes an explicit override.
    QString edit(const std::string& key, Scope scope, const std::string& project,
                 std::optional<Value> value);
    // Keep portable exports separate from the private configuration and its lock.
    bool isStoragePath(const QString& candidate) const;
    QString searchPath(const std::string& project) const;
    QString collectionPath(const std::string& project) const;
    QString reviewPath(const std::string& project) const;
    QString receiptPath(const std::string& project) const;
    QString workspacePath(const std::string& project) const;
    QString shortcutPath() const {
        return path.isEmpty() ? QString{} : path + ".shortcuts.json";
    }
    QString storagePath() const {
        return path;
    }
    QString retentionPath(const std::string& project) const;
    QString warning() const {
        return problem;
    }
    bool usingLegacyFallback() const {
        return legacyRecovery;
    }
  signals:
    void changed();
    void shortcutsChanged();

  private:
    Store values;
    std::uint64_t revision = 0;
    bool legacyRecovery = false;
    static std::optional<Value> storedIn(const Store& store, const std::string& key, Scope scope,
                                         const std::string& project);
    Effective resolveIn(const Store& store, const std::string& key,
                        const std::string& project) const;
    QString path, problem;
    QByteArray original;
    QString verifyOriginal() const;
    QString save(const Store& next);
};
} // namespace desktop
