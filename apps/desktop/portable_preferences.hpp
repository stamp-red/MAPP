#pragma once
#include "preferences.hpp"
#include <QByteArray>
#include <QString>
#include <variant>
#include <vector>

namespace desktop {
inline constexpr qsizetype portablePreferencesLimit = 16 * 1024;

// A v1 allowlist, separate from the local storage registry. New settings are not
// automatically portable.
std::vector<std::string> portablePreferenceKeys(const Preferences&, Scope);

// Export only explicit, selected values from one logical scope. The portable
// document contains neither the source scope's project ID nor a local path.
std::variant<QByteArray, QString>
exportPortablePreferences(const Preferences&, Scope, const std::string& project,
                          const std::vector<std::string>& selected);

struct PortablePreferenceChange {
    std::string key;
    std::optional<Value> beforeStored;
    Value afterStored;
    Effective beforeEffective, afterEffective;
    bool conflict;
};

struct PortableImportPreview {
    Scope destination;
    // Local only: pin the project context displayed at preview time, even for
    // a User-scope import. Never serialize this value into a portable file.
    std::string destinationProject;
    Preferences::Draft draft;
    std::vector<PortablePreferenceChange> changes;
};

// Parse and validate the complete document before returning a nonmutating draft.
std::variant<PortableImportPreview, QString>
previewPortablePreferences(const Preferences&, const QByteArray&, Scope,
                           const std::string& currentProject);

// Invoke only after explicit approval of the preview. Apply rejects stale
// drafts and changed project context, and delegates atomic storage to Preferences.
QString applyPortablePreferences(Preferences&, const PortableImportPreview&,
                                 const std::string& currentProject);
} // namespace desktop
