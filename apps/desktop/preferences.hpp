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

class Preferences final : public QObject {
    Q_OBJECT
  public:
    explicit Preferences(QString filename);
    static Preferences& local();
    const mapp::SettingsRegistry registry = mapp::SettingsRegistry::builtins();
    Effective resolve(const std::string& key, const std::string& project) const;
    std::optional<Value> stored(const std::string& key, Scope scope,
                                const std::string& project) const;
    // An absent value removes an explicit override.
    QString edit(const std::string& key, Scope scope, const std::string& project,
                 std::optional<Value> value);
    QString warning() const {
        return problem;
    }
  signals:
    void changed();

  private:
    using Values = std::map<std::string, Value>;
    using Store = std::map<std::string, Values>;
    Store values;
    QString path, problem;
    QByteArray original;
    QString save(const Store& next);
};
} // namespace desktop
