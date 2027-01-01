#pragma once
#include <QByteArray>
#include <QString>
#include <set>
#include <utility>

namespace mapp {
class Project;
struct ComparisonNote;
} // namespace mapp

namespace desktop {
class ProjectEdits;
// Notes are append-only. A review edit changes only the local set of resolved IDs.
using ReviewKey = std::pair<qint64, qint64>; // Source revision, notebook result.

class ReviewStore {
  public:
    ReviewStore(QString path, const mapp::Project& project);
    bool available() const {
        return loaded;
    }
    bool writable() const {
        return loaded && !readOnly;
    }
    bool resolved(const mapp::ComparisonNote& note) const;
    bool setResolved(const mapp::ComparisonNote& note, bool value, ProjectEdits& edits);

  private:
    QString path, owner;
    QByteArray original;
    std::set<ReviewKey> saved;
    bool readOnly, loaded = false;
};
} // namespace desktop
