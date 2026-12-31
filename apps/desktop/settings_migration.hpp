#pragma once
#include "mapp/settings.hpp"
#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <optional>
#include <string_view>
#include <variant>

namespace desktop {
// The v1 names are frozen for legacy local settings and portable v1 files.
// Returned views point at static schema metadata, never at caller input.
std::optional<std::string_view> currentKeyForV1(std::string_view key);
std::optional<std::string_view> v1KeyForCurrent(std::string_view key);

// Detect ambiguous names and invalid known-version numeric syntax before dispatch.
bool strictSettingsDocument(const QByteArray& original);

// Validate an entire v1 document, then map its explicit values to a v2
// document. Pure transformation: does not read/write the preferences store.
// The caller is responsible for atomically replacing the verified original.
std::variant<QJsonObject, QString> migratePreferencesV1(const QByteArray& original,
                                                        const mapp::SettingsRegistry& registry);
} // namespace desktop
