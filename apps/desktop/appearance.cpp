#include "workspace.hpp"
#include <QApplication>
#include <QEvent>
#include <QStatusBar>
#include <QStyleHints>
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
#include <QAccessibilityHints>
#endif

namespace desktop {
namespace {
// Child windows normally stop palette inheritance at the dialog boundary.
class DialogPalette final : public QObject {
  public:
    using QObject::QObject;
    bool eventFilter(QObject* object, QEvent* event) override {
        if (event->type() == QEvent::Polish || event->type() == QEvent::Show) {
            auto* widget = qobject_cast<QWidget*>(object);
            if (widget && widget->isWindow() && widget->parentWidget())
                widget->setAttribute(Qt::WA_WindowPropagation);
        }
        return false;
    }
};
} // namespace

void applyTheme() {
    static auto* inheritance = new DialogPalette(qApp);
    qApp->installEventFilter(inheritance);
}

void Workspace::updateAppearance() {
    const auto theme = std::get<std::string>(preferences.resolve("appearance.theme", "").value);
    const auto contrast = std::get<bool>(preferences.resolve("appearance.high_contrast", "").value);
    bool reduced = std::get<bool>(preferences.resolve("appearance.reduced_motion", "").value);
    bool nativeContrast = false;
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    nativeContrast = qApp->styleHints()->accessibility()->contrastPreference() ==
                     Qt::ContrastPreference::HighContrast;
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    reduced |= qApp->styleHints()->accessibility()->motionPreference() ==
               Qt::MotionPreference::ReducedMotion;
#endif
#endif
    static const bool effects = QApplication::isEffectEnabled(Qt::UI_General);
    QApplication::setEffectEnabled(Qt::UI_General, effects && !reduced);

    // Keep an unresolved palette for system mode so native changes remain live.
    QPalette p;
    p.setResolveMask(0);
    if (!nativeContrast && (theme != "system" || contrast)) {
        const bool dark = theme == "dark" ||
                          (theme == "system" && qApp->palette().base().color().lightness() < 128);
        const QColor paper = dark ? Qt::black : Qt::white;
        const QColor ink = dark ? Qt::white : Qt::black;
        const QColor surface = contrast ? paper : dark ? QColor("#1c1e21") : QColor("#f5f6f7");
        const QColor text = contrast ? ink : dark ? QColor("#f3f4f6") : QColor("#141619");
        for (auto role : {QPalette::Window, QPalette::Button, QPalette::ToolTipBase})
            p.setColor(role, surface);
        for (auto role :
             {QPalette::Text, QPalette::WindowText, QPalette::ButtonText, QPalette::ToolTipText})
            p.setColor(role, text);
        p.setColor(QPalette::Base, dark && !contrast ? QColor("#141619") : paper);
        p.setColor(QPalette::AlternateBase, surface);
        p.setColor(QPalette::PlaceholderText, contrast ? ink
                                              : dark   ? QColor("#b8c2ce")
                                                       : QColor("#515962"));
        p.setColor(QPalette::Highlight, contrast ? ink
                                        : dark   ? QColor("#394f69")
                                                 : QColor("#164e84"));
        p.setColor(QPalette::HighlightedText, contrast ? paper : QColor(Qt::white));
        p.setColor(QPalette::Link, contrast ? ink : dark ? QColor("#9cd2ff") : QColor("#164e84"));
    }
    setPalette(p);
}

void Workspace::zoom(int percent) {
    magnification = qBound(100, percent, 200);
    diff->zoom(magnification);
    statusBar()->showMessage(QString("Comparison zoom %1%").arg(magnification), 2500);
}
} // namespace desktop
