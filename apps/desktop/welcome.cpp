#include "chrome.hpp"
#include "workspace.hpp"
#include <QApplication>
#include <QGridLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QShortcut>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTabWidget>
#include <QTableView>
#include <QToolButton>
#include <QVBoxLayout>

namespace desktop {
namespace {
// Optional local artwork lives beside the developer executable, never in the
// current project. A plain mark works without an asset or an image plugin.
class Eclipse final : public QWidget {
    QPixmap still;

  public:
    Eclipse() {
        setObjectName("eclipse");
        setAccessibleName("MAPP");
        setMinimumHeight(96);
        setMaximumHeight(432);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        still.load(QCoreApplication::applicationDirPath() + "/mapp-still.png");
    }

    void paintEvent(QPaintEvent*) override {
        const auto size = QSize(1152, 432).scaled(this->size(), Qt::KeepAspectRatio);
        QRect band(QPoint(), size);
        band.moveCenter(rect().center());
        QPainter p(this);
        if (!still.isNull() && still.size() == QSize(1152, 432)) {
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            p.drawPixmap(band, still);
            return;
        }
        p.setRenderHint(QPainter::Antialiasing);
        const QPointF center(band.center().x(), band.top() + size.height() * .45);
        const auto radius = size.height() * .24;
        QRadialGradient halo(center, radius * 1.65);
        halo.setColorAt(.55, Qt::white);
        halo.setColorAt(.64, QColor(255, 255, 255, 170));
        halo.setColorAt(.76, QColor(255, 255, 255, 30));
        halo.setColorAt(1, Qt::transparent);
        p.fillRect(band, halo);
        p.setPen(Qt::NoPen);
        p.setBrush(Qt::black);
        p.drawEllipse(center, radius, radius);
        QFont wordmark("Georgia");
        wordmark.setStyleHint(QFont::Serif);
        wordmark.setPixelSize(qMax(16, int(size.height() * .15)));
        wordmark.setLetterSpacing(QFont::PercentageSpacing, 145);
        p.setFont(wordmark);
        p.setPen(Qt::white);
        p.drawText(band, Qt::AlignBottom | Qt::AlignHCenter, "MAPP");
    }
};

QLabel* heading(QString caption, bool primary) {
    auto* label = new QLabel(caption);
    label->setAlignment(Qt::AlignCenter);
    label->setWordWrap(true);
    auto font = label->font();
    font.setBold(primary);
    font.setPixelSize(primary ? 28 : 16);
    label->setFont(font);
    if (!primary)
        label->setObjectName("topics");
    return label;
}
} // namespace

void Workspace::showWelcome() {
    if (project || rows.hasSource())
        return;
    if (!welcome) {
        auto* scroll = new QScrollArea;
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidgetResizable(true);
        scroll->setFocusPolicy(Qt::NoFocus);
        auto* canvas = new QWidget;
        canvas->setObjectName("welcome");
        canvas->setAccessibleName("Welcome to MAPP");
        canvas->setAttribute(Qt::WA_StyledBackground);
        canvas->setStyleSheet(R"(
            #welcome { background: black; }
            QLabel { color: #f5f5f5; }
            #topics { color: #bfbfbf; }
            QPushButton, QToolButton {
                color: #f5f5f5; background: transparent; padding: 6px;
                border: 1px solid transparent; border-radius: 6px;
            }
            QPushButton:hover, QToolButton:hover { background: #222; }
            QPushButton:pressed, QToolButton:pressed { background: #333; }
            QPushButton#welcomeOpen { border-color: #9c9c9c; }
            QPushButton#welcomeNew { background: #fafafa; color: black; }
            QPushButton#welcomeNew:hover { background: #ddd; }
            QPushButton#welcomeNew:pressed { background: #bbb; }
            QPushButton:focus, QToolButton:focus, QPushButton#welcomeOpen:focus {
                border: 2px solid white;
            }
            QPushButton#welcomeNew:focus { border: 3px double #171717; }
        )");
        auto* column = new QVBoxLayout(canvas);
        column->setContentsMargins(16, 8, 16, 12);
        column->setSpacing(0);
        auto* prefs = commandButton(commands.action("settings.edit"), {}, Glyph::settings);
        prefs->setObjectName("welcomeSettings");
        column->addWidget(prefs, 0, Qt::AlignRight);
        column->addStretch(1);
        column->addWidget(new Eclipse, 14);
        column->addSpacing(10);
        column->addWidget(heading("Compare files and review changes.", true));
        column->addSpacing(10);
        column->addWidget(heading("History   ·   Compare   ·   Collections   ·   Notebook", false));
        column->addSpacing(26);
        auto* grid = new QGridLayout;
        grid->setHorizontalSpacing(18);
        grid->setVerticalSpacing(14);
        auto make = [&](int row, int col, QString name, QString text, QString id) {
            auto* control = new QPushButton(text);
            control->setObjectName(name);
            control->setFocusPolicy(Qt::StrongFocus);
            control->setMinimumSize(156, row ? 38 : 50);
            control->setMaximumWidth(228);
            control->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            auto type = control->font();
            type.setPixelSize(row ? 16 : 18);
            type.setBold(!row);
            control->setFont(type);
            auto* action = commands.action(id);
            control->setAccessibleName(text.trimmed());
            control->setAccessibleDescription(action->text());
            connect(control, &QPushButton::clicked, action, &QAction::trigger);
            if (row == 1)
                connect(control, &QPushButton::clicked, this, &Workspace::compareInitialPair);
            auto* enter = new QShortcut(QKeySequence(Qt::Key_Return), control);
            enter->setContext(Qt::WidgetShortcut);
            connect(enter, &QShortcut::activated, control, &QPushButton::click);
            auto hint = [control, action] {
                control->setToolTip(action->text() + "   " +
                                    action->shortcut().toString(QKeySequence::NativeText));
            };
            connect(action, &QAction::changed, control, hint);
            hint();
            grid->addWidget(control, row, col);
            return control;
        };
        auto* create = make(0, 0, "welcomeNew", " New project", "file.create_project");
        auto* open = make(0, 1, "welcomeOpen", " Open project", "file.open_project");
        create->setIcon(glyph(Glyph::create, Qt::black));
        open->setIcon(glyph(Glyph::open, Qt::white));
        for (auto* button : {create, open})
            button->setIconSize(QSize(26, 26));
        make(1, 0, "welcomeCompare", "Compare files", "file.text");
        make(1, 1, "welcomeExample", "Try the example  →", "file.delivery");
        auto* controls = new QHBoxLayout;
        controls->addStretch(1);
        controls->addLayout(grid, 12);
        controls->addStretch(1);
        column->addLayout(controls);
        column->addStretch(3);
        scroll->setWidget(canvas);
        welcome = scroll;
        pages->addWidget(scroll);
        auto* escape = new QShortcut(QKeySequence(Qt::Key_Escape), canvas);
        escape->setContext(Qt::WidgetWithChildrenShortcut);
        connect(escape, &QShortcut::activated, this, &Workspace::showWorkbench);
    }
    setWindowTitle("MAPP");
    pages->setCurrentWidget(welcome);
    welcome->findChild<QPushButton*>("welcomeNew")->setFocus();
    if (statusBar()->currentMessage().startsWith("Use "))
        statusBar()->showMessage("Offline workspace");
}

void Workspace::showWorkbench() {
    if (pages->currentWidget() != welcome && mainTabs->currentIndex() == 0)
        return;
    pages->setCurrentIndex(0);
    mainTabs->setCurrentIndex(0);
    setWindowTitle("MAPP   /   Comparison workspace");
    history->setFocus();
    if (!rows.hasSource())
        statusBar()->showMessage(emptyHistory->text());
}

void Workspace::compareInitialPair() {
    // Pin by original ordinal even when History uses a custom display order.
    if (!rows.hasSource() || rows.total() != 2)
        return;
    const auto first = rows.at(0), second = rows.at(1);
    if (!first || !second)
        return;
    slotA = first->ordinal < second->ordinal ? first : second;
    slotB = first->ordinal < second->ordinal ? second : first;
    refreshPins();
    compare();
}
} // namespace desktop
