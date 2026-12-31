#include "backup.hpp"
#include "preferences.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QTemporaryFile>

namespace desktop {
namespace {
namespace fs = std::filesystem;
using mapp::Project;
using mapp::ProjectError;
using mapp::RevisionBackup;

const QByteArray header = "MAPP revision backup v1\n";
constexpr qint64 digestSize = 32;
constexpr qint64 maxDatabase = 512 * 1024 * 1024;

bool local(const QString& path) {
    return QDir::isAbsolutePath(path) && !path.contains(QChar::Null) &&
           !QDir::fromNativeSeparators(path).startsWith("//");
}

bool available(const QString& path, const Preferences& prefs) {
    if (!local(path) || prefs.isStoragePath(path))
        return false;
    std::error_code error;
    const auto parent = fs::canonical(QFile(path).filesystemFileName().parent_path(), error);
    if (error || !fs::is_directory(parent, error))
        return false;
    for (const auto& part : parent)
        if (part.u8string().starts_with(u8".mapp-writer-"))
            return false;
    for (auto* suffix : {"", "-wal", "-shm", "-journal"}) {
        auto type = fs::symlink_status(QFile(path + suffix).filesystemFileName(), error).type();
        if (type != fs::file_type::not_found)
            return false;
    }
    return true;
}

// The scratch file lives on the destination volume. Publishing a hard link is
// atomic and cannot replace a file that appears after the initial checks.
// QTemporaryFile drops the private name before returning to the workspace.
bool publish(QTemporaryFile& file, const QString& path, const Preferences& prefs) {
    if (!available(path, prefs))
        return false;
    std::error_code error;
    fs::create_hard_link(file.filesystemFileName(), QFile(path).filesystemFileName(), error);
    return !error;
}

// Rebuild using typed records. Never copy a working database, its free pages,
// another revision, live data or a schema supplied by the backup file.
bool buildDatabase(QTemporaryFile& file, const RevisionBackup& data) {
    if (!file.open() || file.fileName().isEmpty())
        return false;
    file.close();
    try {
        Project fresh(file.filesystemFileName());
        fresh.restore_backup(data);
        return true;
    } catch (const ProjectError&) {
        return false;
    }
}

QByteArray transfer(QFile& in, QIODevice& out, qint64 bytes, BackupWrite write) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (bytes <= 0 || bytes > maxDatabase)
        return {};
    while (bytes > 0) {
        const auto chunk = in.read(qMin<qint64>(bytes, 64 * 1024));
        if (chunk.isEmpty() || write(out, chunk) != chunk.size())
            return {};
        hash.addData(chunk);
        bytes -= chunk.size();
    }
    return hash.result();
}
} // namespace

bool saveBackup(const RevisionBackup& data, const Preferences& prefs, const QString& path,
                BackupWrite write) {
    if (!write || !path.endsWith(".mapp-backup") || !available(path, prefs))
        return false;
    QTemporaryFile db;
    if (!buildDatabase(db, data))
        return false;
    QFile source(db.fileName());
    QTemporaryFile stage(QFileInfo(path).absolutePath() + "/.mapp-backup-XXXXXX");
    if (!source.open(QIODevice::ReadOnly) || !stage.open() || stage.fileName().isEmpty() ||
        write(stage, header) != header.size())
        return false;
    const auto digest = transfer(source, stage, source.size(), write);
    if (digest.size() != digestSize || write(stage, digest) != digestSize || !stage.flush())
        return false;
    stage.close();
    return stage.error() == QFile::NoError && publish(stage, path, prefs);
}

std::optional<RevisionBackup> validateBackup(const QString& path) {
    QFileInfo info(path);
    QFile file(path);
    if (!local(path) || !info.isFile() || info.isSymLink() || !file.open(QIODevice::ReadOnly) ||
        file.read(header.size()) != header)
        return {};
    QTemporaryFile db;
    if (!db.open() || db.fileName().isEmpty())
        return {};
    const auto digest = transfer(file, db, file.size() - header.size() - digestSize,
                                 [](QIODevice& out, const QByteArray& b) { return out.write(b); });
    if (digest.size() != digestSize || file.read(digestSize) != digest || !file.atEnd() ||
        !db.flush())
        return {};
    db.close();
    try {
        Project staged(db.filesystemFileName(), Project::Open::read_only);
        return staged.read_backup();
    } catch (const ProjectError&) {
        return {};
    }
}

bool restoreBackup(const RevisionBackup& data, const Preferences& prefs, const QString& path) {
    if ((!path.endsWith(".mapp") && !path.endsWith(".db")) || !available(path, prefs))
        return false;
    QTemporaryFile stage(QFileInfo(path).absolutePath() + "/.mapp-restore-XXXXXX");
    return buildDatabase(stage, data) && publish(stage, path, prefs);
}
} // namespace desktop
