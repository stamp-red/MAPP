#include "workspace.hpp"
#include "bundle_reader.hpp"
#include "chrome.hpp"
#include "history_table.hpp"
#include "mapp/accounting.hpp"
#include "mapp/import_revision.hpp"
#include "preference_transfer_dialog.hpp"
#include "project_tabs.hpp"
#include "proxy_page.hpp"
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPromise>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStringDecoder>
#include <QStringList>
#include <QStyleHints>
#include <QTableView>
#include <QTabWidget>
#include <QThreadPool>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
#include <QAccessibilityHints>
#endif

namespace desktop {
namespace {
QString startHistory(const CommandRegistry& commands) {
    return QString("Use %1 for the delivery example or %2 for two local texts.")
        .arg(commands.hint("file.delivery"), commands.hint("file.text"));
}
QLabel* label(QString text, QString id) {
    auto* l = new QLabel(text);
    l->setObjectName(id);
    l->setTextFormat(Qt::PlainText);
    l->setWordWrap(true);
    return l;
}
mapp::Revision session() {
    return {QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString(), 1};
}
std::optional<std::string> readText(QString path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    auto bytes = f.read(mapp::ComparisonLimits{}.max_bytes + 1);
    if (f.error() != QFile::NoError)
        return {};
    if (size_t(bytes.size()) > mapp::ComparisonLimits{}.max_bytes)
        throw std::length_error("Text too long");
    return bytes.toStdString();
}
} // namespace
Workspace::Workspace(Preferences& settings, LargeLoader loader)
    : preferences(settings), largeLoader(std::move(loader)) {
    applyTheme();
    if (!largeLoader)
        largeLoader = loadLarge;
    setWindowTitle("MAPP   /   Comparison workspace");
    resize(1200, 750);
    auto* center = new QWidget;
    center->setObjectName("workbench");
    // A monitor change can leave less room than the combined pane minimums.
    // Let the content scroll without forcing the window beyond the work area.
    auto* viewport = new QScrollArea;
    viewport->setWidgetResizable(true);
    viewport->setFrameShape(QFrame::NoFrame);
    viewport->setFocusPolicy(Qt::NoFocus);
    viewport->setWidget(center);
    pages = new QStackedWidget;
    mainTabs = new QTabWidget;
    mainTabs->setObjectName("mainWorkspaceTabs");
    mainTabs->addTab(viewport, "Compare");
    pages->addWidget(mainTabs);
    setCentralWidget(pages);
    auto* stack = new QVBoxLayout(center);
    stack->setContentsMargins(0, 0, 0, 0);
    stack->setSpacing(0);
    auto* strip = new QWidget;
    strip->setObjectName("toolStrip");
    auto* top = new QHBoxLayout(strip);
    top->setContentsMargins(12, 0, 14, 0);
    top->setSpacing(8);
    stack->addWidget(strip);
    auto* contextBar = new QHBoxLayout;
    contextBar->setContentsMargins(16, 8, 14, 0);
    stack->addLayout(contextBar);
    title = label("MAPP   /   Local workspace", "title");
    auto headingFont = title->font();
    headingFont.setBold(true);
    headingFont.setPointSizeF(QFontInfo(headingFont).pointSizeF() * 1.15);
    title->setFont(headingFont);
    contextBar->addWidget(title, 1);
    split = new QSplitter;
    stack->addWidget(split, 1);
    auto* pane = new QWidget;
    auto* side = new QVBoxLayout(pane);
    side->setContentsMargins(14, 10, 12, 12);
    side->setSpacing(9);
    auto* header = new QHBoxLayout;
    side->addLayout(header);
    filter = new QLineEdit;
    filter->setObjectName("filter");
    filter->setPlaceholderText("Filter history");
    filter->setClearButtonEnabled(true);
    filter->addAction(glyph(Glyph::search, QColor("#909090")), QLineEdit::LeadingPosition);
    filter->setAccessibleName("Filter history by source");
    header->addWidget(filter, 1);
    visible = label("", "visibleRows");
    header->addWidget(visible);
    filterConditions = new QPushButton;
    filterConditions->setFocusPolicy(Qt::StrongFocus);
    filterConditions->hide();
    side->addWidget(filterConditions);
    connect(filterConditions, &QPushButton::clicked, this, &Workspace::editConditions);
    emptyHistory = label({}, "emptyHistory");
    side->addWidget(emptyHistory);
    recoverHistory = new QPushButton;
    recoverHistory->setObjectName("recoverHistory");
    recoverHistory->setFocusPolicy(Qt::StrongFocus);
    recoverHistory->hide();
    side->addWidget(recoverHistory, 0, Qt::AlignLeft);
    connect(recoverHistory, &QPushButton::clicked, this, [this] {
        if (!rows.hasSource() || rows.total())
            return;
        if (rows.snapshot().rows.empty()) {
            reviewExclusions();
        } else {
            clearFilters();
            filter->setFocus();
        }
    });
    historyPane = new HistoryPane(rows);
    history = historyPane->mainView();
    side->addWidget(historyPane, 2);
    details = label("No occurrence selected", "details");
    side->addWidget(details);
    preview = new QPlainTextEdit;
    preview->setObjectName("sourcePreview");
    preview->setFont(sourceFont());
    preview->document()->setDocumentMargin(9);
    preview->setReadOnly(true);
    preview->setAccessibleName("Selected text");
    preview->setTabChangesFocus(true);
    preview->setMaximumHeight(130);
    side->addWidget(preview, 1);
    auto* actions = new QHBoxLayout;
    side->addLayout(actions);
    auto* right = new QWidget;
    auto* panel = new QVBoxLayout(right);
    panel->setContentsMargins(12, 10, 14, 12);
    panel->setSpacing(7);
    slotInfo = label("A   Unassigned     /     B   Unassigned", "slots");
    projectTabs = new ProjectTabs(*this);
    panel->addWidget(projectTabs);
    panel->addWidget(slotInfo);
    diff = new Comparison;
    connect(diff, &Comparison::reviewTextRequested, this, &Workspace::reviewUnavailableText);
    panel->addWidget(diff, 1);
    // Build the proxy page when selected. Its separate comparison widgets must
    // not enter the existing comparison workspace's keyboard/focus traversal.
    auto* proxyPlaceholder = new QWidget;
    mainTabs->addTab(proxyPlaceholder, "Proxy");
    connect(mainTabs, &QTabWidget::currentChanged, this,
            [this, proxyPlaceholder](int index) {
                if (index != 1 || proxyPage)
                    return;
                proxyPage = new ProxyPage(*this);
                QSignalBlocker blocked(mainTabs);
                mainTabs->removeTab(1);
                delete proxyPlaceholder;
                mainTabs->insertTab(1, proxyPage, "Proxy");
                mainTabs->setCurrentIndex(1);
            });
    split->addWidget(pane);
    split->addWidget(right);
    split->setSizes({390, 740});
    menuBar()->setNativeMenuBar(false);
    auto* file = menuBar()->addMenu("&File");
    auto* projects = menuBar()->addMenu("&Project");
    auto* view = menuBar()->addMenu("&History");
    auto* compareMenu = menuBar()->addMenu("&Compare");
    auto* proxyMenu = menuBar()->addMenu("Pro&xy");
    auto add = [this](QMenu* menu, QString id, QString name, QString key, auto fn,
                      QString alias = {}) {
        auto* action = commands.add(menu, id, name, key, alias);
        connect(action, &QAction::triggered, this, fn);
        return action;
    };
    auto button = [](QHBoxLayout* layout, QAction* action, QString text, bool showKey = false) {
        auto* b = new QToolButton;
        b->setDefaultAction(action);
        auto updateLabel = [=] {
            auto key = action->shortcut().toString();
            b->setText(showKey && !key.isEmpty() ? text + "   " + key : text);
        };
        QObject::connect(action, &QAction::changed, b, updateLabel);
        updateLabel();
        b->setAccessibleName(text);
        b->setAccessibleDescription(action->text());
        b->setFocusPolicy(Qt::StrongFocus);
        layout->addWidget(b);
        return b;
    };
    button(contextBar,
           add(file, "file.delivery", "Open delivery example", "Ctrl+D", [this] { delivery(); }),
           "Delivery", true);
    add(file, "file.text", "Open text pair", "Ctrl+O", [this] {
        auto a = QFileDialog::getOpenFileName(this, "Open before text");
        if (a.isEmpty())
            return;
        auto b = QFileDialog::getOpenFileName(this, "Open after text");
        if (!b.isEmpty())
            openPair(a, b);
    });
    add(file, "file.bundle", "Open received bundle…", "", [this] {
        const auto path = QFileDialog::getOpenFileName(this, "Open received bundle", {},
                                                       "Bundle (*.mappbundle);;All files (*)");
        if (!path.isEmpty()) {
            auto* dialog = bundleReader(path, this);
            restoreFocusOnClose(dialog);
            dialog->open();
        }
    });
    add(file, "file.large", "Open Large v1 example", "Ctrl+L", [this] {
        auto path = QFileDialog::getOpenFileName(this, "Open the generated Large v1 archive");
        if (!path.isEmpty())
            openLarge(path);
    });
    add(file, "file.diagnostics", "Review diagnostics…", "", [this] { reviewDiagnostics(); });
    add(projects, "window.new", "New window", "Ctrl+N", [this] {
        auto* other = new Workspace(preferences);
        other->setAttribute(Qt::WA_DeleteOnClose);
        other->showWelcome();
        other->show();
    });
    add(projects, "file.create_project", "Create project", "Ctrl+Shift+N",
        [this] { chooseProject(true); });
    add(projects, "file.open_project", "Open project", "Ctrl+Shift+O",
        [this] { chooseProject(false); });
    add(projects, "write.commit", "Commit text pair", "Ctrl+Alt+S", [this] { commitPair(); });
    add(projects, "project.recover", "Recover last commit", "Ctrl+Shift+R",
        [this] { recoverProject(); });
    auto* exportAction =
        add(projects, "project.export", "Review export…", "Ctrl+E", [this] { reviewExport(); });
    add(projects, "project.receipts", "Export receipts…", "", [this] { showReceipts(); });
    add(projects, "project.backup", "Back up revision…", "", [this] { backupDialog(false); });
    add(projects, "file.restore", "Validate or restore backup…", "",
        [this] { backupDialog(true); });
    add(projects, "project.storage", "Storage and retention…", "", [this] { showStorage(); });
    add(projects, "write.delete", "Delete local project…", "", [this] { deleteProject(); });
    add(projects, "project.close", "Close project", "Ctrl+W", [this] { closeProject(); });
    add(proxyMenu, "proxy.open", "Open Proxy workspace", "Ctrl+Alt+P",
        [this] {
            showWorkbench();
            mainTabs->setCurrentIndex(1);
            if (proxyPage)
                proxyPage->showProxy();
        });
    add(projects, "write.snapshot", "Save comparison snapshot…", "Ctrl+Alt+N",
        [this] { saveNote(); });
    add(projects, "project.notebook", "Open notebook", "Ctrl+Shift+B", [this] { notebook(); });
    add(projects, "project.collections", "Collections…", "Ctrl+Shift+G",
        [this] { showCollections(); });
    for (bool redo : {false, true}) {
        const QString verb = redo ? "Redo" : "Undo";
        auto* action =
            add(projects, redo ? "edit.redo" : "edit.undo", verb, redo ? "Ctrl+Shift+Z" : "Ctrl+Z",
                [this, redo, verb] {
                    if (!project || project->read_only())
                        return;
                    const auto operation = edits.nextAction(redo);
                    if (edits.apply(redo))
                        statusBar()->showMessage(verb + " complete · " + operation);
                    else
                        statusBar()->showMessage(
                            "Cannot apply this edit. Check for changed files or locked settings.");
                });
        action->setAutoRepeat(false);
        auto update = [this, redo, verb, action] {
            const auto operation = edits.nextAction(redo);
            action->setEnabled(!operation.isEmpty());
            action->setText(verb + (operation.isEmpty() ? " project edit" : " " + operation));
        };
        connect(&edits, &ProjectEdits::changed, this, update);
        update();
    }
    add(projects, "project.new_tab", "New comparison tab", "Ctrl+Alt+T",
        [this] { projectTabs->add(); });
    add(projects, "project.next_tab", "Next comparison tab", "Ctrl+Tab",
        [this] { projectTabs->next(); });
    add(projects, "project.close_tab", "Close comparison tab", "Ctrl+Alt+W",
        [this] { projectTabs->closeCurrent(); });
    add(projects, "project.reset_workspace", "Reset project workspace", "Ctrl+Shift+0",
        [this] { projectTabs->reset(); });
    add(view, "settings.edit", "Preferences", "Ctrl+,", [this] { settingsDialog(); });
    add(view, "settings.export", "Export selected preferences…", "", [this] {
        const auto id = projectId();
        const auto path =
            QFileDialog::getSaveFileName(this, "Export selected preferences to a new file", {},
                                         "Portable preferences (*.json);;All files (*)", nullptr,
                                         QFileDialog::DontConfirmOverwrite);
        if (!path.isEmpty() && id == projectId())
            showPreferenceExport(this, preferences, path, id, [this] { return projectId(); });
        activateWindow();
    })->setObjectName("preferencesExportAction");
    add(view, "settings.import", "Import preferences…", "", [this] {
        const auto id = projectId();
        const auto path = QFileDialog::getOpenFileName(
            this, "Open portable preferences", {}, "Portable preferences (*.json);;All files (*)");
        if (!path.isEmpty() && id == projectId())
            showPreferenceImport(this, preferences, path, id, [this] { return projectId(); });
        activateWindow();
    })->setObjectName("preferencesImportAction");
    auto* layoutAction = add(view, "history.table", "Customize history table", "", [this] {
        const auto id = projectId();
        QPointer<QWidget> prior = focusWidget();
        const auto source = rows.revision();
        customizeHistory(this, preferences, id, [this, id] { return projectId() == id; });
        activateWindow();
        if (prior && prior->isVisible() && source == rows.revision())
            prior->setFocus();
    });
    layoutAction->setObjectName("historyLayoutAction");
    add(view, "history.sort", "Use configured sorting", "", [this] {
        recalledSort.reset();
        reverse->setChecked(false);
        reorder();
    });
    add(view, "history.focus", "Focus history", "Ctrl+H", [this] {
        showWorkbench();
        mainTabs->setCurrentIndex(0);
        history->setFocus();
    });
    add(view, "history.fields", "Inspect saved fields", "Ctrl+I", [this] { inspectFields(); });
    add(view, "history.document", "Inspect document…", "Ctrl+Alt+I", [this] { inspectDocument(); });
    add(view, "history.representations", "Text representations…", "Ctrl+Alt+U",
        [this] { inspectText(); });
    add(view, "history.timeline", "Duration timeline", "Ctrl+T", [this] { showTimeline(); });
    add(view, "project.events", "Event conversations…", "Ctrl+Shift+E", [this] { showEvents(); });
    add(view, "history.search", "Search text…", "Ctrl+Alt+F", [this] { searchText(); });
    auto* copyRow =
        add(view, "history.copy", "Copy selected row…", "Ctrl+Shift+C", [this] { copyHistory(); });
    historyPane->reviewCopyKeys(copyRow);
    add(view, "history.filter", "Filter history", "Ctrl+F", [this] {
        showWorkbench();
        mainTabs->setCurrentIndex(0);
        filter->setFocus();
        filter->selectAll();
    });
    add(view, "history.conditions", "Build history filter…", "Ctrl+Shift+F",
        [this] { editConditions(); });
    add(view, "history.clear", "Clear history filters", "", [this] { clearFilters(); });
    reverse = add(view, "history.reverse", "Reverse source order", "Ctrl+R", [this] { reorder(); });
    reverse->setCheckable(true);
    add(view, "history.save", "Save named view", "Ctrl+S", [this] { saveView(); });
    add(view, "history.recall", "Recall named view", "Ctrl+Shift+S", [this] { recall(); });
    add(view, "history.more", "Load next page", "Ctrl+PgDown", [this] {
        if (rows.canFetchMore())
            rows.fetchMore();
        else
            statusBar()->showMessage("All matching rows are loaded.");
    });
    button(actions,
           add(compareMenu, "compare.assign_a", "Assign A", "Alt+A", [this] { assign(true); }),
           "Pin A");
    button(actions,
           add(compareMenu, "compare.assign_b", "Assign B", "Alt+B", [this] { assign(false); }),
           "Pin B");
    auto* run =
        add(compareMenu, "compare.text", "Compare texts", "Ctrl+Return", [this] { compare(); });
    button(actions, run, "Compare", true)->setObjectName("runComparison");
    add(compareMenu, "compare.bytes", "Compare preserved bytes", "Ctrl+B",
        [this] { compareBytes(); });
    add(compareMenu, "compare.fields", "Compare saved fields", "Ctrl+Shift+I",
        [this] { compareFields(); });
    add(compareMenu, "project.pair_cases", "Pair saved cases", "Ctrl+Shift+P",
        [this] { pairCases(); });
    add(compareMenu, "compare.read", "Linear reading view", "Ctrl+Shift+L",
        [this] { readingView(); });
    add(compareMenu, "compare.next_region", "Next comparison region", "F6", [this] {
        showWorkbench();
        mainTabs->setCurrentIndex(0);
        diff->focusRegion(false);
    });
    add(compareMenu, "compare.previous_region", "Previous comparison region", "Shift+F6", [this] {
        showWorkbench();
        mainTabs->setCurrentIndex(0);
        diff->focusRegion(true);
    });
    add(
        compareMenu, "window.zoom_in", "Zoom in", "Ctrl++", [this] { zoom(magnification + 25); },
        "Ctrl+=");
    add(compareMenu, "window.zoom_out", "Zoom out", "Ctrl+-", [this] { zoom(magnification - 25); });
    add(compareMenu, "window.zoom_reset", "Reset zoom", "Ctrl+0", [this] { zoom(100); });
    auto* navigation = new QHBoxLayout;
    panel->addLayout(navigation);
    button(
        navigation,
        add(compareMenu, "compare.swap", "Swap A and B", "Ctrl+Shift+X", [this] { swapSides(); }),
        "Swap A / B");
    button(navigation,
           add(compareMenu, "compare.jump_a", "Jump to source A", "Ctrl+1", [this] { jump(true); }),
           "Source A");
    button(
        navigation,
        add(compareMenu, "compare.jump_b", "Jump to source B", "Ctrl+2", [this] { jump(false); }),
        "Source B");
    navigation->addStretch();
    add(compareMenu, "compare.pairing", "Switch pairing", "Ctrl+J", [this] {
        if (diff->table->isVisible() && !diff->flip())
            statusBar()->showMessage(
                QString("%1 switches between available pairings in Ordered lines.")
                    .arg(commands.hint("compare.pairing")),
                3000);
    });
    add(view, "settings.shortcuts", "Keyboard shortcuts…", "", [this] {
        QPointer<QWidget> prior = focusWidget();
        commands.edit(this, preferences);
        activateWindow();
        if (prior)
            prior->setFocus();
    });
    auto* paletteAction = commands.add(view, "window.palette", "Command palette", "Ctrl+K");
    connect(paletteAction, &QAction::triggered, this, &Workspace::paletteDialog,
            Qt::QueuedConnection);
    top->addWidget(commandButton(commands.action("window.new"), {}, Glyph::ring));
    auto tab = [&](QString id, QString label, Glyph icon) {
        auto* tool = commandButton(commands.action(id), label, icon);
        tool->setObjectName("nav" + label);
        tool->setProperty("section", true);
        sectionButtons << tool;
        top->addWidget(tool);
        return tool;
    };
    auto* historyTab = tab("history.focus", "History", Glyph::history);
    auto* compareTab = tab("compare.next_region", "Compare", Glyph::compare);
    tab("project.collections", "Collections", Glyph::collection);
    tab("project.notebook", "Notebook", Glyph::book);
    top->addStretch();
    top->addWidget(commandButton(paletteAction, {}, Glyph::command));
    top->addWidget(commandButton(commands.action("settings.edit"), {}, Glyph::settings));
    top->addWidget(commandButton(exportAction, "Review export", Glyph::upload));
    // Both panes remain visible. Show the last active pane while a menu is open.
    connect(qApp, &QApplication::focusChanged, this,
            [pane, right, historyTab, compareTab](QWidget*, QWidget* now) {
                if (!now || !(pane->isAncestorOf(now) || right->isAncestorOf(now)))
                    return;
                auto active = [now](QWidget* region, QToolButton* tool) {
                    if (tool->property("activePane").toBool() == region->isAncestorOf(now))
                        return;
                    tool->setProperty("activePane", region->isAncestorOf(now));
                    tool->style()->unpolish(tool);
                    tool->style()->polish(tool);
                    tool->update();
                };
                active(pane, historyTab);
                active(right, compareTab);
            });
    workbench = center;
    styleWorkbench();
    commands.setProjectState(false, false);
    auto loadKeys = [this] {
        const auto warning = commands.load(preferences);
        if (!rows.hasSource() || (rows.snapshot().rows.empty() && rows.snapshot().skipped.empty()))
            emptyHistory->setText(startHistory(commands));
        if (!warning.isEmpty())
            statusBar()->showMessage(warning);
        else if (!rows.hasSource())
            statusBar()->showMessage(startHistory(commands));
    };
    connect(&preferences, &Preferences::shortcutsChanged, this, loadKeys);
    connect(history->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex& i) {
                if (i.isValid()) {
                    chosen = rows.at(i.row());
                    refresh();
                }
            });
    connect(filter, &QLineEdit::textChanged, this, &Workspace::reorder);
    connect(filter, &QLineEdit::returnPressed, history, [this] { history->setFocus(); });
    connect(&rows, &QAbstractItemModel::rowsInserted, this, [this] {
        statusBar()->showMessage(QString("%1 of %2 rows   /   %3")
                                     .arg(rows.rowCount())
                                     .arg(rows.total())
                                     .arg(context()));
    });
    loadKeys();
    connect(&preferences, &Preferences::changed, this, &Workspace::showPreferences);
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    auto* hints = qApp->styleHints()->accessibility();
    nativeContrast = hints->contrastPreference() == Qt::ContrastPreference::HighContrast;
    connect(hints, &QAccessibilityHints::contrastPreferenceChanged, this,
            [this](Qt::ContrastPreference preference) {
                nativeContrast = preference == Qt::ContrastPreference::HighContrast;
                updateAppearance();
            });
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    connect(hints, &QAccessibilityHints::motionPreferenceChanged, this,
            &Workspace::updateAppearance);
#endif
#endif
    showPreferences();
    history->setFocus();
}
Workspace::~Workspace() {
    cancelLarge();
    if (proxyPage)
        (void)proxyPage->shutdownForProjectChange();
    if (project)
        projectTabs->save();
}
void Workspace::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    for (auto* button : sectionButtons)
        button->setToolButtonStyle(width() < 860 ? Qt::ToolButtonIconOnly
                                                 : Qt::ToolButtonTextBesideIcon);
    split->setOrientation(width() < 800 ? Qt::Vertical : Qt::Horizontal);
}
void Workspace::delivery() {
    showSource(texts("standard\nstandard\nexpress\n", "standard\nexpress\n"), session(),
               "Delivery example");
    draft = true;
}
void Workspace::openPair(const QString& a, const QString& b) {
    cancelLarge();
    try {
        showSource(texts(readText(a), readText(b)), session(), "Local texts");
        draft = true;
    } catch (const std::length_error&) {
        importFailure = ImportFailure::textLimit;
        statusBar()->showMessage("Use two texts up to 16 MiB each.");
    }
}
void Workspace::cancelLarge() {
    largeStop.request_stop();
    largeInFlight = false;
    ++generation;
}
void Workspace::openLarge(QString path) {
    cancelLarge();
    const auto limit = importLimit();
    if (!limit) {
        importFailure = ImportFailure::retention;
        statusBar()->showMessage(
            "Cannot read the project retention policy. Check Storage and retention.");
        return;
    }
    largeStop = std::stop_source{};
    const auto token = largeStop.get_token();
    const auto ticket = generation;
    const auto owner = projectId();
    const auto revision = rows.revision();
    statusBar()->showMessage("Checking and reading Large v1…");
    largeInFlight = true;
    auto* watcher = new QFutureWatcher<std::optional<Snapshot>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, ticket, owner, revision, token] {
        watcher->deleteLater();
        if (token.stop_requested() || ticket != generation || owner != projectId() ||
            revision != rows.revision())
            return;
        largeInFlight = false;
        if (watcher->future().resultCount() == 0) {
            importFailure = ImportFailure::largeRead;
            statusBar()->showMessage("Could not complete Large import.");
            return;
        }
        auto result = watcher->future().takeResult();
        if (result) {
            QString name = "Large v1";
            if (result->evicted)
                name += QString(" · %1 earlier rows evicted").arg(result->evicted);
            showSource(std::move(*result), session(), name);
        } else {
            importFailure = ImportFailure::largeRead;
            statusBar()->showMessage("Use the original Large v1 archive generated by har_corpora.");
        }
    });
    auto job = std::make_shared<QPromise<std::optional<Snapshot>>>();
    watcher->setFuture(job->future());
    const auto loader = largeLoader;
    try {
        QThreadPool::globalInstance()->start([job, path = std::move(path), loader, token,
                                              capacity = size_t(*limit)] {
            job->start();
            try {
                std::optional<Snapshot> result;
                if (!token.stop_requested())
                    result = loader(path, token);
                if (!token.stop_requested() && result && capacity && result->rows.size() > capacity)
                    result = mapp::freeze_bounded(*result, capacity);
                if (token.stop_requested())
                    result.reset();
                job->addResult(std::move(result));
            } catch (...) {
                // A worker failure is reported as an unsuccessful import only in
                // its still-active project; no exception crosses the Qt thread.
                try {
                    job->addResult(std::optional<Snapshot>{});
                } catch (...) {
                    // Even a failed result allocation must finish this watcher.
                }
            }
            job->finish();
        });
    } catch (...) {
        largeStop.request_stop();
        largeInFlight = false;
        watcher->deleteLater();
        importFailure = ImportFailure::largeStart;
        statusBar()->showMessage("Could not start Large import.");
    }
}
void Workspace::showSource(Snapshot data, mapp::Revision revision, QString name,
                           bool preserveWorkspaceTab) {
    showWorkbench();
    if (!preserveWorkspaceTab)
        mainTabs->setCurrentIndex(0);
    if (!project || revision.project != project->id())
        projectTabs->suspend();
    emit sourceChanging();
    importFailure = ImportFailure::none;
    commands.setProjectState(bool(project), project && !project->read_only());
    edits.setOwner(project && !project->read_only() ? QString::fromStdString(project->id())
                                                    : QString{});
    if (project)
        setWindowTitle("MAPP   /   " + QString::fromStdString(project->id()) +
                       (project->read_only() ? "   /   Read-only" : ""));
    cancelLarge();
    draft = false;
    views.clear();
    recalledSort.reset();
    chosen.reset();
    slotA.reset();
    slotB.reset();
    diff->clear();
    QSignalBlocker guard(filter);
    filter->clear();
    rules = {};
    filterConditions->hide();
    reverse->setChecked(false);
    if (project && revision.project != project->id())
        name += " (session only)";
    title->setText(project ? QString("MAPP   /   %1   ·   %2").arg(context(), name)
                   : revision.number
                       ? QString("MAPP   /   %1   ·   r%2").arg(name).arg(revision.number)
                       : "MAPP   /   " + name);
    rows.reset(std::move(data), std::move(revision));
    showPreferences();
    history->setCurrentIndex(historyPane->indexForRow(0));
    history->setFocus();
    refresh();
}
QString Workspace::describe(const std::optional<Identity>& id) const {
    if (!id)
        return "Unassigned";
    auto* r = rows.lookup(*id);
    if (!r)
        return "Missing occurrence";
    return QString("#%1  %2  ·  %3%4")
        .arg(id->ordinal)
        .arg(QString::fromStdString(r->route), availability(*r),
             rows.position(*id) < 0 ? "  (hidden)" : "");
}
void Workspace::refreshPins() {
    slotInfo->setText("A   " + describe(slotA) + "      /      B   " + describe(slotB));
}
void Workspace::refresh() {
    refreshPins();
    emptyHistory->setVisible(!rows.total());
    recoverHistory->setVisible(!rows.total() && rows.hasSource() &&
                               (!rows.snapshot().rows.empty() || !rows.snapshot().skipped.empty()));
    if (!rows.total()) {
        if (rows.hasSource() && !rows.snapshot().rows.empty()) {
            emptyHistory->setText("The filter hides all history rows. Clear it to see them again.");
            recoverHistory->setText("Clear filter");
        } else if (rows.hasSource() && !rows.snapshot().skipped.empty()) {
            emptyHistory->setText(
                "No rows were retained. Review skipped entries and retention limits.");
            recoverHistory->setText("Review import exclusions");
        } else {
            emptyHistory->setText(startHistory(commands));
        }
    }
    auto* r = chosen ? rows.lookup(*chosen) : nullptr;
    details->setText(r ? describe(chosen) : "No occurrence selected");
    preview->setPlainText(r && r->body == mapp::har::BodyState::present
                              ? QString::fromStdString(r->text)
                              : QString());
    statusBar()->showMessage(
        QString("%1 of %2 rows   /   %3   /   %4")
            .arg(rows.rowCount())
            .arg(rows.total())
            .arg(historySortDescription(currentHistorySort(), reverse->isChecked()))
            .arg(context()));
}
void Workspace::reviewExclusions() {
    const auto& source = rows.snapshot();
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("Import exclusions");
    dialog->resize(520, 360);
    auto* layout = new QVBoxLayout(dialog);
    layout->addWidget(label("Excluded entries did not pass import review. Invalid entries could "
                            "not be read. Oversized entries exceeded an import or retention limit.",
                            "exclusionHelp"));
    auto* report = new QPlainTextEdit;
    report->setObjectName("exclusionReport");
    report->setAccessibleName("Skipped entries by source number");
    report->setReadOnly(true);
    report->setTabChangesFocus(true);
    const auto counts = mapp::account(source);
    auto text = QString::fromStdString(mapp::describe_import(
        mapp::ImportedRevision{rows.revision(), counts.admitted, source.skipped}));
    if (counts.evicted)
        text.prepend(
            QString("evicted %1 | retained %2\n").arg(counts.evicted).arg(counts.retained));
    report->setPlainText(text);
    layout->addWidget(report);
    auto* close = new QDialogButtonBox(QDialogButtonBox::Close);
    layout->addWidget(close);
    connect(close, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(this, &Workspace::sourceChanging, dialog, &QDialog::reject);
    restoreFocusOnClose(dialog);
    dialog->open();
    report->setFocus();
}

void Workspace::reviewUnavailableText() {
    if (!slotA || !slotB)
        return;
    const auto id = rows.lookup(*slotA)->body != mapp::har::BodyState::present ? *slotA : *slotB;
    if (rows.position(id) < 0)
        clearFilters();
    const auto pos = rows.position(id);
    while (pos >= rows.rowCount() && rows.canFetchMore())
        rows.fetchMore();
    history->setCurrentIndex(historyPane->indexForRow(pos));
    history->setFocus();
}

const std::vector<mapp::HistorySort>& Workspace::currentHistorySort() const {
    return recalledSort ? *recalledSort : rows.sort();
}
void Workspace::clearFilters() {
    QSignalBlocker guard(filter);
    filter->clear();
    rules = {};
    reorder();
}
void Workspace::reorder() {
    auto previous = chosen;
    int active = 0;
    for (const auto& group : rules.groups)
        for (const auto& clause : group.conditions)
            active += clause.enabled;
    filterConditions->setText(QString("Edit filter · Active conditions %1").arg(active));
    filterConditions->setVisible(!rules.groups.empty());
    rows.arrange({filter->text(), reverse->isChecked(), recalledSort, rules});
    if (previous) {
        int pos = rows.position(*previous);
        while (pos >= rows.rowCount() && rows.canFetchMore())
            rows.fetchMore();
        history->setCurrentIndex(historyPane->indexForRow(pos));
        chosen = previous;
    }
    historyPane->showSort(currentHistorySort(), reverse->isChecked());
    refresh();
}
void Workspace::assign(bool a) {
    if (!chosen || rows.position(*chosen) < 0) {
        statusBar()->showMessage("Select a visible occurrence first.");
        return;
    }
    (a ? slotA : slotB) = chosen;
    diff->clear(
        !slotA ? QString("Select a history row and use %1 to assign A.")
                     .arg(commands.hint("compare.assign_a"))
        : !slotB
            ? QString("Select a history row and use %1 to assign B.")
                  .arg(commands.hint("compare.assign_b"))
            : QString("Use %1 to compare the assigned texts.").arg(commands.hint("compare.text")));
    projectTabs->remember();
    refresh();
}
void Workspace::compare() {
    auto* a = slotA ? rows.lookup(*slotA) : nullptr;
    auto* b = slotB ? rows.lookup(*slotB) : nullptr;
    if (!a || !b) {
        diff->clear();
        return;
    }
    diff->compare(*a, *b);
    if (diff->table->model()->rowCount()) {
        diff->table->setCurrentIndex(diff->table->model()->index(0, 1));
        diff->table->setFocus();
    }
}
void Workspace::swapSides() {
    if (!slotA || !slotB) {
        statusBar()->showMessage("Set both A and B before swapping.", 3000);
        return;
    }
    std::swap(slotA, slotB);
    refreshPins();
    if (!diff->swapSides())
        compare();
    projectTabs->remember();
}

void Workspace::restoreFocusOnClose(QDialog* dialog) {
    QPointer<QWidget> prior = focusWidget();
    const auto source = rows.revision();
    connect(dialog, &QDialog::finished, this, [this, prior, source] {
        if (prior && prior->isVisible() && rows.revision() == source) {
            activateWindow();
            prior->setFocus();
        }
    });
}

void Workspace::jump(bool a) {
    const auto& id = a ? slotA : slotB;
    const auto* record = id ? rows.lookup(*id) : nullptr;
    const auto* line = diff->currentLine(a);
    if (!line || !record || record->body != mapp::har::BodyState::present) {
        statusBar()->showMessage("Select an Ordered lines row with text on that side.", 3000);
        return;
    }

    // Open the pinned source directly. Do not replace the user's History
    // selection or clear a filter just to reach an occurrence outside it.
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("Source occurrence");
    dialog->resize(680, 430);
    auto* layout = new QVBoxLayout(dialog);
    const auto anchor = QString("Line %1  ·  UTF-8 bytes [%2, %3)  ·  r%4")
                            .arg(line->id.ordinal)
                            .arg(line->begin)
                            .arg(line->end)
                            .arg(id->revision.number);
    const auto heading = QString(a ? "A" : "B") + "  ·  " + describe(id) + "\n" + anchor + "  ·  " +
                         QString::fromStdString(id->revision.project);
    layout->addWidget(label(heading, "sourceLocation"));
    auto* text = new QPlainTextEdit;
    text->setObjectName("sourceText");
    text->setAccessibleName(heading);
    text->setReadOnly(true);
    text->setLineWrapMode(QPlainTextEdit::NoWrap);
    text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    text->setTabChangesFocus(true);
    layout->addWidget(text);

    // Split on validated byte boundaries, then measure the actual document
    // positions. UTF-16 cursor offsets and normalized CRLF are not byte offsets.
    const auto& bytes = record->text;
    QTextCursor cursor(text->document());
    QStringDecoder decode(QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom);
    auto append = [&](size_t from, size_t to) {
        cursor.insertText(decode(QByteArrayView(bytes.data() + from, qsizetype(to - from))));
    };
    append(0, line->begin);
    const int start = cursor.position();
    append(line->begin, line->end);
    const int end = cursor.position();
    append(line->end, bytes.size());
    cursor.setPosition(start);
    cursor.setPosition(end, QTextCursor::KeepAnchor);
    text->setTextCursor(cursor);
    auto* back = new QPushButton("Back to comparison");
    layout->addWidget(back);
    connect(back, &QPushButton::clicked, dialog, &QDialog::accept);
    auto* table = diff->table;
    // A source replacement is not a user return. Dismiss without asking
    // the window manager to activate this workspace over another project.
    connect(table->model(), &QAbstractItemModel::modelAboutToBeReset, dialog, [dialog] {
        dialog->hide();
        dialog->deleteLater();
    });
    const QPersistentModelIndex current(table->currentIndex());
    const auto selection = table->selectionModel()->selection();
    const int y = table->verticalScrollBar()->value();
    const int x = table->horizontalScrollBar()->value();
    restoreFocusOnClose(dialog);
    connect(dialog, &QDialog::finished, this, [table, current, selection, y, x] {
        if (!current.isValid())
            return;
        // The current column and the highlighted rows can change independently.
        // Restore both before the scrollbars, since moving the cell can scroll.
        auto* model = table->selectionModel();
        model->setCurrentIndex(current, QItemSelectionModel::NoUpdate);
        model->select(selection, QItemSelectionModel::ClearAndSelect);
        table->verticalScrollBar()->setValue(y);
        table->horizontalScrollBar()->setValue(x);
    });
    dialog->open();
    dialog->activateWindow();
    text->setFocus();
    text->centerCursor();
}

void Workspace::saveView() {
    if (!chosen || rows.position(*chosen) < 0) {
        statusBar()->showMessage("Select a visible row to save a view.");
        return;
    }
    const auto ticket = generation;
    auto name = QInputDialog::getText(this, "Save named view", "Name for this session").trimmed();
    activateWindow();
    if (name.isEmpty() || ticket != generation || !chosen)
        return;
    views.insert(name,
                 {{filter->text(), reverse->isChecked(), currentHistorySort(), rules}, *chosen});
    statusBar()->showMessage("View saved until you replace the source or close this window.");
}
void Workspace::recall() {
    if (views.isEmpty()) {
        statusBar()->showMessage(
            QString("Use %1 to save a view first.").arg(commands.hint("history.save")));
        return;
    }
    auto name =
        QInputDialog::getItem(this, "Recall named view", "Session view", views.keys(), 0, false);
    activateWindow();
    if (!views.contains(name))
        return;
    auto saved = views.value(name);
    if (!rows.lookup(saved.choice))
        return;
    QSignalBlocker guard(filter);
    filter->setText(saved.order.filter);
    rules = saved.order.rules;
    reverse->setChecked(saved.order.reverse);
    recalledSort = saved.order.sort;
    chosen = saved.choice;
    reorder();
    history->setFocus();
}
void Workspace::paletteDialog() {
    QPointer<QWidget> prior = focusWidget();
    QDialog dialog(this);
    dialog.setWindowTitle("Commands");
    dialog.resize(450, 400);
    auto* layout = new QVBoxLayout(&dialog);
    auto* search = new QLineEdit;
    search->setAccessibleName("Search commands");
    search->setPlaceholderText("Type a command, then press Enter");
    auto* list = new QListWidget;
    list->setAccessibleName("Matching commands");
    layout->addWidget(search);
    layout->addWidget(list);
    const auto available = commands.available();
    auto update = [&] {
        list->clear();
        for (auto* action : available) {
            if (!action->text().contains(search->text(), Qt::CaseInsensitive))
                continue;
            auto* item =
                new QListWidgetItem(action->text() + "     " + action->shortcut().toString(), list);
            item->setData(Qt::UserRole, available.indexOf(action));
        }
        list->setCurrentRow(0);
    };
    update();
    connect(search, &QLineEdit::textChanged, &dialog, update);
    connect(search, &QLineEdit::returnPressed, &dialog, &QDialog::accept);
    connect(list, &QListWidget::itemActivated, &dialog, &QDialog::accept);
    search->setFocus();
    const auto accepted = dialog.exec() == QDialog::Accepted;
    activateWindow();
    if (prior)
        prior->setFocus();
    if (accepted && list->currentItem())
        available.at(list->currentItem()->data(Qt::UserRole).toInt())->trigger();
}
std::string Workspace::projectId() const {
    return project ? project->id() : std::string{};
}

void Workspace::showPreferences() {
    updateAppearance();
    auto effective = preferences.resolve(visibleRows, projectId());
    int count = int(std::get<std::int64_t>(effective.value));
    visible->setWordWrap(!preferences.warning().isEmpty());
    const QString state = preferences.warning().isEmpty()     ? QString{}
                          : preferences.usingLegacyFallback() ? " · Migration pending (read-only)"
                                                              : " · Check preferences";
    visible->setText(QString("Visible rows  %1 · %2").arg(count).arg(sourceName(effective.source)) +
                     state);
    visible->setToolTip(preferences.warning().isEmpty()
                            ? "Target rows in History, space permitting. See History → Preferences."
                            : preferences.warning());
    const auto layoutValue = preferences.resolve(historyLayout, projectId());
    auto layout = mapp::parse_history_layout(std::get<std::string>(layoutValue.value)).value();
    historyPane->applyLayout(layout);
    if (rows.setSort(layout.sort)) {
        recalledSort.reset();
        reorder();
    }
    historyPane->showSort(currentHistorySort(), reverse->isChecked());
    historyPane->target(count);
}

void Workspace::settingsDialog() {
    const auto id = projectId();
    auto draft = preferences.begin(id);
    QDialog dialog(this);
    dialog.setWindowTitle("Preferences");
    restoreFocusOnClose(&dialog);
    auto* form = new QFormLayout(&dialog);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    auto* search = new QLineEdit;
    search->setObjectName("settingsSearch");
    search->setClearButtonEnabled(true);
    search->setPlaceholderText("Search by label, alias or key");
    form->addRow("&Find", search);
    auto* find = new QShortcut(QKeySequence::Find, &dialog);
    auto* scope = new QComboBox;
    scope->setObjectName("settingsScope");
    scope->addItem("User");
    if (!id.empty())
        scope->addItem("Project");
    form->addRow("&Scope", scope);
    auto* categories = new QComboBox;
    categories->setObjectName("settingsCategory");
    form->addRow("&Category", categories);
    auto* modified = new QCheckBox("&Modified only");
    modified->setObjectName("settingsModified");
    form->addRow("", modified);
    auto* keys = new QComboBox;
    keys->setObjectName("settingsKey");
    form->addRow("Se&tting", keys);
    auto* value = new QLineEdit;
    value->setObjectName("settingsValue");
    form->addRow("&Value", value);
    auto* help = label({}, "help");
    form->addRow(help);
    auto* preview = label("No pending changes.", "settingsPreview");
    preview->setAccessibleName("Pending preference changes");
    preview->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    preview->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    auto* previewArea = new QScrollArea;
    previewArea->setAccessibleName("Pending preference changes");
    previewArea->setWidgetResizable(true);
    previewArea->setWidget(preview);
    previewArea->setMinimumHeight(120);
    previewArea->setMaximumHeight(180);
    form->addRow(previewArea);
    auto* message = label(preferences.warning(), "warning");
    form->addRow(message);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel);
    buttons->addButton(storageGuideButton(&dialog), QDialogButtonBox::HelpRole);
    auto* apply = buttons->button(QDialogButtonBox::Apply);
    apply->setObjectName("settingsApply");
    auto* reset = buttons->addButton("Reset setting (preview)", QDialogButtonBox::ActionRole);
    reset->setObjectName("settingsReset");
    auto* category = buttons->addButton("Reset category (preview)", QDialogButtonBox::ActionRole);
    category->setObjectName("settingsResetCategory");
    form->addRow(buttons);
    for (auto* button : buttons->findChildren<QPushButton*>())
        button->setAutoDefault(false);

    auto displayValue = [](const Value& v) -> QString {
        if (auto b = std::get_if<bool>(&v))
            return *b ? "true" : "false";
        if (auto n = std::get_if<std::int64_t>(&v))
            return QString::number(*n);
        return QString::fromStdString(std::get<std::string>(v));
    };
    auto displayStored = [&](const std::optional<Value>& v) -> QString {
        return v ? displayValue(*v) : QString("Inherited");
    };
    auto displayEffective = [&](const Effective& v) -> QString {
        return displayValue(v.value) + " (" + sourceName(v.source) + ")";
    };
    auto categoryName = [](mapp::SettingCategory c) -> QString {
        switch (c) {
        case mapp::SettingCategory::appearance:
            return "Appearance";
        case mapp::SettingCategory::shortcuts:
            return "Shortcuts";
        case mapp::SettingCategory::tables:
            return "Tables";
        case mapp::SettingCategory::project_defaults:
            return "Project defaults";
        }
        return {};
    };
    struct SettingText {
        QString name;
        QStringList aliases;
    };
    auto settingText = [](const mapp::SettingDefinition& def) -> SettingText {
        if (def.key == visibleRows)
            return {"Visible rows", {"row density", "page size"}};
        if (def.key == historyLayout)
            return {"History column layout", {"columns", "sorting", "pinning"}};
        if (def.key == "appearance.theme")
            return {"Theme", {"color scheme", "dark mode"}};
        if (def.key == "appearance.high_contrast")
            return {"High contrast", {"accessibility", "black and white"}};
        if (def.key == "appearance.reduced_motion")
            return {"Reduced motion", {"accessibility", "animations"}};
        if (def.key == "shortcuts.keymap")
            return {"Keymap", {"keyboard shortcuts", "key bindings"}};
        if (def.key == "project.history_default_rows")
            return {"Default history rows", {"initial rows"}};
        return {QString::fromStdString(def.key), {}};
    };

    int currentScope = 0;
    int currentKey = 0;
    bool invalid = false;
    auto selected = [&] { return currentScope == 0 ? Scope::user : Scope::project; };
    auto key = [&] { return keys->itemData(currentKey).toString().toStdString(); };
    auto& registry = preferences.registry;
    auto permitted = [&](const mapp::SettingDefinition& def, Scope layer) {
        return !registry.validate(def.key, layer, def.default_value);
    };
    auto resultText = [&](const mapp::SettingDefinition& def) {
        auto effective = preferences.resolve(draft, def.key, selected());
        auto summary =
            def.key == historyLayout ? sourceName(effective.source) : displayEffective(effective);
        return categoryName(def.category) + ": " + settingText(def).name + " · " + summary;
    };
    auto refreshPreview = [&] {
        QStringList changes;
        for (const auto& def : registry.definitions()) {
            auto beforeUser = preferences.stored(draft, def.key, Scope::user, true);
            auto afterUser = preferences.stored(draft, def.key, Scope::user);
            auto beforeProject = preferences.stored(draft, def.key, Scope::project, true);
            auto afterProject = preferences.stored(draft, def.key, Scope::project);
            if (beforeUser == afterUser && beforeProject == afterProject)
                continue;
            QStringList details;
            if (beforeUser != afterUser) {
                details.append("User stored: " + displayStored(beforeUser) + " → " +
                               displayStored(afterUser));
                details.append(
                    "User effective: " +
                    displayEffective(preferences.resolve(draft, def.key, Scope::user, true)) +
                    " → " + displayEffective(preferences.resolve(draft, def.key, Scope::user)));
            }
            if (beforeProject != afterProject)
                details.append("Project stored: " + displayStored(beforeProject) + " → " +
                               displayStored(afterProject));
            if (!id.empty()) {
                details.append(
                    "Open project effective: " +
                    displayEffective(preferences.resolve(draft, def.key, Scope::project, true)) +
                    " → " + displayEffective(preferences.resolve(draft, def.key, Scope::project)));
            }
            changes.append(settingText(def).name + ": " + details.join("; "));
        }
        preview->setText(changes.isEmpty() ? "No pending changes." : changes.join("\n"));
        auto* def = registry.find(key());
        if (def)
            keys->setItemText(currentKey, resultText(*def));
        search->setEnabled(!invalid);
        find->setEnabled(!invalid);
        categories->setEnabled(!invalid);
        modified->setEnabled(!invalid);
        bool editable = preferences.warning().isEmpty() && def;
        value->setEnabled(editable);
        value->setReadOnly(def && def->key == historyLayout);
        apply->setEnabled(preferences.warning().isEmpty());
        reset->setEnabled(editable &&
                          (invalid || preferences.stored(draft, def->key, selected()).has_value()));
        bool hasCategory = false;
        if (editable) {
            for (const auto& item : registry.definitions()) {
                if (item.category == def->category && permitted(item, selected()) &&
                    preferences.stored(draft, item.key, selected())) {
                    hasCategory = true;
                    break;
                }
            }
        }
        category->setEnabled(editable && (invalid || hasCategory));
    };
    auto loadValue = [&] {
        auto* def = registry.find(key());
        QSignalBlocker block(value);
        invalid = false;
        if (!def) {
            value->clear();
            value->setPlaceholderText({});
            help->setText("No matching settings. Clear the search or change the filters.");
            category->setToolTip({});
            refreshPreview();
            return;
        }
        value->setText(displayValue(preferences.resolve(draft, def->key, selected()).value));
        QString hint;
        if (auto bounds = std::get_if<mapp::IntegerRange>(&def->rule))
            hint = QString("Enter a whole number from %1 to %2.")
                       .arg(bounds->minimum)
                       .arg(bounds->maximum);
        else if (auto choices = std::get_if<mapp::TextChoices>(&def->rule)) {
            QStringList names;
            for (const auto& name : choices->allowed)
                names.append(QString::fromStdString(name));
            hint = "Choose: " + names.join(", ") + ".";
        } else if (std::holds_alternative<mapp::HistoryLayoutRule>(def->rule))
            hint = "Use History → Customize history table to edit the layout.";
        else
            hint = "Enter true or false.";
        value->setPlaceholderText(hint);
        if (def->key == visibleRows)
            hint += " Target rows in History when space permits. Smaller windows scroll. All rows "
                    "stay available.";
        else if (def->key == "appearance.reduced_motion")
            hint += " Disable Qt interface animations in all windows.";
        else if (def->key != historyLayout && def->category != mapp::SettingCategory::appearance)
            hint += " Stored preference; its runtime behavior is not implemented here.";
        help->setText(hint);
        category->setToolTip("Reset all " + categoryName(def->category) +
                             " settings in this scope, including hidden results.");
        refreshPreview();
    };
    auto loadCategories = [&] {
        QSignalBlocker block(categories);
        const auto previous = categories->currentText();
        categories->clear();
        categories->addItem("All categories");
        for (const auto& def : registry.definitions()) {
            const auto name = categoryName(def.category);
            if (permitted(def, selected()) && categories->findText(name) < 0)
                categories->addItem(name);
        }
        categories->setCurrentIndex(qMax(0, categories->findText(previous)));
    };
    auto loadKeys = [&](const std::string& preferred) {
        QSignalBlocker block(keys);
        keys->clear();
        const auto query = search->text().trimmed();
        for (const auto& def : registry.definitions()) {
            if (!permitted(def, selected()) ||
                (categories->currentIndex() > 0 &&
                 categories->currentText() != categoryName(def.category)) ||
                (modified->isChecked() && !preferences.stored(draft, def.key, selected())))
                continue;
            auto text = settingText(def);
            const auto name = QString::fromStdString(def.key);
            text.aliases << text.name << name << categoryName(def.category);
            if (query.isEmpty() || !text.aliases.filter(query, Qt::CaseInsensitive).isEmpty())
                keys->addItem(resultText(def), name);
        }
        auto index = keys->findData(QString::fromStdString(preferred));
        if (index < 0)
            index = keys->findData(QString::fromLatin1(visibleRows));
        keys->setEnabled(keys->count() > 0);
        currentKey = keys->count() ? qMax(0, index) : -1;
        keys->setCurrentIndex(currentKey);
        loadValue();
    };
    auto stageValue = [&] {
        auto* def = registry.find(key());
        if (!def)
            return;
        const auto input = value->text();
        std::optional<Value> proposal;
        if (def->type == mapp::SettingType::integer) {
            bool ok = false;
            auto n = input.toLongLong(&ok);
            if (ok)
                proposal = std::int64_t{n};
        } else if (def->type == mapp::SettingType::boolean) {
            if (input == "true" || input == "false")
                proposal = input == "true";
        } else
            proposal = input.toStdString();
        if (!proposal || registry.validate(def->key, selected(), *proposal)) {
            invalid = true;
            message->setText(value->placeholderText());
        } else {
            auto error = preferences.stage(draft, def->key, selected(), proposal);
            invalid = !error.isEmpty();
            message->setText(error);
        }
        refreshPreview();
    };
    auto stageReset = [&](bool all) {
        auto* def = registry.find(key());
        if (!def)
            return;
        auto error = all ? preferences.resetCategory(draft, def->category, selected())
                         : preferences.stage(draft, def->key, selected(), {});
        message->setText(error);
        if (error.isEmpty())
            loadKeys(def->key);
    };
    loadCategories();
    loadKeys(visibleRows);
    std::optional<std::string> beforeSearch;
    connect(find, &QShortcut::activated, &dialog, [=] {
        search->setFocus();
        search->selectAll();
    });
    connect(search, &QLineEdit::returnPressed, keys, [=] {
        if (keys->isEnabled())
            keys->setFocus();
    });
    connect(search, &QLineEdit::textChanged, &dialog, [&] {
        if (search->text().trimmed().isEmpty()) {
            loadKeys(beforeSearch.value_or(key()));
            beforeSearch.reset();
        } else {
            if (!beforeSearch)
                beforeSearch = key();
            loadKeys(key());
        }
    });
    connect(categories, &QComboBox::currentIndexChanged, &dialog, [&] { loadKeys(key()); });
    connect(modified, &QCheckBox::toggled, &dialog, [&] { loadKeys(key()); });
    connect(value, &QLineEdit::textChanged, &dialog, stageValue);
    connect(scope, &QComboBox::currentIndexChanged, &dialog, [&](int index) {
        if (invalid) {
            QSignalBlocker block(scope);
            scope->setCurrentIndex(currentScope);
            value->setFocus();
            return;
        }
        auto previousKey = key();
        currentScope = index;
        loadCategories();
        loadKeys(previousKey);
    });
    connect(keys, &QComboBox::currentIndexChanged, &dialog, [&](int index) {
        if (invalid) {
            QSignalBlocker block(keys);
            keys->setCurrentIndex(currentKey);
            value->setFocus();
            return;
        }
        currentKey = index;
        loadValue();
    });
    connect(reset, &QPushButton::clicked, &dialog, [&] { stageReset(false); });
    connect(category, &QPushButton::clicked, &dialog, [&] { stageReset(true); });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(apply, &QPushButton::clicked, &dialog, [&] {
        if (id != projectId()) {
            dialog.reject();
            return;
        }
        if (invalid) {
            value->setFocus();
            value->selectAll();
            return;
        }
        auto error = preferences.apply(draft);
        if (!error.isEmpty())
            message->setText(error);
        else
            dialog.accept();
    });
    dialog.exec();
    activateWindow();
}
} // namespace desktop
