#include "local_output.hpp"
#include "preferences.hpp"

#include <QDir>
#include <QFileInfo>
#include <QTemporaryFile>

namespace desktop {
bool saveNewOutput(const Preferences& preferences, const QString& path, const QByteArray& bytes,
                   const QString& suffix, const std::filesystem::path& project) {
    namespace fs = std::filesystem;
    const auto name = QDir::fromNativeSeparators(path);
    if (!QDir::isAbsolutePath(name) || name.startsWith("//") || name.contains(QChar::Null) ||
        !name.endsWith(suffix, Qt::CaseInsensitive))
        return false;
#ifdef Q_OS_WIN
    if (name.mid(2).contains(':'))
        return false;
#endif
    const auto requested = QFile(name).filesystemFileName();
    if (!requested.is_absolute())
        return false;
    std::error_code error;
    const auto folder = fs::canonical(requested.parent_path(), error);
    if (error)
        return false;
    for (const auto& part : folder)
        if (part.u8string().starts_with(u8".mapp-writer-"))
            return false;
    const auto target = folder / requested.filename();
    if (!project.empty() && (target == fs::weakly_canonical(project, error) || error))
        return false;
    if (preferences.isStoragePath(QFileInfo(target).absoluteFilePath()))
        return false;

    // Publish the completed file under a *new* name in the same folder. A hard link
    // fails atomically for an occupied name, including a dangling symlink.
    QTemporaryFile output(QDir(QFileInfo(folder).absoluteFilePath()).filePath(".mapp-XXXXXX"));
    if (!output.open() || output.write(bytes) != bytes.size() || !output.flush())
        return false;
    const auto temp = output.fileName();
    output.close();
    if (temp.isEmpty() || output.error() != QFileDevice::NoError)
        return false;
    fs::create_hard_link(QFile(temp).filesystemFileName(), target, error);
    return !error;
}

} // namespace desktop
