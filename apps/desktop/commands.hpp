#pragma once
#include <QAction>
#include <QMap>

class QMenu;
namespace desktop {
class Preferences;

// Each command has exactly one action per window. Its current shortcuts and
// enabled state drive every entry point, including the command palette.
class CommandRegistry {
    struct Command {
        QString id;
        QAction* action;
        QList<QKeySequence> defaults;
    };
    using Bindings = QMap<QString, QKeySequence>;
    QList<Command> entries;
    QByteArray original;
    Bindings overrides;
    QString warning;
    QString validate(const Bindings& bindings) const;
    QString save(const QString& path, const Bindings& bindings) const;

  public:
    QAction* add(QMenu* menu, QString id, QString label, QString key, QString alias = {});
    void setProjectState(bool open, bool writable);
    QList<QAction*> available() const;
    QAction* action(const QString& id) const;
    QString hint(const QString& id) const;
    QString load(const Preferences& preferences);
    void edit(QWidget* parent, Preferences& preferences);
};
} // namespace desktop
