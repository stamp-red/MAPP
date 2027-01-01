#pragma once

#include "mapp/project.hpp"
#include <QIODevice>

namespace desktop {
class Preferences;
using BackupWrite = qint64 (*)(QIODevice&, const QByteArray&);

// Both destinations must be new. A short write aborts before publication.
bool saveBackup(
    const mapp::RevisionBackup&, const Preferences&, const QString&,
    BackupWrite write = [](QIODevice& out, const QByteArray& block) { return out.write(block); });
std::optional<mapp::RevisionBackup> validateBackup(const QString&);
bool restoreBackup(const mapp::RevisionBackup&, const Preferences&, const QString&);
} // namespace desktop
