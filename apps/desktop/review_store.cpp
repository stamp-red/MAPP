#include "review_store.hpp"
#include "mapp/project.hpp"
#include "project_store.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace desktop {
ReviewStore::ReviewStore(QString file, const mapp::Project& project)
    : path(std::move(file)), owner(QString::fromStdString(project.id())),
      readOnly(project.read_only()) {
    const auto bytes = readProjectStore(path);
    if (!bytes)
        return;
    if (!bytes->isEmpty()) {
        const auto data = QJsonDocument::fromJson(*bytes).object();
        if (data.size() != 3 || data["version"].toInt() != 1 ||
            data["project"].toString() != owner || !data["resolved"].isArray())
            return;
        for (const auto& entry : data["resolved"].toArray()) {
            const auto pair = entry.toArray();
            if (pair.size() != 2 || pair[0].toInteger() <= 0 || pair[1].toInteger() <= 0 ||
                !saved.emplace(pair[0].toInteger(), pair[1].toInteger()).second)
                return;
        }
    }
    original = *bytes;
    loaded = true;
}

bool ReviewStore::resolved(const mapp::ComparisonNote& note) const {
    return available() && owner == QString::fromStdString(note.source.project) &&
           saved.contains({note.source.number, note.result});
}

bool ReviewStore::setResolved(const mapp::ComparisonNote& note, bool value, ProjectEdits& edits) {
    if (!writable() || owner != QString::fromStdString(note.source.project) ||
        note.source.number <= 0 || note.result <= 0)
        return false;
    auto next = saved;
    const ReviewKey key{note.source.number, note.result};
    if (value)
        next.insert(key);
    else
        next.erase(key);
    QJsonArray rows;
    for (const auto& [revision, result] : next)
        rows.append(QJsonArray{revision, result});
    const auto data =
        QJsonDocument(QJsonObject{{"version", 1}, {"project", owner}, {"resolved", rows}})
            .toJson(QJsonDocument::Compact);
    if (!edits.save(path, original, data, value ? "resolve note" : "reopen note"))
        return false;
    saved = std::move(next);
    original = data;
    return true;
}
} // namespace desktop
