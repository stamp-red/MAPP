#pragma once
#include <functional>

class QWidget;
class QDialog;
class QString;
namespace desktop {
class Workspace;
// Keep the platform copy shortcut on saved rows and note text inside the review flow.
void reviewCopyOn(QWidget* widget, std::function<void()> invoke);
void reviewSearchSelection(Workspace* owner, QDialog* dialog, const QString& text, bool note);
} // namespace desktop
