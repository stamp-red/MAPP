#pragma once
#include <QByteArray>
#include <QString>
#include <filesystem>

namespace desktop {
class Preferences;
[[nodiscard]] bool saveNewOutput(const Preferences& preferences, const QString& path,
                                 const QByteArray& bytes, const QString& suffix,
                                 const std::filesystem::path& project = {});
} // namespace desktop
