#pragma once

#include <QFont>
#include <QIcon>

class QAction;
class QToolButton;

namespace desktop {
enum class Glyph {
    ring,
    history,
    compare,
    collection,
    book,
    settings,
    upload,
    create,
    open,
    search,
    command
};
QIcon glyph(Glyph shape, QColor color);
QFont sourceFont();

// An alternate entry point for a registered action. Keep its shortcuts and
// enabled state in the registry, even when the visible label is shorter.
QToolButton* commandButton(QAction* action, QString label, Glyph shape);
} // namespace desktop
