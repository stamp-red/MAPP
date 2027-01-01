#pragma once

#include <QByteArray>
#include <QString>
#include <optional>

namespace desktop {
// Project-local definitions under the preferences directory. A missing file
// is an empty store. Never replace an unreadable or concurrently edited file.
inline constexpr int maxProjectStoreBytes = 1024 * 1024;
std::optional<QByteArray> readProjectStore(const QString& path);
bool replaceProjectStore(const QString& path, const QByteArray& original, const QByteArray& bytes);
} // namespace desktop
