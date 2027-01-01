#include "project_store.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QSaveFile>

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

bool replaceProjectStore(const QString& path, const QByteArray& original, const QByteArray& bytes) {
    if (path.isEmpty() || bytes.isEmpty() || bytes.size() > maxProjectStoreBytes ||
        !QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QLockFile lock(path + ".lock");
    if (!lock.tryLock() || readProjectStore(path) != original)
        return false;
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) &&
           file.setPermissions(QFile::ReadOwner | QFile::WriteOwner) &&
           file.write(bytes) == bytes.size() && file.commit();
}

} // namespace desktop
