#include "project_store.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QSaveFile>
#include <utility>

namespace desktop {
std::optional<QByteArray> readProjectStore(const QString& path) {
    QFileInfo file(path);
    QFileInfo dir(file.absolutePath());
    if (path.isEmpty() || dir.isSymLink() || dir.isJunction() || file.isSymLink() ||
        file.isJunction() || (dir.exists() && (!dir.isDir() || !dir.isReadable())))
        return {};
    if (!file.exists())
        return QByteArray{};
    QFile input(path);
    if (!file.isFile() || !input.open(QIODevice::ReadOnly))
        return {};
    const auto data = input.read(maxProjectStoreBytes + 1);
    if (data.isEmpty() || data.size() > maxProjectStoreBytes || input.error() != QFile::NoError)
        return {};
    return data;
}

namespace {
bool replaceProjectStore(const QString& path, const QByteArray& original, const QByteArray& bytes) {
    if (path.isEmpty() || bytes.size() > maxProjectStoreBytes ||
        !QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QLockFile lock(path + ".lock");
    if (!lock.tryLock() || readProjectStore(path) != original)
        return false;
    // Empty represents a missing file only when undoing the first write.
    if (bytes.isEmpty())
        return QFile::remove(path);
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) &&
           file.setPermissions(QFile::ReadOwner | QFile::WriteOwner) &&
           file.write(bytes) == bytes.size() && file.commit();
}
} // namespace

void ProjectEdits::setOwner(const QString& project) {
    if (project == owner)
        return;
    owner = project;
    clear();
}

void ProjectEdits::clear() {
    past.clear();
    future.clear();
    emit changed();
}

bool ProjectEdits::save(const QString& path, const QByteArray& original, const QByteArray& bytes,
                        const QString& action) {
    if (owner.isEmpty() || QFileInfo(path).fileName() != owner + ".json" || bytes.isEmpty() ||
        !replaceProjectStore(path, original, bytes))
        return false;
    if (bytes != original) {
        future.clear();
        past.push_back({path, action, original, bytes});
        // Each side is bounded to 1 MiB. QByteArray shares consecutive versions.
        if (past.size() > 16)
            past.pop_front();
        emit changed();
    }
    return true;
}

QString ProjectEdits::nextAction(bool redo) const {
    const auto& from = redo ? future : past;
    return from.empty() ? QString{} : from.back().action;
}

bool ProjectEdits::apply(bool redo) {
    auto& from = redo ? future : past;
    auto& to = redo ? past : future;
    if (from.empty())
        return false;
    auto& edit = from.back();
    // A stale or locked file must not move either history cursor.
    if (!replaceProjectStore(edit.path, redo ? edit.before : edit.after,
                             redo ? edit.after : edit.before))
        return false;
    to.push_back(std::move(edit));
    from.pop_back();
    emit changed();
    return true;
}

} // namespace desktop
