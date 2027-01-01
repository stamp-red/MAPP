#pragma once

#include <QList>
#include <QMap>
#include <QString>

namespace mapp {
class Project;
}

namespace desktop {
class ProjectEdits;
struct CollectionEntry {
    enum Kind { observation, comparison, note } kind;
    qint64 revision;
    qint64 number; // Source ordinal for observations, notebook result ID otherwise.
    bool operator==(const CollectionEntry&) const = default;
};

using Collections = QMap<QString, QList<CollectionEntry>>;

class CollectionStore {
  public:
    CollectionStore(QString path, const mapp::Project& project);
    const Collections& entries() const {
        return saved;
    }
    bool available() const {
        return loaded;
    }
    bool writable() const {
        return loaded && !readOnly;
    }
    QString replace(Collections next, ProjectEdits& edits, const QString& action);

  private:
    QString path, owner;
    QByteArray original;
    Collections saved;
    bool readOnly, loaded = false;
};
} // namespace desktop
