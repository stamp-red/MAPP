#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <deque>
#include <optional>

namespace desktop {
// Project-local definitions under the preferences directory. A missing file
// is an empty store. Never replace an unreadable or concurrently edited file.
inline constexpr int maxProjectStoreBytes = 1024 * 1024;
std::optional<QByteArray> readProjectStore(const QString& path);
// Compare the previous bytes under the lock. Empty replacement removes the file.
bool replaceProjectStore(const QString& path, const QByteArray& original, const QByteArray& bytes);

// One history per open writable project window. Entries contain only local
// definitions, never a project handle, source bytes or pointers into a dialog.
class ProjectEdits final : public QObject {
    Q_OBJECT
  public:
    void setOwner(const QString& project);
    void clear();
    bool save(const QString& path, const QByteArray& original, const QByteArray& bytes,
              const QString& action);
    QString nextAction(bool redo) const;
    bool apply(bool redo);

  signals:
    void changed();

  private:
    struct Edit {
        QString path, action;
        QByteArray before, after;
    };
    QString owner;
    std::deque<Edit> past, future;
};
} // namespace desktop
