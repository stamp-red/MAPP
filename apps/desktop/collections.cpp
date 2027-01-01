#include "collections.hpp"
#include "mapp/project.hpp"
#include "project_store.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <utility>

namespace desktop {
namespace {
constexpr int maxCollections = 128;
constexpr int maxEntries = 4096;
const QStringList kinds{"observation", "comparison", "note"};

bool validName(const QString& name) {
    return !name.isEmpty() && name.size() <= 80 && name == name.trimmed() && !name.contains('\n') &&
           !name.contains('\r') && !name.contains(QChar::Null);
}
} // namespace

CollectionStore::CollectionStore(QString file, const mapp::Project& project)
    : path(std::move(file)), owner(QString::fromStdString(project.id())),
      readOnly(project.read_only()) {
    const auto bytes = readProjectStore(path);
    if (!bytes)
        return;
    if (bytes->isEmpty()) {
        loaded = true;
        return;
    }
    const auto document = QJsonDocument::fromJson(*bytes).object();
    const auto groups = document["collections"].toObject();
    if (document.size() != 3 || document["version"].toInt() != 1 ||
        document["project"].toString() != owner || !document["collections"].isObject() ||
        groups.size() > maxCollections)
        return;
    Collections all;
    int count = 0;
    for (auto group = groups.begin(); group != groups.end(); ++group) {
        if (!validName(group.key()) || !group.value().isArray())
            return;
        auto& entries = all[group.key()];
        for (auto value : group.value().toArray()) {
            const auto fields = value.toArray();
            if (fields.size() != 3 || ++count > maxEntries)
                return;
            const auto kind = kinds.indexOf(fields.at(0).toString());
            const auto source = fields.at(1).toInteger();
            const auto number = fields.at(2).toInteger();
            if (kind < 0 || source <= 0 || number <= 0)
                return;
            entries.append({static_cast<CollectionEntry::Kind>(kind), source, number});
        }
    }
    saved = std::move(all);
    original = *bytes;
    loaded = true;
}

QString CollectionStore::replace(Collections next, ProjectEdits& edits, const QString& action) {
    if (!writable())
        return "Collections are read-only.";
    if (next.size() > maxCollections)
        return "A project can have up to 128 collections.";
    QJsonObject groups;
    int count = 0;
    for (auto it = next.cbegin(); it != next.cend(); ++it) {
        if (!validName(it.key()))
            return "Use a collection name of 1–80 characters.";
        QJsonArray rows;
        for (const auto& entry : it.value()) {
            if (++count > maxEntries)
                return "A project can have up to 4,096 references.";
            if (entry.revision <= 0 || entry.number <= 0 || entry.kind < 0 ||
                entry.kind >= kinds.size())
                return "Invalid collection reference.";
            rows.append(QJsonArray{kinds.at(entry.kind), entry.revision, entry.number});
        }
        groups.insert(it.key(), rows);
    }
    const auto data =
        QJsonDocument(QJsonObject{{"version", 1}, {"project", owner}, {"collections", groups}})
            .toJson(QJsonDocument::Compact);
    if (!edits.save(path, original, data, action))
        return "Cannot save. Reopen Collections to check for changes and try again.";
    saved = std::move(next);
    original = data;
    return {};
}
} // namespace desktop
