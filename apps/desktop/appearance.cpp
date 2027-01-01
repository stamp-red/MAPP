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
    // Let unstyled properties inside the workbench inherit per-window settings.
    QCoreApplication::setAttribute(Qt::AA_UseStyleSheetPropagationInWidgetStyles);
    static auto* inheritance = new DialogPalette(qApp);
    qApp->installEventFilter(inheritance);
}

void Workspace::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::PaletteChange && workbench)
        styleWorkbench();
}

void Workspace::styleWorkbench() {
    // Keep dialogs native. Resolve colors through the window's palette for
    // live system contrast and per-window theme changes.
    const auto p = palette();
    const auto css = QStringLiteral(R"(
        #toolStrip { border-bottom: 1px solid %1; background: %2; }
        QToolButton {
            background: transparent; padding: 5px 11px; border-radius: 4px;
            border: 1px solid %1; min-height: 17px;
        }
        #toolStrip QToolButton[section="true"] {
            padding: 0 11px; min-height: 44px; font-size: 15px;
            border-radius: 0; border: 1px solid transparent;
            border-bottom: 2px solid transparent;
        }
        #toolStrip QToolButton[section="true"][activePane="true"] {
            border-bottom-color: %3;
        }
        #toolStrip QToolButton[toolButtonStyle="ToolButtonIconOnly"] {
            border-color: transparent; padding: 5px;
        }
        QToolButton:hover, #toolStrip QToolButton:hover, QTabBar#profiles::tab:hover {
            background: %4;
        }
        QToolButton:pressed, #toolStrip QToolButton:pressed {
            background: %5; color: %6;
        }
        #runComparison { color: %2; background: %3; font-weight: bold; }
        #runComparison:hover { color: %6; background: %5; }
        #runComparison:focus { border: 3px double %2; padding: 3px 9px; }
        QLineEdit#filter {
            background: %2; padding: 5px 7px; border-radius: 4px;
            border: 1px solid %1;
        }
        QTabBar#profiles::tab {
            border: none; border-bottom: 1px solid %1; padding: 8px 13px; font-size: 14px;
        }
        QTabBar#profiles::tab:selected {
            border-bottom: 2px solid %3; padding-bottom: 7px;
        }
        QHeaderView::section {
            background: %7; color: %8;
            padding: 5px 4px; border: none; border-bottom: 1px solid %1;
        }
        QTableView { border: 1px solid %1; }
        #history::item, #pinnedHistory::item { padding-left: 8px; }
        QPlainTextEdit { background: %2; padding: 2px; border: 1px solid %1; }
        #slots, #details { padding: 3px 0; font-size: 14px; font-weight: 500; }
        #pairing { min-height: 26px; }
        QToolButton:focus, #toolStrip QToolButton:focus, QLineEdit#filter:focus,
        QPlainTextEdit:focus { border-color: %3; }
        QSplitter::handle { background: %1; width: 1px; height: 1px; }
    )")
                         .arg(p.mid().color().name(), p.base().color().name(),
                              p.text().color().name(), p.alternateBase().color().name(),
                              p.highlight().color().name(), p.highlightedText().color().name(),
                              p.window().color().name(), p.windowText().color().name());
    workbench->setStyleSheet(css);
    statusBar()->setStyleSheet(
        QString("QStatusBar { border-top: 1px solid %1; padding: 4px 8px; min-height: 20px; }")
            .arg(p.mid().color().name()));
}

void Workspace::updateAppearance() {
    const auto theme = std::get<std::string>(preferences.resolve("appearance.theme", "").value);
    const auto contrast = std::get<bool>(preferences.resolve("appearance.high_contrast", "").value);
    bool reduced = std::get<bool>(preferences.resolve("appearance.reduced_motion", "").value);
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    reduced |= qApp->styleHints()->accessibility()->motionPreference() ==
               Qt::MotionPreference::ReducedMotion;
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
        const QColor surface = contrast ? paper : dark ? QColor("#151515") : QColor("#f7f7f7");
        const QColor text = contrast ? ink : dark ? QColor("#f5f5f5") : QColor("#171717");
        for (auto role : {QPalette::Window, QPalette::Button, QPalette::ToolTipBase})
            p.setColor(role, surface);
        for (auto role :
             {QPalette::Text, QPalette::WindowText, QPalette::ButtonText, QPalette::ToolTipText})
            p.setColor(role, text);
        p.setColor(QPalette::Base, dark && !contrast ? QColor("#101010") : paper);
        p.setColor(QPalette::Mid, contrast ? ink : dark ? QColor("#474747") : QColor("#bdbdbd"));
        p.setColor(QPalette::AlternateBase, contrast ? paper
                                            : dark   ? QColor("#252525")
                                                     : QColor("#ebebeb"));
        if (!contrast)
            p.setColor(QPalette::Disabled, QPalette::ButtonText,
                       dark ? QColor("#999999") : QColor("#686868"));
        p.setColor(QPalette::PlaceholderText, contrast ? ink
                                              : dark   ? QColor("#bcbcbc")
                                                       : QColor("#555555"));
        p.setColor(QPalette::Highlight, contrast ? ink
                                        : dark   ? QColor("#343434")
                                                 : QColor("#424242"));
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
