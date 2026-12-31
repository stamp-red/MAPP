#pragma once
#include "preferences.hpp"
#include <functional>
class QWidget;
namespace desktop {
bool showPreferenceExport(QWidget* parent, Preferences& prefs, const QString& path,
                          const std::string& project,
                          const std::function<std::string()>& currentProject);
bool showPreferenceImport(QWidget* parent, Preferences& prefs, const QString& path,
                          const std::string& project,
                          const std::function<std::string()>& currentProject);
} // namespace desktop
