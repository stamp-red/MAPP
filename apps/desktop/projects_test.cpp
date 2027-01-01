#include "backup.hpp"
#include "collections.hpp"
#include "export_receipts.hpp"
#include "mapp/frame.hpp"
#include "mapp/import_revision.hpp"
#include "mapp/project.hpp"
#include "mapp/verify.hpp"
#include "privacy-input.hpp"
#include "workspace.hpp"
#include <QAccessible>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFutureWatcher>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLockFile>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScreen>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTableWidget>
#include <QTextEdit>
#include <QThreadPool>
#include <QTreeWidget>
#include <QtTest>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <latch>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <stop_token>
#ifdef _MSC_VER
#include <winsqlite/winsqlite3.h>
#else
#include <sqlite3.h>
#endif

using namespace desktop;
using namespace mapp::fixtures::privacy;
namespace {
QByteArray bytes(Id id) {
    return QByteArray::fromStdString(std::string(marker(id).bytes));
}
QByteArray contents(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}
void writeFile(const QString& path, const QByteArray& data) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(data), data.size());
}
bool approvedOnly(const QByteArray& data, std::optional<Id> allowed) {
    for (size_t i = 0; i < markers.size(); ++i) {
        auto id = static_cast<Id>(i);
        if (data.contains(bytes(id)) != (id == allowed))
            return false;
    }
    return true;
}
QTableView* history(Workspace& w) {
    return w.findChild<QTableView*>("history");
}
const Rows& model(Workspace& w) {
    return *static_cast<Rows*>(history(w)->model());
}
// Trace only fixture IDs. Keep approved bytes in the view and the owning project.
QString previewId(Workspace& w) {
    auto text = w.findChild<QPlainTextEdit*>("sourcePreview")->toPlainText();
    for (auto id : {Id::approved_a, Id::approved_b})
        if (text == QString::fromLatin1(bytes(id)))
            return QString::fromStdString(std::string(marker(id).id));
    if (text == "ice" || text == "snow")
        return text;
    return text.isEmpty() ? "empty" : "other";
}
QString state(Workspace& w) {
    auto& rows = model(w);
    auto revision = rows.revision();
    return QString::fromStdString(revision.project) + " r" + QString::number(revision.number) +
           " rows=" + QString::number(rows.rowCount()) + " | " +
           w.findChild<QLabel*>("details")->text() + " | " + previewId(w) + " | " +
           w.findChild<QLabel*>("slots")->text();
}
void focus(Workspace& w) {
    w.show();
    w.activateWindow();
    history(w)->setFocus();
    QVERIFY(QTest::qWaitForWindowActive(&w));
}
void commit(Workspace& w, QMessageBox::StandardButton answer) {
    focus(w);
    bool prompted = false;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &w, [&] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        QVERIFY(box);
        prompted = true;
        QCOMPARE(box->standardButton(box->defaultButton()), QMessageBox::Cancel);
        box->button(answer)->click();
    });
    timer.start(30);
    QTest::keyClick(history(w), Qt::Key_S, Qt::ControlModifier | Qt::AltModifier);
    QVERIFY(prompted);
}
void verifyRecovered(Workspace& a, Workspace& b, bool restored = false) {
    QCOMPARE(model(a).revision().number, 2);
    QCOMPARE(model(b).revision().number, 1);
    QVERIFY(model(a).revision().project != model(b).revision().project);
    QCOMPARE(model(a).rowCount(), 2);
    QCOMPARE(model(a).at(0)->ordinal, 1u);
    QCOMPARE(model(a).at(1)->ordinal, 3u);
    QCOMPARE(model(a).snapshot().skipped.size(), 1u);
    QCOMPARE(model(a).snapshot().skipped.front().ordinal, 2u);
    QCOMPARE(model(b).at(0)->ordinal, 1u);
    QVERIFY(model(a).lookup(*model(a).at(0))->text == bytes(Id::approved_a).toStdString());
    QVERIFY(model(b).lookup(*model(b).at(0))->text == bytes(Id::approved_b).toStdString());
    QCOMPARE(previewId(a), restored ? "ice" : "approved-a");
    QCOMPARE(previewId(b), restored ? "snow" : "approved-b");
    if (restored) {
        QVERIFY(state(a).contains("A   #3"));
        QVERIFY(state(b).contains("B   #1"));
    }
    QVERIFY(state(a).contains("Unassigned"));
    QVERIFY(state(b).contains("Unassigned"));
}
} // namespace

class ProjectTest : public QObject {
    Q_OBJECT
  private slots:
    void recovery();
    void privacyLifecycle();
    void comparisonTabs();
    void profileReopen_data();
    void profileReopen();
    void workspaceReset();
    void secondWriter();
    void errors();
    void migration();
    void notebook();
    void noteReview();
    void projectEdits();
    void collections();
    void reviewedCopy();
    void pinnedProfiles();
    void searchNavigation();
    void sessionSearch();
    void eventTimeline();
    void casePairing();
    void deliveryComparison();
    void historyFilter();
    void textSearch();
    void savedSearch();
    void storageRetention();
    void storageGuide();
    void deleteProject();
    void deletionGuards();
    void exportPreview();
    void exportReceipts();
    void diagnostics();
    void revisionBackup();
    void interruptedBackup();
    void movedStorage();
    void inaccessibleRetention();
    void staleLargeImportDoesNotCrossProjects_data();
    void staleLargeImportDoesNotCrossProjects();
};

void ProjectTest::savedSearch() {
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    Preferences prefs(root.filePath("preferences.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    const auto path = root.filePath("deliveries.db");
    const auto old = root.filePath("earlier.db");
    Snapshot sample;
    auto add = [&](size_t ordinal, int status, std::string route, std::string text) {
        sample.rows.push_back({ordinal, "GET", route, status, 10, mapp::har::MediaType::text_plain,
                               mapp::har::BodyState::present, text});
    };
    add(1, 404, "delivery", "ready");
    sample.skipped = {{2, mapp::har::Reason::excluded}};
    add(3, 200, "delivery", "ready · sample-only");
    add(4, 201, "delivery", "Ready");
    add(5, 202, "returns", "ready");
    add(6, 200, "delivery", "ready ready");
    add(7, 202, "delivery", "ready");
    sample.rows.front().evidence = mapp::har::PreservedBytes{"raw-only"};
    QString storage;
    {
        mapp::Project file(QFile(path).filesystemFileName());
        storage = prefs.searchPath(file.id());
        QVERIFY(prefs.isStoragePath(storage));
        const auto key = file.save(sample).value();
        QVERIFY(file.save_note({key, 1, 3, {}, "Guide", "Reviewer", "", "ready"}));
    }
    QVERIFY(QFile::copy(path, old));
    {
        mapp::Project file(QFile(path).filesystemFileName());
        QVERIFY(file.save(sample));
    }
    QDialog* dialog = nullptr;
    QComboBox *scope = nullptr, *names = nullptr;
    QLineEdit* term = nullptr;
    QCheckBox *sensitive = nullptr, *filter = nullptr;
    QLabel* status = nullptr;
    QTreeWidget* results = nullptr;
    auto open = [&](Workspace& w) {
        focus(w);
        QTest::keyClick(history(w), Qt::Key_F, Qt::ControlModifier | Qt::AltModifier);
        dialog = w.findChild<QDialog*>("textSearch");
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->isActiveWindow());
        scope = dialog->findChild<QComboBox*>();
        names = dialog->findChild<QComboBox*>("savedSearches");
        term = dialog->findChild<QLineEdit*>();
        sensitive = dialog->findChild<QCheckBox*>();
        filter = dialog->findChild<QCheckBox*>("searchFilter");
        status = dialog->findChild<QLabel*>("searchStatus");
        results = dialog->findChild<QTreeWidget*>();
        QVERIFY(names && term && scope && sensitive && filter && status && results);
    };
    auto button = [&](QString id) { return dialog->findChild<QPushButton*>(id); };
    auto name = [&](QString action, QString value) {
        QVERIFY(button(action)->isEnabled());
        button(action)->click();
        QTRY_VERIFY(qobject_cast<QInputDialog*>(QApplication::activeModalWidget()));
        auto* prompt = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
        prompt->setTextValue(value);
        prompt->accept();
        QTRY_VERIFY(dialog->isActiveWindow());
    };
    auto run = [&](int expected) {
        QTest::keyClick(term, Qt::Key_Return);
        QTRY_VERIFY(status->text().startsWith("Complete"));
        QCOMPARE(results->topLevelItemCount(), expected);
    };
    auto project = [&] {
        scope->setCurrentIndex(scope->findText("Project", Qt::MatchStartsWith));
        QVERIFY(scope->currentText().startsWith("Project"));
    };
    {
        Workspace w(prefs);
        QVERIFY(w.openProject(path));
        focus(w);
        w.findChild<QLineEdit*>("filter")->setText("Delivery");
        QTest::keyClick(history(w), Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(QApplication::activeModalWidget());
        auto* builder = QApplication::activeModalWidget();
        QCOMPARE(builder->objectName(), "historyFilter");
        for (auto* edit : builder->findChildren<QLineEdit*>())
            edit->setText(edit->accessibleName() == "Minimum" ? "200" : "299");
        builder->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Apply)->click();
        QTRY_VERIFY(w.isActiveWindow());
        QCOMPARE(model(w).rowCount(), 4);
        history(w)->setCurrentIndex(model(w).index(model(w).position({model(w).revision(), 3}), 0));
        open(w);
        QCOMPARE(names->count(), 1);
        QVERIFY(filter->isVisible());
        filter->setChecked(true);
        sensitive->setChecked(true);
        term->setText("ready");
        scope->setCurrentIndex(0);
        name("saveSearch", "One row");
        scope->setCurrentIndex(1);
        name("saveSearch", "One snapshot");
        project();
        // Save before running. Rename and duplicate use the stored criteria.
        name("saveSearch", "Initial");
        term->setText("unsaved");
        name("renameSearch", "Delivery checks");
        QCOMPARE(term->text(), "ready");
        name("duplicateSearch", "Copy");
        QCOMPARE(names->currentText(), "Copy");
        QCOMPARE(names->count(), 5);
        name("renameSearch", "One row");
        QCOMPARE(names->currentText(), "Copy");
        button("deleteSearch")->click();
        auto* confirm = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        QVERIFY(confirm);
        QCOMPARE(confirm->standardButton(confirm->defaultButton()), QMessageBox::Cancel);
        confirm->button(QMessageBox::Yes)->click();
        QCOMPARE(names->count(), 4);
        QCOMPARE(names->currentIndex(), 0);
        QCOMPARE(names->findText("Initial"), -1);
        QCOMPARE(names->findText("Copy"), -1);
    }
    const auto criteria = contents(storage);
    QVERIFY(criteria.contains("ready"));
    for (auto marker : {"raw-only", "sample-only", "Reviewer", "unsaved", "matches"})
        QVERIFY(!criteria.contains(marker));
    {
        mapp::Project file(QFile(path).filesystemFileName());
        QVERIFY(file.save(sample));
        QVERIFY(file.save_note({file.latest().value(), 1, 3, {}, "New", "Reviewer", "", "ready"}));
    }
    {
        Workspace w(prefs);
        QVERIFY(w.openProject(path));
        open(w);
        QCOMPARE(names->count(), 4);
        names->setCurrentText("One row");
        QVERIFY(scope->currentText().startsWith("Pinned selection"));
        run(1);
        QCOMPARE(results->topLevelItem(0)->text(0), "r2");
        QCOMPARE(results->topLevelItem(0)->text(1), "Row #3");
        names->setCurrentText("One snapshot");
        QVERIFY(scope->currentText().startsWith("Pinned snapshot"));
        run(3);
        QCOMPARE(results->topLevelItem(0)->text(0), "r2");
        names->setCurrentText("Delivery checks");
        QCOMPARE(results->topLevelItemCount(), 0);
        QVERIFY(scope->currentText().startsWith("Pinned project"));
        QCOMPARE(term->text(), "ready");
        QVERIFY(filter->isVisible() && filter->isChecked() && sensitive->isChecked());
        run(6);
        QVERIFY(status->text().contains("8 matches"));
        if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty())
            QVERIFY(dialog->grab().save(folder + "/saved-search.png"));
        filter->setChecked(false);
        run(11); // Two snapshots, five rows each and one original note.
        filter->setChecked(true);
        project();
        run(9);
        QVERIFY(status->text().contains("12 matches"));
        QCOMPARE(results->topLevelItem(8)->text(0), "r3");
        QCOMPARE(contents(storage), criteria);
    }
    {
        mapp::Project writer(QFile(path).filesystemFileName());
        Workspace w(prefs);
        QTimer::singleShot(30, &w, [] {
            auto* prompt = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            QVERIFY(prompt);
            for (auto* action : prompt->buttons())
                if (action->text() == "Open read-only") {
                    action->click();
                    return;
                }
            prompt->reject();
            QFAIL("No read-only choice");
        });
        QVERIFY(w.openProject(path));
        open(w);
        names->setCurrentText("One row");
        run(1);
        for (auto action : {"saveSearch", "renameSearch", "duplicateSearch", "deleteSearch"})
            QVERIFY(!button(action)->isEnabled());
        QCOMPARE(contents(storage), criteria);
    }
    {
        Workspace w(prefs);
        QVERIFY(w.createProject(root.filePath("other.db")));
        open(w);
        QCOMPARE(names->count(), 1);
    }
    {
        Workspace w(prefs);
        QVERIFY(w.openProject(old));
        open(w);
        names->setCurrentText("One snapshot");
        QTest::keyClick(term, Qt::Key_Return);
        QTRY_VERIFY(status->text().startsWith("Incomplete · Pinned source unavailable"));
        QCOMPARE(results->topLevelItemCount(), 0);
        QVERIFY(scope->currentText().startsWith("Pinned snapshot"));
        project();
        run(3);
        QCOMPARE(results->topLevelItem(0)->text(0), "r1");
        // Preserve concurrent changes and fail closed on a malformed store.
        writeFile(storage, "{}");
        name("saveSearch", "Concurrent");
        QVERIFY(dialog->findChild<QLabel*>("savedSearchMessage")->isVisible());
        QCOMPARE(contents(storage), "{}");
    }
    {
        Workspace w(prefs);
        QVERIFY(w.openProject(path));
        open(w);
        QCOMPARE(names->count(), 1);
        QVERIFY(!button("saveSearch")->isEnabled());
        term->setText("sample-only");
        run(1);
    }
}

void ProjectTest::deleteProject() {
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.filePath("Delivery.mapp");
    const auto other = root.filePath("Other.mapp");
    const auto original = root.filePath("input.txt");
    const auto backup = root.filePath("Delivery.mapp.bak");
    const auto exported = root.filePath("export.txt");
    writeFile(original, "original");
    writeFile(exported, "export");
    for (const auto& file : {path, other}) {
        mapp::Project writer(QFile(file).filesystemFileName());
        QVERIFY(writer.save(file == path ? texts("ice", "snow") : texts("snow", "ice")));
    }
    QVERIFY(QFile::copy(path, backup));
    const auto saved = contents(path);
    const auto otherBytes = contents(other);
    Preferences prefs(root.filePath("preferences.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    Workspace a(prefs), b(prefs);
    QAction* action = nullptr;
    for (auto* item : a.findChildren<QAction*>())
        if (item->text() == "Delete local project…")
            action = item;
    QVERIFY(action && !action->isEnabled());
    QVERIFY(a.openProject(path));
    QVERIFY(b.openProject(other));
    const auto id = model(a).revision().project;
    const auto second = model(b).revision().project;
    QVERIFY(prefs.edit(visibleRows, Scope::project, id, std::int64_t{80}).isEmpty());
    QVERIFY(prefs.edit(visibleRows, Scope::project, second, std::int64_t{90}).isEmpty());
    a.closeProject();
    const auto layout = prefs.workspacePath(id);
    const auto policy = prefs.retentionPath(id);
    const auto searches = prefs.searchPath(id);
    const auto reviews = prefs.reviewPath(id);
    const auto receipts = prefs.receiptPath(id);
    QVERIFY(ExportReceipts(prefs, id).record(1, true, contents(exported)));
    QVERIFY(QFile::exists(receipts));
    QVERIFY(QDir().mkpath(QFileInfo(reviews).absolutePath()));
    writeFile(reviews, R"({"version":1,"project":")" + QByteArray::fromStdString(id) +
                           R"(","resolved":[[1,2]]})");
    const auto collectionFile = prefs.collectionPath(id);
    QVERIFY(QDir().mkpath(QFileInfo(collectionFile).absolutePath()));
    writeFile(collectionFile, "{\"version\":1,\"project\":\"" + QByteArray::fromStdString(id) +
                                  "\",\"collections\":{\"Sample\":[]}}");
    QVERIFY(QDir().mkpath(QFileInfo(policy).absolutePath()));
    QVERIFY(QDir().mkpath(QFileInfo(searches).absolutePath()));
    writeFile(policy, "[1,500]");
    writeFile(prefs.retentionPath(second), "[1,800]");
    writeFile(searches, "{\"version\":1,\"project\":\"" + QByteArray::fromStdString(id) +
                            "\",\"searches\":{}}");
    QVERIFY(a.openProject(path));
    focus(a);
    const auto before = state(a);
    const auto active = state(b);
    const auto settings = contents(prefs.storagePath());
    const auto tabs = contents(layout);
    QVERIFY(!tabs.isEmpty());
    QVERIFY(action->isEnabled());
    action->trigger();
    QTRY_VERIFY(QApplication::activeModalWidget());
    auto* dialog = QApplication::activeModalWidget();
    QCOMPARE(dialog->objectName(), "deleteProject");
    QVERIFY(dialog->findChild<QLabel*>("deleteTarget")->text().contains("Delivery.mapp"));
    QVERIFY(!dialog->findChild<QPushButton*>("deleteNow")->isEnabled());
    auto* cancel = dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Cancel);
    QVERIFY(cancel->isDefault());
    if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty()) {
        QTest::qWait(60);
        QVERIFY(dialog->grab().save(folder + "/delete-project.png"));
    }
    QTest::keyClick(dialog, Qt::Key_Escape);
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QCOMPARE(state(a), before);
    QCOMPARE(contents(path), saved);
    QCOMPARE(contents(layout), tabs);
    QCOMPARE(contents(prefs.storagePath()), settings);

    action->trigger();
    QTRY_VERIFY(QApplication::activeModalWidget());
    dialog = QApplication::activeModalWidget();
    auto* remove = dialog->findChild<QPushButton*>("deleteNow");
    auto* progress = dialog->findChild<QLabel*>("deleteProgress");
    dialog->findChild<QCheckBox*>("confirmDeletion")->click();
    QVERIFY(remove->isEnabled());
    QLockFile busy(policy + ".lock");
    QVERIFY(busy.tryLock());
    remove->click();
    QCOMPARE(remove->text(), "Retry");
    QVERIFY(progress->text().contains("Retention"));
    QVERIFY(progress->text().contains("Workspace"));
    QVERIFY(!QFile::exists(layout));
    QCOMPARE(contents(path), saved);
    QCOMPARE(contents(policy), "[1,500]");
    busy.unlock();
    // Neither a replacement with identical bytes nor a new file under a
    // previously completed name belongs to the confirmed set.
    const auto held = root.filePath("held-policy.json");
    QVERIFY(QFile::rename(policy, held));
    writeFile(policy, "[1,500]");
    remove->click();
    QCOMPARE(contents(policy), "[1,500]");
    QVERIFY(QFile::rename(policy, root.filePath("replacement.json")));
    QVERIFY(QFile::rename(held, policy));
    writeFile(layout, tabs);
    remove->click();
    QCOMPARE(contents(layout), tabs);
    QVERIFY(QFile::rename(layout, root.filePath("replacement-layout.json")));
    QLockFile configBusy(prefs.storagePath() + ".lock");
    QVERIFY(configBusy.tryLock());
    remove->click();
    QCOMPARE(contents(path), saved);
    QCOMPARE(contents(prefs.storagePath()), settings);
    QVERIFY(!QFile::exists(policy));
    QVERIFY(!QFile::exists(searches));
    QVERIFY(!QFile::exists(collectionFile));
    QVERIFY(!QFile::exists(reviews));
    QVERIFY(!QFile::exists(receipts));
    configBusy.unlock();
    remove->click();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QVERIFY(!action->isEnabled());
    QVERIFY(model(a).revision().project.empty());
    QCOMPARE(model(a).rowCount(), 0);
    QCOMPARE(previewId(a), "empty");
    QVERIFY(!a.windowTitle().contains(QString::fromStdString(id)));
    QVERIFY(a.statusBar()->currentMessage().contains("backups retained"));
    for (const auto& gone :
         {path, path + "-journal", path + "-wal", path + "-shm", layout, policy, searches})
        QVERIFY(!QFile::exists(gone));
    QCOMPARE(state(b), active);
    QCOMPARE(contents(other), otherBytes);
    QCOMPARE(contents(backup), saved);
    QCOMPARE(contents(original), "original");
    QCOMPARE(contents(exported), "export");
    QCOMPARE(contents(prefs.retentionPath(second)), "[1,800]");
    Preferences reopened(prefs.storagePath());
    QVERIFY(!reopened.stored(visibleRows, Scope::project, id));
    QVERIFY(reopened.stored(visibleRows, Scope::project, second) == Value{std::int64_t{90}});
    QVERIFY(reopened.stored("appearance.theme", Scope::user, "") == Value{std::string("dark")});
    QVERIFY(!contents(prefs.storagePath()).contains(QByteArray::fromStdString(id)));
}

void ProjectTest::deletionGuards() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    Preferences prefs(root.filePath("preferences.json"));
    const auto path = root.filePath("guard.mapp");
    Workspace writer(prefs), reader(prefs);
    QVERIFY(writer.createProject(path));
    focus(writer);
    const auto id = model(writer).revision().project;
    const auto policy = prefs.retentionPath(id);
    QTimer::singleShot(0, &reader, [&] {
        auto* prompt = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        QVERIFY(prompt);
        for (auto* button : prompt->buttons())
            if (button->text() == "Open read-only")
                return button->click();
        prompt->reject();
    });
    QVERIFY(reader.openProject(path));
    auto action = [](Workspace& w) -> QAction* {
        for (auto* item : w.findChildren<QAction*>())
            if (item->text() == "Delete local project…")
                return item;
        return nullptr;
    };
    QVERIFY(action(reader) && !action(reader)->isEnabled());
    QVERIFY(action(writer) && action(writer)->isEnabled());
    action(writer)->trigger();
    QTRY_VERIFY(QApplication::activeModalWidget());
    auto* dialog = QApplication::activeModalWidget();
    dialog->findChild<QCheckBox*>("confirmDeletion")->click();
    auto* remove = dialog->findChild<QPushButton*>("deleteNow");
    remove->click();
    QVERIFY(dialog->findChild<QLabel*>("deleteProgress")->text().contains("other view"));
    QCOMPARE(model(reader).revision().project, id);
    reader.closeProject();
    const auto saved = contents(path);
    writeFile(path + "-shm", "preserve");
    remove->click();
    QCOMPARE(contents(path), saved);
    QCOMPARE(contents(path + "-shm"), "preserve");
    QVERIFY(QFile::rename(path + "-shm", root.filePath("independent-shm")));
#ifndef Q_OS_WIN
    // A replacement lock directory must never stand in for the writer's actual lease.
    const auto locks = QDir(root.path()).entryList({".mapp-writer-*"}, QDir::Hidden | QDir::Dirs);
    QCOMPARE(locks.size(), 1);
    const auto lock = root.filePath(locks.first());
    const auto originalLock = root.filePath("original-lock");
    QVERIFY(QDir().rename(lock, originalLock));
    QVERIFY(QDir().mkdir(lock));
    remove->click();
    QCOMPARE(contents(path), saved);
    QVERIFY(QDir().rename(lock, root.filePath("replacement-lock")));
    QVERIFY(QDir().rename(originalLock, lock));
    const auto held = root.filePath("original.mapp");
    QVERIFY(QFile::rename(path, held));
    QVERIFY(QFile::copy(held, path));
    remove->click();
    QCOMPARE(contents(path), saved);
    QCOMPARE(contents(held), saved);
    QVERIFY(QFile::rename(path, root.filePath("copy.mapp")));
    QVERIFY(QFile::rename(held, path));
    // Preserve independent data even if its parent is linked into a settings slot.
    const auto outside = root.filePath("independent");
    QVERIFY(QDir().mkpath(outside));
    QVERIFY(QFile::link(outside, QFileInfo(policy).absolutePath()));
    writeFile(outside + "/" + QFileInfo(policy).fileName(), "[1,400]");
    remove->click();
    QCOMPARE(contents(policy), "[1,400]");
    QCOMPARE(contents(path), saved);
#endif
    QTest::keyClick(dialog, Qt::Key_Escape);
    QTRY_VERIFY(!QApplication::activeModalWidget());
    action(writer)->trigger();
    QTRY_VERIFY(QApplication::activeModalWidget());
    QVERIFY(writer.createProject(root.filePath("replacement.mapp")));
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QCOMPARE(contents(path), saved);
}

void ProjectTest::textSearch() {
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.filePath("search.db");
    const auto other = root.filePath("other.db");
    {
        mapp::Project file(QFile(path).filesystemFileName());
        auto first = texts("café", "before");
        first.rows.front().evidence = mapp::har::PreservedBytes{"raw-only"};
        const auto key = file.save(first).value();
        mapp::ComparisonNote note{key, 1, 2, {}, "Guide", "Reviewer", "", "Note-only"};
        QVERIFY(file.save_note(note));
        auto next = texts("café .* .*", "CAFÉ");
        next.rows[1].ordinal = 3;
        next.skipped.push_back({2, mapp::har::Reason::excluded});
        for (size_t i = 4; i < 804; ++i)
            next.rows.push_back({i, "TEXT", "bulk", 200, 0, mapp::har::MediaType::text_plain,
                                 mapp::har::BodyState::present, "batch"});
        QVERIFY(file.save(next));
    }
    Preferences prefs(root.filePath("preferences.json"));
    Workspace w(prefs);
    QVERIFY(w.openProject(path));
    focus(w);
    w.findChild<QLineEdit*>("filter")->setText("Before");
    QCOMPARE(model(w).rowCount(), 1);
    const auto before = state(w);
    QTest::keyClick(history(w), Qt::Key_F, Qt::ControlModifier | Qt::AltModifier);
    auto* dialog = w.findChild<QDialog*>("textSearch");
    QVERIFY(dialog);
    QTRY_VERIFY(dialog->isActiveWindow());
    auto* term = dialog->findChild<QLineEdit*>();
    auto* scope = dialog->findChild<QComboBox*>();
    auto* sensitive = dialog->findChild<QCheckBox*>();
    auto* cancel = dialog->findChild<QPushButton*>("cancelSearch");
    auto* status = dialog->findChild<QLabel*>("searchStatus");
    auto* results = dialog->findChild<QTreeWidget*>();
    QVERIFY(term && scope && sensitive && cancel && status && results);
    QVERIFY(term->hasFocus());
    QCOMPARE(scope->count(), 3);
    auto start = [&](QString query) {
        term->setText(query);
        QTest::keyClick(term, Qt::Key_Return);
        QVERIFY(dialog->isVisible());
    };
    auto complete = [&](int count, int hits) {
        QTRY_VERIFY(status->text().startsWith("Complete"));
        QCOMPARE(status->text(), QString("Complete    ·    %1 %2 in %3 %4")
                                     .arg(count)
                                     .arg(count == 1 ? "match" : "matches")
                                     .arg(hits)
                                     .arg(hits == 1 ? "record" : "records"));
        QCOMPARE(results->topLevelItemCount(), hits);
        QVERIFY(!cancel->isEnabled());
    };
    for (bool exact : {false, true}) {
        sensitive->setChecked(exact);
        QTest::keyClick(scope, Qt::Key_Home);
        QVERIFY(scope->currentText().startsWith("Selection"));
        start("café");
        complete(1, 1);
        QTest::keyClick(scope, Qt::Key_Down);
        QVERIFY(scope->currentText().startsWith("Snapshot"));
        start("café");
        complete(exact ? 1 : 2, exact ? 1 : 2);
        QTest::keyClick(scope, Qt::Key_Down);
        QVERIFY(scope->currentText().startsWith("Project"));
        start("café");
        complete(exact ? 2 : 3, exact ? 2 : 3);
        QCOMPARE(results->topLevelItem(0)->text(0), "r1");
        QCOMPARE(results->topLevelItem(1)->text(0), "r2");
        if (!exact) {
            QCOMPARE(results->topLevelItem(2)->text(1), "Row #3");
            if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty())
                QVERIFY(dialog->grab().save(folder + "/text-search.png"));
        }
    }
    start(".*");
    complete(2, 1);
    QCOMPARE(results->topLevelItem(0)->text(2), "2");
    start("raw-only");
    complete(0, 0);
    start("Note-only");
    complete(1, 1);
    QCOMPARE(results->topLevelItem(0)->text(1), "Note #1");

    // Cancel with an advance already queued. Complete another scan before
    // delivering that queued callback, then verify the exact final result.
    scope->setCurrentIndex(1);
    start("batch");
    QVERIFY(cancel->isEnabled());
    QVERIFY(results->topLevelItemCount() > 0 && results->topLevelItemCount() < 800);
    cancel->click();
    QVERIFY(status->text().startsWith("Incomplete · Canceled"));
    scope->setCurrentIndex(0);
    start(".*");
    complete(2, 1);
    QCoreApplication::processEvents();
    complete(2, 1);
    QCOMPARE(state(w), before);

    scope->setCurrentIndex(1);
    start("batch");
    QTRY_VERIFY(status->text().startsWith("Complete"));
    QVERIFY(status->text().contains("800 matches"));
    QVERIFY(status->text().contains("Showing first 200"));
    QCOMPARE(results->topLevelItemCount(), 200);
    scope->setCurrentIndex(2);
    start("batch");
    QVERIFY(cancel->isEnabled());
    QPointer<QDialog> previous(dialog);
    QVERIFY(w.createProject(other));
    QTRY_VERIFY(!previous);
    QCOMPARE(model(w).rowCount(), 0);
    QVERIFY(!w.statusBar()->currentMessage().contains("batch"));
}

void ProjectTest::deliveryComparison() {
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.filePath("deliveries.db");
    const auto selection = QFINDTESTDATA("../../fixtures/delivery-v1/selection.json");
    QVERIFY(!selection.isEmpty());
    const auto digests =
        QJsonDocument::fromJson(contents(selection)).object()["archiveSha256"].toObject();
    {
        using namespace mapp::har;
        mapp::Project file(QFile(path).filesystemFileName());
        for (const QString name : {"before.har", "after.har", "missing-id.har", "missing-case.har",
                                   "duplicate-id.har", "removed-field.har"}) {
            const auto bytes = contents(QFileInfo(selection).dir().filePath(name));
            QCOMPARE(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex(),
                     digests[name].toString().toLatin1());
            std::istringstream input(bytes.toStdString());
            DetailReview details;
            for (size_t n = 1; n <= 8; ++n)
                details[n].case_id = true;
            const auto report = mapp::import_revision(
                file, input,
                [&](size_t n) {
                    return Approval{"GET", "delivery-options",
                                    name == "removed-field.har" && n == 3 ? Permission::redacted
                                                                          : Permission::approve};
                },
                {}, details);
            QVERIFY(std::holds_alternative<mapp::ImportedRevision>(report));
        }
    }

    Preferences prefs(root.filePath("preferences.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    Workspace w(prefs);
    QVERIFY(w.openProject(path));
    focus(w);
    w.findChild<QLineEdit*>("filter")->setText("no match");
    QCOMPARE(model(w).rowCount(), 0);
    const auto prior = state(w);
    QTest::keyClick(history(w), Qt::Key_P, Qt::ControlModifier | Qt::ShiftModifier);
    auto* dialog = w.findChild<QDialog*>("casePairing");
    QVERIFY(dialog);
    QTRY_VERIFY(dialog->isActiveWindow());
    auto* tabs = dialog->findChild<QTabWidget*>();
    auto* right = dialog->findChild<QComboBox*>("snapshotB");
    QVERIFY(tabs && right);
    QCOMPARE(right->count(), 6);
    auto table = [&] { return tabs->currentWidget()->findChild<QTableView*>(); };
    auto text = [&](const char* name) {
        return tabs->currentWidget()->findChild<QPlainTextEdit*>(name)->toPlainText();
    };
    auto cell = [&](int row, int column) {
        return table()->model()->index(row, column).data().toString();
    };
    auto run = [&](int b, QString verdict, int statuses, int lists) {
        right->setCurrentIndex(b);
        const auto count = tabs->count();
        QTest::keyClick(right, Qt::Key_Return, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(tabs->count(), count + 1);
        QTRY_VERIFY(table()->hasFocus());
        auto* page = tabs->currentWidget();
        QCOMPARE(page->findChild<QLabel*>("deliveryResult")->text(),
                 verdict + "     /     delivery-v1");
        const auto summary = page->findChild<QLabel*>("caseSummary")->text();
        QVERIFY(summary.contains(QString("%1 equal statuses").arg(statuses)));
        QVERIFY(summary.contains(QString("%1 equal lists").arg(lists)));
        QVERIFY(summary.contains("1 known difference"));
        QCOMPARE(cell(6, 0), "delivery-07");
        QCOMPARE(cell(6, 4), "Agree");
        QCOMPARE(cell(6, 5), "Different");
    };
    run(1, "Different", 7, 6);
    for (int i = 0; i < 6; ++i) {
        QCOMPARE(cell(i, 4), "Agree");
        QCOMPARE(cell(i, 5), "Agree");
        QTest::keyClick(table(), Qt::Key_Down);
    }
    QCOMPARE(table()->currentIndex().row(), 6);
    QCOMPARE(cell(6, 1), "#7");
    QCOMPARE(cell(6, 2), "#2");
    QVERIFY(text("deliveryLeft").contains("1    \"standard\"\n 2    \"express\""));
    QVERIFY(text("deliveryRight").contains("1    \"express\"\n 2    \"standard\""));
    QVERIFY(tabs->currentWidget()->findChild<QLabel*>("deliveryCase")->text().contains("option 1"));
    const auto marked =
        tabs->currentWidget()->findChild<QPlainTextEdit*>("deliveryRight")->extraSelections();
    QCOMPARE(marked.size(), 1);
    QCOMPARE(marked.front().cursor.selectedText(), " 1    \"express\"");
    if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty()) {
        QTest::qWait(60);
        QVERIFY(dialog->grab().save(folder + "/delivery-comparison.png"));
    }
    run(2, "Incomplete", 6, 5);
    QCOMPARE(cell(2, 4), "Incomplete");
    QCOMPARE(cell(7, 3), "Unidentified");
    QCOMPARE(cell(7, 5), "Outside selection");
    run(3, "Incomplete", 6, 5);
    table()->setCurrentIndex(table()->model()->index(2, 0));
    QCOMPARE(text("deliveryRight"), "Missing case");
    QVERIFY(text("deliveryLeft").contains("pickup"));
    run(4, "Incomplete", 6, 5);
    table()->setCurrentIndex(table()->model()->index(3, 0));
    QCOMPARE(text("deliveryRight"), "Duplicate ID\n#1, #8");
    run(5, "Incomplete", 7, 5);
    QCOMPARE(cell(1, 4), "Agree");
    QCOMPARE(cell(1, 5), "Incomplete");
    QTest::keyClick(table(), Qt::Key_Down);
    QCOMPARE(text("deliveryRight"), "#3   ·   Status 200\n\nRemoved by review");
    tabs->setCurrentIndex(1);
    QCOMPARE(table()->currentIndex().row(), 6);
    QCOMPARE(cell(6, 5), "Different");
    QTest::keyClick(table(), Qt::Key_Escape);
    QTRY_VERIFY(w.isActiveWindow());
    QCOMPARE(state(w), prior);
}

void ProjectTest::casePairing() {
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.filePath("cases.db");
    std::vector<mapp::Revision> saved;
    std::vector<std::vector<mapp::har::Record>> originals;
    {
        mapp::Project file(QFile(path).filesystemFileName());
        auto save = [&](std::initializer_list<int> ids) {
            using namespace mapp::har;
            Snapshot snapshot;
            snapshot.policy = "review-details-v1";
            for (int id : ids) {
                Record row{snapshot.rows.size() + 1,
                           "GET",
                           "delivery-options",
                           200,
                           1,
                           MediaType::unavailable,
                           BodyState::unavailable,
                           {}};
                if (id)
                    row.case_id = CaseId{"delivery-0" + std::to_string(id), "entry._mappCaseId",
                                         snapshot.policy};
                snapshot.rows.push_back(row);
            }
            saved.push_back(file.save(snapshot).value());
            originals.push_back(snapshot.rows);
        };
        save({1, 2, 3, 4, 5, 6, 7});
        save({4, 7, 2, 6, 1, 0, 5, 4, 4, 4});
        save({4, 7, 2, 6, 1, 3, 5});
        save({4, 7, 2, 6, 1, 3, 5, 4});
    }

    Preferences prefs(root.filePath("preferences.json"));
    Workspace w(prefs);
    QVERIFY(w.openProject(path));
    focus(w);
    const auto prior = state(w);
    QTest::keyClick(history(w), Qt::Key_P, Qt::ControlModifier | Qt::ShiftModifier);
    auto* dialog = w.findChild<QDialog*>("casePairing");
    QVERIFY(dialog);
    QTRY_VERIFY(dialog->isActiveWindow());
    auto* tabs = dialog->findChild<QTabWidget*>();
    auto* right = dialog->findChild<QComboBox*>("snapshotB");
    QVERIFY(tabs && right);
    auto table = [&] { return tabs->currentWidget()->findChild<QTableView*>(); };
    auto cell = [&](int row, int column) {
        return table()->model()->index(row, column).data().toString();
    };
    auto detail = [&] {
        return tabs->currentWidget()->findChild<QPlainTextEdit*>()->toPlainText();
    };
    QCOMPARE(right->count(), 4);
    QCOMPARE(table()->model()->rowCount(), 7);
    for (int i = 0; i < 3; ++i)
        QTest::keyClick(table(), Qt::Key_Down);
    QCOMPARE(table()->currentIndex().row(), 3);
    QCOMPARE(cell(3, 0), "delivery-04");
    QCOMPARE(cell(3, 1), "#4");
    QCOMPARE(cell(3, 2), "#1, #8");
    QCOMPARE(cell(3, 3), "Conflict");
    const auto conflict = detail();
    QVERIFY(conflict.contains("r1    #4"));
    QVERIFY(conflict.contains("r4    #1, #8"));
    if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty()) {
        QTest::qWait(60);
        QVERIFY(dialog->grab().save(folder + "/case-pairing.png"));
    }
    auto open = [&](int index) {
        right->setCurrentIndex(index);
        QTest::keyClick(right, Qt::Key_Return, Qt::ControlModifier);
    };
    open(2);
    QCOMPARE(tabs->count(), 2);
    QCOMPARE(tabs->currentIndex(), 1);
    QCOMPARE(cell(3, 2), "#1");
    QCOMPARE(cell(6, 2), "#2");
    for (int i = 0; i < 7; ++i)
        QCOMPARE(cell(i, 3), "Unique pair");
    QTest::keyClick(table(), Qt::Key_Tab, Qt::ControlModifier);
    QCOMPARE(tabs->currentIndex(), 0);
    QCOMPARE(table()->currentIndex().row(), 3);
    QCOMPARE(detail(), conflict);
    QCOMPARE(cell(3, 3), "Conflict");
    open(1);
    QCOMPARE(cell(2, 1), "#3");
    QCOMPARE(cell(2, 2), "None");
    QCOMPARE(cell(2, 3), "Missing");
    table()->setCurrentIndex(table()->model()->index(3, 0));
    QCOMPARE(cell(3, 2), "4 candidates");
    QVERIFY(detail().contains("r2    #1, #8, #9, #10"));
    QCOMPARE(cell(7, 2), "#6");
    QCOMPARE(cell(7, 3), "Unidentified");
    auto* ids = dialog->findChild<QLineEdit*>();
    ids->setText("delivery-04, delivery-04");
    open(1);
    QCOMPARE(tabs->count(), 3);
    ids->setText("delivery-04, Delivery-01");
    open(1);
    QCOMPARE(cell(0, 0), "delivery-04");
    QCOMPARE(cell(0, 3), "Conflict");
    QCOMPARE(cell(1, 3), "Missing");
    QCOMPARE(cell(2, 0), "delivery-01");
    QCOMPARE(cell(2, 3), "Unexpected ID");
    QTest::keyClick(table(), Qt::Key_Escape);
    QTRY_VERIFY(w.isActiveWindow());
    QCOMPARE(state(w), prior);
    w.closeProject();
    mapp::Project reopened(QFile(path).filesystemFileName(), mapp::Project::Open::existing);
    QVERIFY(reopened.revisions() == saved);
    for (std::size_t i = 0; i < saved.size(); ++i)
        QVERIFY(reopened.load(saved[i]).rows == originals[i]);
}

void ProjectTest::searchNavigation() {
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.filePath("navigation.db");
    const QString body = "Delivery  📦  ·  Café\r\n"
                         "    requested     express\r\n"
                         "    fallback      standard\r\n"
                         "    confirmed     express";
    {
        mapp::Project file(QFile(path).filesystemFileName());
        auto previous = texts("express", "express");
        for (size_t i = 3; i <= 45; ++i)
            previous.rows.push_back({i, "TEXT", "bulk", 200, 0, mapp::har::MediaType::text_plain,
                                     mapp::har::BodyState::present, "express"});
        const auto key = file.save(previous).value();
        QVERIFY(file.save_note({key, 1, 2, {}, "Express", "Reviewer", "", "Check EXPRESS"}));
        auto current = texts("visible", body.toStdString());
        current.rows.back().ordinal = 3;
        current.rows.back().evidence = mapp::har::PreservedBytes{"raw-only express"};
        current.skipped.push_back({2, mapp::har::Reason::excluded});
        QVERIFY(file.save(current));
    }

    Preferences prefs(root.filePath("preferences.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    Workspace w(prefs);
    QVERIFY(w.openProject(path));
    focus(w);
    auto* filter = w.findChild<QLineEdit*>("filter");
    filter->setText("Before");
    QCOMPARE(model(w).rowCount(), 1);
    const auto before = state(w);
    QTest::keyClick(history(w), Qt::Key_F, Qt::ControlModifier | Qt::AltModifier);
    auto* dialog = w.findChild<QDialog*>("textSearch");
    QVERIFY(dialog);
    QTRY_VERIFY(dialog->isActiveWindow());
    auto* term = dialog->findChild<QLineEdit*>();
    auto* scope = dialog->findChild<QComboBox*>();
    auto* status = dialog->findChild<QLabel*>("searchStatus");
    auto* list = dialog->findChild<QTreeWidget*>();
    auto* preview = dialog->findChild<QPlainTextEdit*>("searchSource");
    auto* location = dialog->findChild<QLabel*>("searchLocation");
    QVERIFY(term && scope && status && list && preview && location);
    QTest::keyClick(scope, Qt::Key_End);
    term->setText("express");
    term->setCursorPosition(3);
    QTest::keyClick(term, Qt::Key_Return);
    QTRY_VERIFY(status->text().startsWith("Complete"));
    QCOMPARE(list->topLevelItemCount(), 47);
    list->setFocus();
    QTest::keyClick(list, Qt::Key_End);
    QTest::keyClick(list, Qt::Key_Up);
    const auto* row = list->currentItem();
    QCOMPARE(row->text(0), "r2");
    QCOMPARE(row->text(1), "Row #3");
    QCOMPARE(row->text(2), "2");
    const int scroll = list->verticalScrollBar()->value();
    QVERIFY(scroll > 0);

    QTest::keyClick(list, Qt::Key_Return);
    QVERIFY(preview->isVisible());
    QVERIFY(preview->hasFocus());
    QVERIFY(preview->isReadOnly());
    const auto text = QString(body).replace("\r\n", "\n");
    QCOMPARE(preview->toPlainText(), text);
    QCOMPARE(preview->textCursor().selectionStart(), text.indexOf("express"));
    QTest::keyClick(preview, Qt::Key_F3);
    QCOMPARE(preview->textCursor().selectedText(), "express");
    QCOMPARE(preview->textCursor().selectionStart(), text.lastIndexOf("express"));
    QVERIFY(location->text().contains("Match 2 of 2"));
    if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty())
        QVERIFY(dialog->grab().save(folder + "/search-navigation.png"));
    QTest::keyClick(preview, Qt::Key_Escape);
    QTRY_VERIFY(list->hasFocus());
    QVERIFY(!preview->isVisible());
    QCOMPARE(list->topLevelItemCount(), 47);
    QCOMPARE(list->currentItem(), row);
    QCOMPARE(list->verticalScrollBar()->value(), scroll);
    QCOMPARE(term->cursorPosition(), 3);
    QCOMPARE(state(w), before);

    QTest::keyClick(list, Qt::Key_Return);
    QCOMPARE(preview->textCursor().selectionStart(), text.lastIndexOf("express"));
    QTest::keyClick(preview, Qt::Key_F3);
    QVERIFY(location->text().contains("Note #1"));
    QCOMPARE(preview->textCursor().selectedText(), "Express");
    QTest::keyClick(preview, Qt::Key_F3);
    QCOMPARE(preview->toPlainText(), "Check EXPRESS");
    QCOMPARE(preview->textCursor().selectedText(), "EXPRESS");
    QTest::keyClick(preview, Qt::Key_F3, Qt::ShiftModifier);
    QTest::keyClick(preview, Qt::Key_F3, Qt::ShiftModifier);
    QCOMPARE(list->currentItem(), row);
    QCOMPARE(preview->textCursor().selectionStart(), text.lastIndexOf("express"));
    QTest::keyClick(preview, Qt::Key_F3, Qt::ShiftModifier);
    QTest::keyClick(preview, Qt::Key_F3, Qt::ShiftModifier);
    QVERIFY(location->text().contains("Row #45"));
    QCOMPARE(preview->toPlainText(), "express");
    term->clear();
    QVERIFY(preview->isHidden());
    QVERIFY(preview->toPlainText().isEmpty());
    QCOMPARE(list->topLevelItemCount(), 0);
    QTest::keyClick(term, Qt::Key_Escape);
    QTRY_VERIFY(history(w)->hasFocus());
    QCOMPARE(filter->text(), "Before");
    QCOMPARE(state(w), before);
}

void ProjectTest::sessionSearch() {
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    Preferences prefs(root.filePath("preferences.json"));
    Workspace w(prefs);
    w.showSource(texts("aaa", "aaa"), {"session", 1}, "Two identical rows");
    focus(w);
    QTest::keyClick(history(w), Qt::Key_F, Qt::ControlModifier | Qt::AltModifier);
    auto* dialog = w.findChild<QDialog*>("textSearch");
    QVERIFY(dialog);
    QTRY_VERIFY(dialog->isActiveWindow());
    auto* term = dialog->findChild<QLineEdit*>();
    auto* list = dialog->findChild<QTreeWidget*>();
    auto* preview = dialog->findChild<QPlainTextEdit*>("searchSource");
    QVERIFY(term && list && preview);
    term->setText("aa");
    QTest::keyClick(term, Qt::Key_Return);
    QTRY_COMPARE(list->topLevelItemCount(), 2);
    QTest::keyClick(term, Qt::Key_F3);
    QCOMPARE(list->currentItem()->text(0), "Session");
    QCOMPARE(list->currentItem()->text(1), "Row #1");
    QCOMPARE(preview->textCursor().selectedText(), "aa");
    QTest::keyClick(preview, Qt::Key_F3, Qt::ShiftModifier);
    QCOMPARE(list->currentItem()->text(1), "Row #2");
    QCOMPARE(preview->textCursor().selectionStart(), 0);
    QCOMPARE(preview->textCursor().selectedText(), "aa");
    QTest::keyClick(preview, Qt::Key_F3);
    QCOMPARE(list->currentItem()->text(1), "Row #1");
    QPointer<QDialog> previous(dialog);
    w.showSource(texts("new", "source"), {"session", 2}, "Replacement");
    QTRY_VERIFY(!previous);
}

void ProjectTest::reviewedCopy() {
    // Exercise QClipboard without writing the user's system clipboard.
    if (QGuiApplication::platformName() != "offscreen") {
        QProcess child;
        child.setProcessChannelMode(QProcess::ForwardedChannels);
        child.start(QCoreApplication::applicationFilePath(),
                    {"-platform", "offscreen", "reviewedCopy"});
        QVERIFY(child.waitForFinished());
        QCOMPARE(child.exitStatus(), QProcess::NormalExit);
        QCOMPARE(child.exitCode(), 0);
        return;
    }
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.filePath("copy.db");
    {
        mapp::Project file(QFile(path).filesystemFileName());
        mapp::ComparisonNote note{file.save(texts("hidden A", "hidden B")).value(),
                                  1,
                                  2,
                                  {},
                                  "Daily review",
                                  "Example",
                                  "summary",
                                  "Private draft"};
        QVERIFY(file.save_note(note));
    }
    Preferences prefs(root.filePath("preferences.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    auto layout = mapp::default_history_layout();
    layout.columns[0].pinned = true;
    layout.columns[4].visible = true;
    QVERIFY(
        prefs.edit(historyLayout, Scope::user, "", mapp::encode_history_layout(layout)).isEmpty());
    Workspace w(prefs);
    QVERIFY(w.openProject(path));
    focus(w);
    auto* clipboard = QGuiApplication::clipboard();
    clipboard->setText("Previous text");
    w.findChild<QLineEdit*>("filter")->setText("After");
    QTRY_COMPARE(model(w).rowCount(), 1);
    auto* table = history(w);
    table->setCurrentIndex(model(w).index(0, 1));
    QTest::keySequence(table, QKeySequence::Copy);
    QTRY_VERIFY(QApplication::activeModalWidget());
    auto* dialog = QApplication::activeModalWidget();
    QCOMPARE(dialog->objectName(), "reviewCopy");
    auto* confirm = dialog->findChild<QPushButton*>("confirmCopy");
    auto* preview = dialog->findChild<QPlainTextEdit*>("copyPreview");
    QVERIFY(preview->toPlainText().startsWith("No.: 2\nSource: After\nText: "));
    QVERIFY(preview->toPlainText().endsWith("\nStatus: Missing"));
    QCheckBox* source = nullptr;
    for (auto* check : dialog->findChildren<QCheckBox*>()) {
        if (check->text() == "Source")
            source = check;
        check->setChecked(false);
    }
    QVERIFY(!confirm->isEnabled());
    QVERIFY(source);
    source->click();
    QCOMPARE(preview->toPlainText(), "Source: After");
    QCOMPARE(clipboard->text(), "Previous text");
    confirm->click();
    QCOMPARE(clipboard->text(), "Source: After");
    QTRY_VERIFY(!QApplication::activeModalWidget());
    focus(w);
    QTest::keyClick(table, Qt::Key_C, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    dialog = QApplication::activeModalWidget();
    table->clearSelection();
    dialog->findChild<QPushButton*>("confirmCopy")->click();
    QCOMPARE(clipboard->text(), "Source: After");
    QTRY_VERIFY(!QApplication::activeModalWidget());
    focus(w);
    QTest::keyClick(table, Qt::Key_B, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    auto* book = QApplication::activeModalWidget();
    auto* details = book->findChild<QPlainTextEdit*>("savedNote");
    QVERIFY(details);
    details->selectAll();
    QTest::keySequence(details, QKeySequence::Copy);
    QTRY_VERIFY(QApplication::activeModalWidget() != book);
    dialog = QApplication::activeModalWidget();
    QVERIFY(dialog);
    QCOMPARE(dialog->objectName(), "reviewCopy");
    QVERIFY(!dialog->findChild<QPushButton*>("confirmCopy")->isEnabled());
    QCOMPARE(clipboard->text(), "Source: After");
    QTest::keyClick(dialog, Qt::Key_Escape);
    QTRY_COMPARE(QApplication::activeModalWidget(), book);
    QCOMPARE(clipboard->text(), "Source: After");
    book->findChild<QPushButton*>("copyNote")->click();
    QTRY_VERIFY(QApplication::activeModalWidget() != book);
    dialog = QApplication::activeModalWidget();
    confirm = dialog->findChild<QPushButton*>("confirmCopy");
    auto* consent = dialog->findChild<QCheckBox*>("copyConsent");
    consent->click();
    QVERIFY(confirm->isEnabled());
    for (auto* check : dialog->findChildren<QCheckBox*>())
        if (check->text() == "Author")
            check->click();
    QVERIFY(!confirm->isEnabled());
    QVERIFY(!consent->isChecked());
    if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty())
        QVERIFY(dialog->grab().save(folder + "/reviewed-copy.png"));
    consent->click();
    confirm->click();
    QCOMPARE(clipboard->text(), "Name: Daily review\nTags: summary\nNote: Private draft");
    book->close();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    focus(w);
    QTest::keyClick(table, Qt::Key_F, Qt::ControlModifier | Qt::AltModifier);
    auto* search = w.findChild<QDialog*>("textSearch");
    QVERIFY(search);
    QTRY_VERIFY(search->isActiveWindow());
    auto* term = search->findChild<QLineEdit*>();
    QTest::keyClick(search->findChild<QComboBox*>(), Qt::Key_End);
    term->setText("draft");
    QTest::keyClick(term, Qt::Key_Return);
    QTRY_VERIFY(search->findChild<QLabel*>("searchStatus")->text().startsWith("Complete"));
    QTest::keyClick(term, Qt::Key_F3);
    auto* sourceText = search->findChild<QPlainTextEdit*>("searchSource");
    QTRY_VERIFY(sourceText->hasFocus());
    clipboard->setText("Search previous");
    QTest::keySequence(sourceText, QKeySequence::Copy);
    QTRY_VERIFY(QApplication::activeModalWidget() != search);
    dialog = QApplication::activeModalWidget();
    QVERIFY(dialog);
    QCOMPARE(dialog->objectName(), "reviewCopy");
    QVERIFY(!dialog->findChild<QPushButton*>("confirmCopy")->isEnabled());
    QCOMPARE(dialog->findChild<QPlainTextEdit*>("copyPreview")->toPlainText(), "Selection: draft");
    QTest::keyClick(dialog, Qt::Key_Escape);
    QTRY_VERIFY(search->isActiveWindow());
    QCOMPARE(clipboard->text(), "Search previous");
    search->close();
}

void ProjectTest::collections() {
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    Preferences prefs(root.filePath("preferences.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    const auto path = root.filePath("delivery.db");
    const auto old = root.filePath("old.db");
    QString store;
    {
        mapp::Project file(QFile(path).filesystemFileName());
        QVERIFY(file.save(texts("previous", "version")));
        store = prefs.collectionPath(file.id());
        QVERIFY(prefs.isStoragePath(store));
    }
    QVERIFY(QFile::copy(path, old));
    auto pair = texts("Standard\nExpress", "Standard\nExpress");
    pair.rows[0].route = pair.rows[1].route = "Delivery";
    pair.rows[1].ordinal = 3;
    pair.skipped = {{2, mapp::har::Reason::excluded}};
    {
        mapp::Project file(QFile(path).filesystemFileName());
        const auto key = file.save(pair).value();
        QCOMPARE(file.save_note({key,
                                 1,
                                 3,
                                 {mapp::SavedProfile::lines_v1, false, false, 1, 1},
                                 "Shipping options",
                                 "Review team",
                                 "checkout",
                                 "Check the identical options in both deliveries."}),
                 1);
    }
    const auto database = contents(path);
    QPointer<QWidget> dialog;
    QTableWidget* items = nullptr;
    QComboBox *names = nullptr, *kind = nullptr, *source = nullptr;
    QPlainTextEdit* preview = nullptr;
    auto button = [&](QString id) { return dialog->findChild<QPushButton*>(id); };
    auto open = [&](Workspace& w) {
        focus(w);
        QTest::keyClick(history(w), Qt::Key_G, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(QApplication::activeModalWidget());
        dialog = QApplication::activeModalWidget();
        QCOMPARE(dialog->objectName(), "collections");
        QTRY_VERIFY(dialog->isActiveWindow());
        items = dialog->findChild<QTableWidget*>("collectionItems");
        names = dialog->findChild<QComboBox*>("collectionNames");
        kind = dialog->findChild<QComboBox*>("collectionKind");
        source = dialog->findChild<QComboBox*>("collectionObservation");
        preview = dialog->findChild<QPlainTextEdit*>("collectionPreview");
        QVERIFY(items && names && source && kind && preview);
    };
    auto name = [&](QString action, QString value) {
        button(action)->click();
        QTRY_VERIFY(qobject_cast<QInputDialog*>(QApplication::activeModalWidget()));
        auto* prompt = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
        QTRY_VERIFY(prompt->isActiveWindow());
        prompt->setTextValue(value);
        prompt->accept();
        QTRY_VERIFY(dialog->isActiveWindow());
    };
    auto reference = [&](int row) { return items->item(row, 3)->text(); };
    {
        Workspace w(prefs);
        QVERIFY(w.openProject(path));
        open(w);
        QCOMPARE(names->count(), 0);
        QVERIFY(!button("addReference")->isEnabled());
        name("newCollection", "Delivery review");
        QCOMPARE(names->count(), 1);
        QCOMPARE(source->count(), 2);
        auto* add = button("addReference");
        QTest::keyClick(add, Qt::Key_Space);
        QCOMPARE(reference(0), "Row #1");
        QCOMPARE(preview->toPlainText(), "Standard\nExpress");
        QTest::keyClick(source, Qt::Key_End);
        add->click();
        QCOMPARE(reference(1), "Row #3");
        QCOMPARE(preview->toPlainText(), "Standard\nExpress");
        kind->setCurrentText("Comparison");
        add->click();
        QCOMPARE(reference(2), "Result #1");
        QCOMPARE(items->item(2, 1)->text(), "Comparison");
        QVERIFY(preview->toPlainText().contains("lines v1"));
        kind->setCurrentText("Note");
        add->click();
        QVERIFY(preview->toPlainText().contains("identical options"));
        QCOMPARE(items->currentRow(), 3);
        QTRY_VERIFY(items->hasFocus());
        QTest::keyClick(items, Qt::Key_Up, Qt::ControlModifier);
        QCOMPARE(items->currentRow(), 2);
        QCOMPARE(items->item(2, 1)->text(), "Note");
        QTest::keyClick(items, Qt::Key_Down, Qt::ControlModifier);
        QCOMPARE(items->currentRow(), 3);
        items->setCurrentCell(1, 0);
        button("collectionUp")->click();
        QCOMPARE(reference(0), "Row #3");
        QCOMPARE(reference(1), "Row #1");
        items->setCurrentCell(3, 0);
        if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty()) {
            QCoreApplication::processEvents();
            QVERIFY(dialog->grab().save(folder + "/collections.png"));
        }
        name("newCollection", "Other");
        name("renameCollection", "Delivery review");
        QCOMPARE(names->currentText(), "Other");
        name("renameCollection", "Sample");
        QCOMPARE(names->currentText(), "Sample");
        kind->setCurrentText("Observation");
        add->click();
        QCOMPARE(items->rowCount(), 1);
        QCOMPARE(reference(0), "Row #3");
        QTest::keyClick(dialog, Qt::Key_Escape);
        QTRY_VERIFY(!dialog);
    }
    const auto saved = contents(store);
    QVERIFY(saved.contains("Delivery review"));
    for (auto privateText : {"Standard", "Shipping options", "identical options", "Review team"})
        QVERIFY(!saved.contains(privateText));
    {
        Workspace w(prefs);
        QVERIFY(w.openProject(old));
        open(w);
        QCOMPARE(items->rowCount(), 4);
        for (int i = 0; i < items->rowCount(); ++i) {
            items->setCurrentCell(i, 0);
            QVERIFY(dialog->findChild<QLabel*>("collectionDescription")
                        ->text()
                        .contains("unavailable"));
            QVERIFY(preview->toPlainText().isEmpty());
            QVERIFY(!button("openCollectionResult")->isEnabled());
        }
        QCOMPARE(contents(store), saved);
        QVERIFY(w.createProject(root.filePath("another.db")));
        QTRY_VERIFY(!dialog);
        open(w);
        QCOMPARE(names->count(), 0);
        QVERIFY(!QFile::exists(prefs.collectionPath(model(w).revision().project)));
    }
    {
        Workspace w(prefs);
        QVERIFY(w.openProject(path));
        open(w);
        QCOMPARE(names->count(), 2);
        QCOMPARE(items->rowCount(), 4);
        QCOMPARE(reference(0), "Row #3");
        QCOMPARE(reference(1), "Row #1");
        QCOMPARE(reference(2), "Result #1");
        QCOMPARE(items->item(2, 1)->text(), "Comparison");
        QCOMPARE(items->item(3, 1)->text(), "Note");
        button("removeReference")->click();
        QCOMPARE(items->rowCount(), 3);
        QCOMPARE(reference(0), "Row #1");
        names->setCurrentText("Sample");
        QCOMPARE(items->rowCount(), 1);
        QCOMPARE(reference(0), "Row #3");
        QCOMPARE(preview->toPlainText(), "Standard\nExpress");
        names->setCurrentText("Delivery review");
        items->setCurrentCell(1, 0);
        button("openCollectionResult")->click();
        QTRY_VERIFY(!dialog);
        QCOMPARE(model(w).revision().number, 2);
        QVERIFY(state(w).contains("A   #1"));
        QVERIFY(state(w).contains("B   #3"));
        QCOMPARE(contents(path), database);
        open(w);
        QCOMPARE(items->rowCount(), 3);
        names->setCurrentText("Sample");
        button("deleteCollection")->click();
        auto* confirm = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        QVERIFY(confirm);
        QCOMPARE(confirm->defaultButton(), confirm->button(QMessageBox::Cancel));
        confirm->reject();
        QCOMPARE(names->count(), 2);
        button("deleteCollection")->click();
        confirm = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        QVERIFY(confirm);
        confirm->button(QMessageBox::Yes)->click();
        QCOMPARE(names->count(), 1);
        QCOMPARE(names->currentText(), "Delivery review");
        QCOMPARE(items->rowCount(), 3);
        QCOMPARE(contents(path), database);
        const auto concurrent = contents(store) + "\n";
        writeFile(store, concurrent);
        button("removeReference")->click();
        QCOMPARE(contents(store), concurrent);
        QCOMPARE(items->rowCount(), 3);
        QVERIFY(dialog->findChild<QLabel*>("collectionStatus")->text().contains("Cannot save"));
        dialog->close();
        QTRY_VERIFY(!dialog);
    }
    {
        mapp::Project file(QFile(path).filesystemFileName());
        const auto original = contents(store);
        QCOMPARE(file.load(*file.latest()).rows, pair.rows);
        QCOMPARE(file.note(1).name, "Shipping options");
        Workspace w(prefs);
        QTimer::singleShot(30, &w, [] {
            auto* prompt = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            QVERIFY(prompt);
            for (auto* action : prompt->buttons())
                if (action->text() == "Open read-only") {
                    action->click();
                    return;
                }
            prompt->reject();
        });
        QVERIFY(w.openProject(path));
        open(w);
        QCOMPARE(items->rowCount(), 3);
        for (auto id : {"newCollection", "renameCollection", "deleteCollection", "addReference",
                        "collectionUp", "collectionDown", "removeReference"})
            QVERIFY(!button(id)->isEnabled());
        QCOMPARE(contents(store), original);
    }
    {
        const auto malformed =
            QByteArray(saved).replace("[\"observation\",2,3]", "[\"observation\"]");
        QVERIFY(malformed != saved);
        writeFile(store, malformed);
        Workspace w(prefs);
        QVERIFY(w.openProject(path));
        open(w);
        QCOMPARE(names->count(), 0);
        QVERIFY(!button("newCollection")->isEnabled());
        QVERIFY(dialog->findChild<QLabel*>("collectionStatus")->text().contains("Cannot read"));
        QCOMPARE(contents(store), malformed);
    }
}

void ProjectTest::projectEdits() {
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    Preferences prefs(root.filePath("preferences.json"));
    const auto path = root.filePath("first.db"), other = root.filePath("second.db");
    for (const auto& file : {path, other}) {
        mapp::Project db(QFile(file).filesystemFileName());
        const auto key = db.save(texts("Standard", "Express")).value();
        QVERIFY(db.save_note({key, 1, 2, {}, "Delivery", "Reviewer", "", "Check order."}));
        ProjectEdits initial;
        initial.setOwner(QString::fromStdString(db.id()));
        CollectionStore groups(prefs.collectionPath(db.id()), db);
        QVERIFY(groups
                    .replace({{"Options",
                               {{CollectionEntry::observation, 1, 1},
                                {CollectionEntry::observation, 1, 2}}}},
                             initial, "prepare fixture")
                    .isEmpty());
    }
    const auto firstDb = contents(path), secondDb = contents(other);
    Workspace a(prefs), b(prefs);
    auto action = [](Workspace& w, const QString& text) -> QAction* {
        for (auto* item : w.findChildren<QAction*>())
            if (item->text() == text)
                return item;
        return nullptr;
    };
    auto* undo = action(a, "Undo project edit");
    auto* redo = action(a, "Redo project edit");
    auto* otherRedo = action(b, "Redo project edit");
    QVERIFY(undo && redo && otherRedo);
    QVERIFY(!undo->isEnabled() && !redo->isEnabled());
    QVERIFY(a.openProject(path));
    QVERIFY(b.openProject(other));
    const auto id = model(a).revision().project;
    const auto groups = prefs.collectionPath(id), notes = prefs.reviewPath(id);
    const auto search = prefs.searchPath(id);
    const auto otherNotes = prefs.reviewPath(model(b).revision().project);
    const auto original = contents(groups);
    const auto before = state(a);
    auto step = [](Workspace& w, bool forward) {
        focus(w);
        QTest::keyClick(history(w), Qt::Key_Z,
                        forward ? Qt::ControlModifier | Qt::ShiftModifier : Qt::ControlModifier);
    };
    auto resolve = [](Workspace& w) {
        focus(w);
        QTest::keyClick(history(w), Qt::Key_B, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(QApplication::activeModalWidget());
        QPointer<QWidget> dialog = QApplication::activeModalWidget();
        auto* list = dialog->findChild<QListWidget*>("snapshots");
        QVERIFY(list);
        QTRY_VERIFY(list->hasFocus());
        QTest::keyClick(list, Qt::Key_R, Qt::ControlModifier);
        QVERIFY(list->currentItem()->text().contains("Resolved"));
        dialog->close();
        QTRY_VERIFY(!dialog);
    };

    focus(a);
    QTest::keyClick(history(a), Qt::Key_G, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    QPointer<QWidget> dialog = QApplication::activeModalWidget();
    auto* table = dialog->findChild<QTableWidget*>("collectionItems");
    QVERIFY(table && table->rowCount() == 2);
    dialog->findChild<QPushButton*>("collectionDown")->click();
    QCOMPARE(table->item(0, 3)->text(), "Row #2");
    dialog->close();
    QTRY_VERIFY(!dialog);
    const auto reordered = contents(groups);
    QVERIFY(reordered != original);
    QCOMPARE(undo->text(), "Undo reorder collection");
    QVERIFY(undo->isEnabled() && !redo->isEnabled());
    resolve(a);
    const auto resolved = contents(notes);
    QVERIFY(resolved.contains("[[1,1]]"));
    QCOMPARE(undo->text(), "Undo resolve note");

    focus(a);
    QTest::keyClick(history(a), Qt::Key_F, Qt::ControlModifier | Qt::AltModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    dialog = QApplication::activeModalWidget();
    QTRY_VERIFY(dialog->isActiveWindow());
    dialog->findChild<QLineEdit*>()->setText("Express");
    auto name = [&](const char* command, const char* text) {
        dialog->findChild<QPushButton*>(command)->click();
        auto* prompt = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
        QVERIFY(prompt);
        QTRY_VERIFY(prompt->isActiveWindow());
        prompt->setTextValue(text);
        prompt->accept();
        QTRY_VERIFY(dialog->isActiveWindow());
    };
    name("saveSearch", "Old");
    const auto old = contents(search);
    name("renameSearch", "New");
    const auto renamed = contents(search);
    QVERIFY(renamed.contains("New") && !renamed.contains("Old"));
    dialog->close();
    QTRY_VERIFY(!dialog);
    QCOMPARE(undo->text(), "Undo rename saved search");

    // Neither a held lock nor a concurrent edit may consume a history entry.
    QLockFile lock(search + ".lock");
    QVERIFY(lock.tryLock());
    step(a, false);
    QCOMPARE(contents(search), renamed);
    QVERIFY(a.statusBar()->currentMessage().contains("Cannot apply"));
    QVERIFY(!redo->isEnabled());
    lock.unlock();
    writeFile(search, "changed elsewhere");
    step(a, false);
    QCOMPARE(contents(search), "changed elsewhere");
    QCOMPARE(undo->text(), "Undo rename saved search");
    writeFile(search, renamed);
    step(a, false);
    QCOMPARE(contents(search), old);
    QCOMPARE(redo->text(), "Redo rename saved search");
    step(a, false);
    QVERIFY(!QFile::exists(search));
    step(a, false);
    QVERIFY(!QFile::exists(notes));
    step(a, false);
    QCOMPARE(contents(groups), original);
    QVERIFY(!undo->isEnabled());
    QCOMPARE(redo->text(), "Redo reorder collection");
    step(a, true);
    QCOMPARE(contents(groups), reordered);
    QCOMPARE(redo->text(), "Redo resolve note");
    // A replacement appeared where the redo expects no file.
    writeFile(notes, "new review file");
    step(a, true);
    QCOMPARE(contents(notes), "new review file");
    QCOMPARE(redo->text(), "Redo resolve note");
    QVERIFY(QFile::remove(notes));
    step(a, true);
    QCOMPARE(contents(notes), resolved);
    step(a, true);
    QCOMPARE(contents(search), old);
    step(a, true);
    QCOMPARE(contents(search), renamed);
    QVERIFY(!redo->isEnabled());
    QCOMPARE(state(a), before);

    // Two windows may independently redo. A new edit forks just one history.
    resolve(b);
    const auto second = contents(otherNotes);
    step(b, false);
    QVERIFY(!QFile::exists(otherNotes));
    step(a, false);
    step(a, false);
    step(a, false);
    QVERIFY(redo->isEnabled() && otherRedo->isEnabled());
    resolve(a);
    QVERIFY(!redo->isEnabled() && otherRedo->isEnabled());
    step(b, true);
    QCOMPARE(contents(otherNotes), second);
    QCOMPARE(contents(notes), resolved);
    QVERIFY(!QFile::exists(search));
    QCOMPARE(contents(path), firstDb);
    QCOMPARE(contents(other), secondDb);

    QVERIFY(a.createProject(root.filePath("different.db")));
    QVERIFY(!undo->isEnabled() && !redo->isEnabled());
    QVERIFY(b.openProject(path));
    QVERIFY(!otherRedo->isEnabled());
    QVERIFY(action(b, "Undo project edit") && !action(b, "Undo project edit")->isEnabled());
    step(b, false);
    QCOMPARE(contents(notes), resolved);
    QCOMPARE(contents(otherNotes), second);
}

void ProjectTest::noteReview() {
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    Preferences prefs(root.filePath("preferences.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    const auto path = root.filePath("delivery.db");
    const auto other = root.filePath("unrelated.db");
    QString store;
    for (const auto& file : {path, other}) {
        mapp::Project project(QFile(file).filesystemFileName());
        auto source = texts("Standard\nExpress", "Standard\nPickup");
        source.rows[1].ordinal = 3;
        source.skipped = {{2, mapp::har::Reason::excluded}};
        const auto old = project.save(source).value();
        const auto current = project.save(texts("Today", "Tomorrow")).value();
        QCOMPARE(project.save_note({old,
                                    1,
                                    3,
                                    {mapp::SavedProfile::lines_v1, false, false, 1, 1},
                                    "Shipping options",
                                    "Review team",
                                    "checkout",
                                    "Did pickup replace express delivery?",
                                    true}),
                 1);
        for (auto name : {"Dispatch times", "Arrival window", "Local delivery"})
            QVERIFY(project.save_note({current,
                                       1,
                                       2,
                                       {mapp::SavedProfile::preserved_v1},
                                       name,
                                       "Review team",
                                       "timing",
                                       "Confirm the new window."}));
        if (file == other)
            continue;
        store = prefs.reviewPath(project.id());
        QVERIFY(prefs.isStoragePath(store));
        CollectionStore groups(prefs.collectionPath(project.id()), project);
        ProjectEdits edits;
        edits.setOwner(QString::fromStdString(project.id()));
        // Same result as a comparison, a stale revision, a duplicate and a second collection.
        QVERIFY(groups
                    .replace({{"Delivery",
                               {{CollectionEntry::comparison, 2, 4},
                                {CollectionEntry::note, 1, 3},
                                {CollectionEntry::note, 2, 2},
                                {CollectionEntry::note, 1, 1},
                                {CollectionEntry::note, 1, 1}}},
                              {"Shipping", {{CollectionEntry::note, 1, 1}}}},
                             edits, "set up collections")
                    .isEmpty());
    }
    const auto original = contents(path);
    QPointer<QWidget> dialog;
    QListWidget* list = nullptr;
    QComboBox *group = nullptr, *filter = nullptr;
    QPushButton* toggle = nullptr;
    auto press = [](Qt::Key key, Qt::KeyboardModifiers mods = Qt::ControlModifier) {
        QVERIFY(QApplication::focusWidget());
        QTest::keyClick(QApplication::focusWidget(), key, mods);
        QCoreApplication::processEvents();
    };
    auto open = [&](Workspace& w) {
        focus(w);
        press(Qt::Key_B, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(QApplication::activeModalWidget());
        dialog = QApplication::activeModalWidget();
        list = dialog->findChild<QListWidget*>("snapshots");
        group = dialog->findChild<QComboBox*>("noteCollection");
        filter = dialog->findChild<QComboBox*>("reviewFilter");
        toggle = dialog->findChild<QPushButton*>("toggleReview");
        QVERIFY(list && group && filter && toggle);
        QTRY_VERIFY(list->hasFocus());
    };
    {
        Workspace w(prefs);
        QVERIFY(w.openProject(path));
        focus(w);
        press(Qt::Key_A, Qt::AltModifier);
        press(Qt::Key_Down, Qt::NoModifier);
        press(Qt::Key_B, Qt::AltModifier);
        press(Qt::Key_Return);
        const auto before = state(w);
        auto* active = w.findChild<Comparison*>();
        const auto selection = active->selection();
        QVERIFY(selection);
        open(w);
        press(Qt::Key_G);
        QTRY_VERIFY(group->hasFocus());
        press(Qt::Key_Down, Qt::NoModifier);
        QCOMPARE(group->currentText(), "Delivery");
        press(Qt::Key_T);
        QTRY_VERIFY(filter->hasFocus());
        press(Qt::Key_Down, Qt::NoModifier);
        QCOMPARE(filter->currentText(), "Open");
        press(Qt::Key_L);
        QTRY_VERIFY(list->hasFocus());
        QCOMPARE(list->currentRow(), 2);
        QVERIFY(list->isRowHidden(0) && list->isRowHidden(1));
        QVERIFY(!list->item(2)->text().contains("Outdated"));
        press(Qt::Key_Down, Qt::NoModifier);
        QCOMPARE(list->currentRow(), 3);
        auto* reference = dialog->findChild<QLabel*>("snapshotReference");
        QVERIFY(reference->text().contains("Outdated evidence"));
        QVERIFY(reference->text().contains("Latest r2"));
        QVERIFY(reference->text().contains("Source r1"));
        auto* tabs = dialog->findChild<QTabWidget*>("notebookCitations");
        QVERIFY(tabs);
        press(Qt::Key_1);
        QCOMPARE(tabs->currentIndex(), 1);
        QVERIFY(tabs->currentWidget()->hasFocus());
        QCOMPARE(static_cast<QPlainTextEdit*>(tabs->currentWidget())->toPlainText(),
                 "Standard\nExpress");
        press(Qt::Key_2);
        QCOMPARE(tabs->currentIndex(), 2);
        QVERIFY(tabs->tabText(2).contains("#3"));
        QCOMPARE(static_cast<QPlainTextEdit*>(tabs->currentWidget())->toPlainText(),
                 "Standard\nPickup");
        press(Qt::Key_0);
        QCOMPARE(tabs->currentIndex(), 0);
        if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty()) {
            QTest::qWait(60);
            QVERIFY(dialog->grab().save(folder + "/note-review.png"));
        }
        press(Qt::Key_R);
        QCOMPARE(list->currentRow(), 2);
        QVERIFY(list->isRowHidden(3));
        QVERIFY(list->item(3)->text().contains("Resolved"));
        QVERIFY(list->item(3)->text().contains("Outdated"));
        QVERIFY(!contents(store).contains("Shipping"));
        press(Qt::Key_Escape, Qt::NoModifier);
        QTRY_VERIFY(!dialog);
        QCOMPARE(state(w), before);
        QCOMPARE(active->selection(), selection);
        QCOMPARE(model(w).revision().number, 2);
    }
    const auto saved = contents(store);
    QVERIFY(!saved.isEmpty());
    {
        mapp::Project writer(QFile(path).filesystemFileName());
        Workspace w(prefs);
        QTimer::singleShot(30, &w, [] {
            auto* prompt = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            QVERIFY(prompt);
            for (auto* action : prompt->buttons())
                if (action->text() == "Open read-only") {
                    action->click();
                    return;
                }
            prompt->reject();
        });
        QVERIFY(w.openProject(path));
        open(w);
        filter->setCurrentText("Resolved");
        QCOMPARE(list->currentRow(), 3);
        QVERIFY(!toggle->isEnabled());
        press(Qt::Key_R);
        QCOMPARE(contents(store), saved);
    }
    {
        Workspace w(prefs);
        QVERIFY(w.openProject(other));
        open(w);
        filter->setCurrentText("Resolved");
        QCOMPARE(list->currentRow(), -1);
        QVERIFY(!toggle->isEnabled());
        QCOMPARE(group->count(), 1);
        QVERIFY(w.openProject(path));
        QTRY_VERIFY(!dialog);
        open(w);
        press(Qt::Key_G);
        press(Qt::Key_End, Qt::NoModifier);
        QCOMPARE(group->currentText(), "Shipping");
        press(Qt::Key_T);
        press(Qt::Key_End, Qt::NoModifier);
        QCOMPARE(filter->currentText(), "Resolved");
        QCOMPARE(list->currentRow(), 3);
        QVERIFY(toggle->text().contains("Reopen"));
        press(Qt::Key_R);
        QCOMPARE(list->currentRow(), -1);
        QVERIFY(!toggle->isEnabled());
        QVERIFY(dialog->findChild<QPlainTextEdit*>("savedNote")->toPlainText().isEmpty());
        QVERIFY(QJsonDocument::fromJson(contents(store)).object()["resolved"].toArray().isEmpty());
        QVERIFY(!contents(store).isEmpty() && saved != contents(store));
        filter->setCurrentText("Open");
        QCOMPARE(list->currentRow(), 3);
        QVERIFY(list->item(3)->text().contains("Open"));
        // External changes block overwrites, leaving the in-memory state intact.
        writeFile(store, "{}");
        press(Qt::Key_R);
        QVERIFY(dialog->findChild<QLabel*>("reviewStatus")->text().contains("Cannot save"));
        QCOMPARE(list->currentRow(), 3);
        QCOMPARE(contents(store), "{}");
        dialog->close();
        QTRY_VERIFY(!dialog);
        open(w);
        QVERIFY(!toggle->isEnabled() && !filter->isEnabled());
        QVERIFY(dialog->findChild<QLabel*>("reviewStatus")->text().contains("Cannot read"));
        QCOMPARE(contents(store), "{}");
    }
    QCOMPARE(contents(path), original);
}

void ProjectTest::notebook() {
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.filePath("delivery.db");
    Preferences prefs(root.filePath("preferences.json"));
    Workspace w(prefs);
    QVERIFY(w.createProject(path));
    focus(w);
    auto key = [](Qt::Key code, Qt::KeyboardModifiers mods = Qt::NoModifier) {
        QVERIFY(QApplication::focusWidget());
        QTest::keyClick(QApplication::focusWidget(), code, mods);
        QCoreApplication::processEvents();
    };
    const auto ctrl = Qt::ControlModifier;
    const auto save = ctrl | Qt::AltModifier;
    const auto open = ctrl | Qt::ShiftModifier;
    key(Qt::Key_D, ctrl);
    key(Qt::Key_N, save);
    QVERIFY(w.statusBar()->currentMessage().contains("commit"));
    QVERIFY(!QApplication::activeModalWidget());
    commit(w, QMessageBox::Save);
    focus(w);
    const auto original = model(w).revision();
    QCOMPARE(original.number, 1);
    key(Qt::Key_A, Qt::AltModifier);
    key(Qt::Key_Down);
    key(Qt::Key_B, Qt::AltModifier);
    key(Qt::Key_Return, ctrl);
    key(Qt::Key_J, ctrl);
    auto* active = w.findChild<QTableView*>("comparison");
    auto* tabs = w.findChild<QTabBar*>("profiles");
    QCOMPARE(active->currentIndex().row(), 1);
    auto write = [&](QString name, bool mark) {
        key(Qt::Key_N, save);
        auto* dialog = QApplication::activeModalWidget();
        QVERIFY(dialog && dialog->objectName() == "saveNote");
        auto* submit = dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save);
        QVERIFY(!submit->isEnabled());
        QTRY_VERIFY(dialog->findChild<QLineEdit*>("snapshotName")->hasFocus());
        QTest::keyClicks(QApplication::focusWidget(), name);
        key(Qt::Key_Tab);
        QTest::keyClicks(QApplication::focusWidget(), "Reviewer");
        key(Qt::Key_Tab);
        QTest::keyClicks(QApplication::focusWidget(), mark ? "repeat, review, repeat" : "other");
        key(Qt::Key_Tab);
        auto* body = dialog->findChild<QPlainTextEdit*>("noteBody");
        QVERIFY(body->hasFocus());
        if (mark) {
            body->setPlainText(QString(8193, 'a'));
            submit->click();
            QVERIFY(dialog->findChild<QLabel*>("noteStatus")->text().contains("8192"));
        }
        body->setPlainText("The selected copy · 調査\n<plain text>");
        if (mark) {
            // A shared sort preference can change in a second window during a draft.
            auto layout = mapp::default_history_layout();
            layout.sort = {{mapp::HistoryColumn::ordinal, true}};
            QVERIFY(prefs.edit(historyLayout, Scope::user, "", mapp::encode_history_layout(layout))
                        .isEmpty());
            QCOMPARE(model(w).at(0)->ordinal, 2u);
            QCOMPARE(QApplication::activeModalWidget(), dialog);
            QCOMPARE(body->toPlainText(), "The selected copy · 調査\n<plain text>");
        }
        key(Qt::Key_Tab);
        if (mark)
            key(Qt::Key_Space);
        QVERIFY(submit->isEnabled());
        submit->setFocus();
        key(Qt::Key_Space);
        QTRY_VERIFY(!QApplication::activeModalWidget());
        QTRY_VERIFY(w.isActiveWindow());
    };
    write("Second standard", true);
    QCOMPARE(model(w).revision(), original);
    tabs->setCurrentIndex(1);
    write("Exact text", false);
    auto openBook = [&] {
        key(Qt::Key_B, open);
        QTRY_VERIFY(QApplication::activeModalWidget());
        QCOMPARE(QApplication::activeModalWidget()->objectName(), "notebook");
    };
    openBook();
    auto* dialog = QApplication::activeModalWidget();
    QVERIFY(dialog);
    auto* list = dialog->findChild<QListWidget*>("snapshots");
    auto* title = dialog->findChild<QLabel*>("snapshotReference");
    auto* query = dialog->findChild<QLineEdit*>("noteFilter");
    auto* details = dialog->findChild<QPlainTextEdit*>("savedNote");
    QCOMPARE(list->count(), 2);
    QVERIFY(title->text().contains("Current selection"));
    QCOMPARE(dialog->findChild<QTabBar*>("profiles")->currentIndex(), 1);
    QTRY_VERIFY(list->hasFocus());
    key(Qt::Key_Down);
    QVERIFY(title->text().contains("Earlier result"));
    QVERIFY(title->text().contains("Active profile Preserved text v1"));
    auto verify = [](QWidget* book) {
        auto text = book->findChild<QLabel*>("snapshotReference")->text();
        QVERIFY(text.contains("Result #1"));
        QVERIFY(text.contains("Source r1"));
        QVERIFY(text.contains("A #1 / B #2"));
        QVERIFY(text.contains("Alignment 2"));
        QVERIFY(text.contains("A 2 / B 1"));
        auto* pairing = book->findChild<QComboBox*>("pairing");
        QCOMPARE(pairing->currentIndex(), 1);
        QVERIFY(!pairing->isEnabled());
        auto* table = book->findChild<QTableView*>("comparison");
        QCOMPARE(table->currentIndex().row(), 1);
        QCOMPARE(table->model()->index(1, 0).data().toInt(), 2);
        QCOMPARE(table->model()->index(1, 3).data().toInt(), 1);
        QCOMPARE(table->model()->index(1, 1).data().toString(), "standard");
    };
    verify(dialog);
    QVERIFY(details->toPlainText().contains("repeat, review\n"));
    QVERIFY(details->toPlainText().contains("調査\n<plain text>"));
    if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty()) {
        QTest::qWait(60);
        QVERIFY(dialog->grab().save(folder + "/notebook.png"));
    }
    query->setText("absent");
    QCOMPARE(list->currentRow(), -1);
    QVERIFY(details->toPlainText().isEmpty());
    query->setText("REPEAT");
    QCOMPARE(list->currentRow(), 1);
    query->clear();
    dialog->findChild<QCheckBox*>("onlyBookmarks")->click();
    QVERIFY(list->item(0)->isHidden());
    verify(dialog);
    key(Qt::Key_Escape);
    QTRY_VERIFY(w.isActiveWindow());
    QCOMPARE(tabs->currentIndex(), 1);
    tabs->setCurrentIndex(0);
    active->setCurrentIndex(active->model()->index(1, 1));
    key(Qt::Key_X, open);
    write("Transposed", false);
    openBook();
    dialog = QApplication::activeModalWidget();
    QVERIFY(dialog);
    auto* preview = dialog->findChild<QTableView*>("comparison");
    QCOMPARE(preview->currentIndex().row(), 1);
    QCOMPARE(preview->model()->index(1, 0).data().toInt(), 1);
    QCOMPARE(preview->model()->index(1, 3).data().toInt(), 2);
    key(Qt::Key_Escape);
    QTRY_VERIFY(w.isActiveWindow());
    key(Qt::Key_N, save);
    QTRY_VERIFY(QApplication::activeModalWidget());
    w.closeProject();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    {
        mapp::Project file(QFile(path).filesystemFileName(), mapp::Project::Open::existing);
        QCOMPARE(file.latest().value(), original);
        QCOMPARE(file.notes().size(), 3u);
        QCOMPARE(file.load(original).rows[0].text, "standard\nstandard\nexpress\n");
        auto wrong = file.notes().back().selection;
        wrong.line_a = 1;
        const auto source = file.load(original);
        Comparison check;
        QVERIFY(!check.preview(source.rows[0], source.rows[1], wrong));
        QVERIFY(file.save(texts("new", "revision")));
    }
    QVERIFY(w.openProject(path));
    focus(w);
    openBook();
    dialog = QApplication::activeModalWidget();
    QVERIFY(dialog);
    dialog->findChild<QCheckBox*>("onlyBookmarks")->click();
    verify(dialog);
    QVERIFY(dialog->findChild<QLabel*>("snapshotReference")->text().contains("Earlier result"));
    QCOMPARE(model(w).revision().number, 2);
    QVERIFY(w.createProject(root.filePath("other.db")));
    QTRY_VERIFY(!QApplication::activeModalWidget());
    focus(w);
    key(Qt::Key_B, open);
    QVERIFY(w.statusBar()->currentMessage().contains("No snapshots"));
}

void ProjectTest::eventTimeline() {
    using namespace mapp::events;
    using mapp::har::Permission;
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.filePath("events.db");
    const auto other = root.filePath("other.db");
    {
        mapp::Project file(QFile(path).filesystemFileName());
        std::istringstream first("{}");
        QVERIFY(std::holds_alternative<mapp::EventRevision>(file.import_events(first)));
        // Same label under two protocols, out-of-order offsets, a tied start and a skipped line.
        const Stream cart{Protocol::websocket, "checkout"};
        const Stream shipping{Protocol::sse, "checkout"};
        Review review;
        std::stringstream source;
        auto add = [&](Stream stream, const char* direction, const char* fields,
                       Permission permission = Permission::approve, bool timing = true) {
            const auto protocol = stream == cart ? "websocket" : "sse";
            source << R"({"format":"events-v1","protocol":")" << protocol
                   << R"(","stream":"checkout","direction":")" << direction << R"(",)" << fields
                   << "}\n";
            review.emplace(review.size() + 1, Approval{stream, permission, timing});
        };
        add(cart, "sent",
            R"("at":"2026-01-02T10:00:00Z","end":"2026-01-02T10:00:00.06Z","data":"<b>request</b>")");
        add(shipping, "received",
            R"("at":"2026-01-02T11:00:00.100+01:00","data":"standard\nexpress")");
        add(cart, "received", R"("at":"1998-01-02T00:00:00Z","data":"OMIT_CART")", Permission::omit,
            false);
        add(shipping, "received", R"("end":"2026-01-02T10:00:00.22Z")");
        add(cart, "sent", R"("at":"2026-01-02T10:00:00.120Z","data":"")");
        add(shipping, "received", R"("data":"OMIT_PARTIAL")", Permission::truncated);
        add(cart, "received",
            R"("at":"2026-01-02T11:00:00.075+01:00","encoding":"base64","data":"OMIT_BINARY")");
        add(shipping, "sent", R"("data":"OMIT_INVALID")");
        add(cart, "received",
            R"("at":"2026-01-02T10:00:00.120Z","end":"2026-01-02T10:00:00.260Z","data":"Delivery options\n\n  standard    3–5 days\n  express     1–2 days")");
        add(cart, "sent",
            R"("at":"2026-01-02T10:00:00.280Z","end":"2026-01-02T10:00:00.390Z","data":"express")");
        add(cart, "received", R"("at":"2026-01-02T10:00:00.450Z","data":"confirmed")");
        add(cart, "received", R"("at":"2026-01-02T10:00:00.500Z","data":"complete")");
        QVERIFY(std::holds_alternative<mapp::EventRevision>(file.import_events(source, review)));
    }
    Preferences prefs(root.filePath("preferences.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    Workspace w(prefs);
    QVERIFY(w.openProject(path));
    focus(w);
    const auto before = state(w);
    auto open = [&] {
        QTest::keyClick(history(w), Qt::Key_E, Qt::ControlModifier | Qt::ShiftModifier);
    };
    open();
    QPointer<QDialog> dialog = w.findChild<QDialog*>("eventTimeline");
    QVERIFY(dialog);
    auto* revision = dialog->findChild<QComboBox*>("eventRevision");
    auto* streams = dialog->findChild<QComboBox*>("eventStream");
    auto* filter = dialog->findChild<QComboBox*>("eventDirection");
    auto* order = dialog->findChild<QComboBox*>("eventOrder");
    auto* ordinal = dialog->findChild<QLineEdit*>("eventOrdinal");
    auto* table = dialog->findChild<QTableView*>("eventRows");
    auto* detail = dialog->findChild<QLabel*>("eventTimes");
    auto* counts = dialog->findChild<QLabel*>("eventCounts");
    auto* message = dialog->findChild<QLabel*>("eventMessage");
    auto* text = dialog->findChild<QPlainTextEdit*>("eventPayload");
    auto* stateLabel = dialog->findChild<QLabel*>("eventPayloadState");
    QVERIFY(revision && streams && filter && order && ordinal && table && detail && counts &&
            message && text && stateLabel);
    QTRY_VERIFY(table->hasFocus());
    auto* rows = table->model();
    auto value = [&](int row, int column) { return rows->index(row, column).data().toString(); };
    auto checkChart = [&](QStringList expected) {
        QCOMPARE(rows->rowCount(), expected.size());
        for (int i = 0; i < rows->rowCount(); ++i) {
            QCOMPARE(value(i, 0), expected[i]);
            const auto chart = rows->index(i, 4).data(Qt::AccessibleTextRole).toString();
            QVERIFY(chart.startsWith("#" + expected[i] + "   " + value(i, 1) + "   Start " +
                                     value(i, 2)));
            QCOMPARE(value(i, 4) == "Missing start", value(i, 2) == "Missing");
            QCOMPARE(rows->index(i, 4).data(Qt::UserRole).isValid(), value(i, 2) != "Missing");
            QCOMPARE(rows->index(i, 4).data(Qt::UserRole + 2).toBool(), value(i, 1) == "Sent");
        }
    };
    auto jump = [&](const char* number) {
        QTest::keyClick(QApplication::focusWidget(), Qt::Key_G, Qt::ControlModifier);
        QTRY_VERIFY(ordinal->hasFocus());
        QTest::keyClicks(ordinal, number);
        QTest::keyClick(ordinal, Qt::Key_Return);
    };
    QCOMPARE(revision->currentText(), "r2");
    QCOMPARE(streams->count(), 2);
    QVERIFY(streams->currentText().startsWith("WebSocket"));
    checkChart({"1", "3", "5", "7", "9", "10", "11", "12"});
    QVERIFY(counts->text().contains("3 sent"));
    QVERIFY(counts->text().contains("5 received"));
    QVERIFY(counts->text().contains("1 missing"));
    QVERIFY(rows->headerData(4, Qt::Horizontal).toString().contains("500 ms"));
    QCOMPARE(rows->headerData(4, Qt::Horizontal, Qt::UserRole).toDouble(), 500.0);
    QCOMPARE(rows->index(0, 4).data(Qt::UserRole).toDouble(), 0.0);
    QCOMPARE(rows->index(4, 4).data(Qt::UserRole).toDouble(), 0.24);
    QCOMPARE(rows->index(4, 4).data(Qt::UserRole + 1).toDouble(), 0.52);
    QCOMPARE(rows->index(7, 4).data(Qt::UserRole).toDouble(), 1.0);
    QVERIFY(text->isReadOnly());
    QCOMPARE(text->toPlainText(), "<b>request</b>");
    QTest::keyClick(table, Qt::Key_Down);
    QVERIFY(text->toPlainText().isEmpty());
    QVERIFY(stateLabel->text().contains("Withheld"));
    QVERIFY(!detail->text().contains("1998"));
    QTest::keyClick(table, Qt::Key_Down);
    QVERIFY(stateLabel->text().contains("Empty"));
    QTest::keyClick(table, Qt::Key_Down);
    QVERIFY(stateLabel->text().contains("Encoded"));
    QVERIFY(text->toPlainText().isEmpty());
    QTest::keyClick(streams, Qt::Key_End);
    QVERIFY(streams->currentText().startsWith("SSE"));
    checkChart({"2", "4", "6"});
    QCOMPARE(text->toPlainText(), "standard\nexpress");
    jump("4");
    QVERIFY(detail->text().contains("2026-01-02T10:00:00.22Z"));
    QVERIFY(stateLabel->text().contains("Unavailable"));
    QVERIFY(text->toPlainText().isEmpty());
    jump("6");
    QVERIFY(stateLabel->text().contains("Truncated"));
    QVERIFY(text->toPlainText().isEmpty());
    jump("8");
    QVERIFY(message->text().contains("entry.invalid"));
    QCOMPARE(table->currentIndex().row(), 2);
    jump("99");
    QVERIFY(message->text().contains("Enter a source number"));
    QCOMPARE(table->currentIndex().row(), 2);
    QTest::keyClick(filter, Qt::Key_Down);
    QCOMPARE(rows->rowCount(), 0);
    QVERIFY(text->toPlainText().isEmpty());
    QVERIFY(detail->text().isEmpty());
    jump("9");
    QTRY_VERIFY(table->hasFocus());
    QCOMPARE(filter->currentIndex(), 0);
    QCOMPARE(streams->currentIndex(), 0);
    QCOMPARE(table->currentIndex().row(), 4);
    QVERIFY(text->toPlainText().contains("Delivery options"));
    QTest::keyClick(order, Qt::Key_End);
    checkChart({"1", "7", "5", "9", "10", "11", "12", "3"});
    QCOMPARE(table->currentIndex().row(), 3);
    if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty())
        QVERIFY(dialog->grab().save(folder + "/event-timeline.png"));
    QTest::keyClick(filter, Qt::Key_End);
    checkChart({"7", "9", "11", "12", "3"});
    QVERIFY(counts->text().contains("0 sent"));
    QVERIFY(counts->text().contains("5 received"));
    QTest::keyClick(revision, Qt::Key_Home);
    QCOMPARE(streams->count(), 0);
    QCOMPARE(rows->rowCount(), 0);
    QVERIFY(text->toPlainText().isEmpty());
    QVERIFY(message->text().contains("No approved events"));
    jump("1");
    QVERIFY(message->text().contains("entry.invalid"));
    QVERIFY(text->toPlainText().isEmpty());
    QTest::keyClick(revision, Qt::Key_End);
    QCOMPARE(rows->rowCount(), 8);
    QTest::keyClick(table, Qt::Key_Escape);
    QTRY_VERIFY(!dialog);
    QTRY_VERIFY(history(w)->hasFocus());
    QCOMPARE(state(w), before);
    open();
    dialog = w.findChild<QDialog*>("eventTimeline");
    QVERIFY(dialog);
    QVERIFY(w.createProject(other));
    QTRY_VERIFY(!dialog);
    focus(w);
    open();
    QVERIFY(w.statusBar()->currentMessage().contains("no saved event transcripts"));
}

void ProjectTest::pinnedProfiles() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.filePath("pinned.db");
    const auto source = texts("a\na\nb", "b\na");
    mapp::ResultSelection original{mapp::SavedProfile::distinct_v1, false, true};
    {
        mapp::Project file(QFile(path).filesystemFileName());
        mapp::ComparisonNote note{file.save(source).value(),
                                  1,
                                  2,
                                  original,
                                  "Version one",
                                  "Reviewer",
                                  "",
                                  "Known result"};
        QCOMPARE(file.save_note(note), 1);
        note.name = "Future version";
        note.note = "Keep this annotation";
        QCOMPARE(file.save_note(note), 2);
    }
    sqlite3* db = nullptr;
    QCOMPARE(sqlite3_open(path.toUtf8().constData(), &db), SQLITE_OK);
    const auto rc = sqlite3_exec(db, "UPDATE comparison_note SET profile=4294967298 WHERE result=2",
                                 nullptr, nullptr, nullptr);
    QCOMPARE(sqlite3_close(db), SQLITE_OK);
    QCOMPARE(rc, SQLITE_OK);

    // Neither a saved value profile nor an unknown version should try the default line matcher.
    int calls = 0;
    Comparison preview(nullptr, [&](const auto& a, const auto& b) {
        ++calls;
        return mapp::compare_lines(a, b);
    });
    QVERIFY(preview.preview(source.rows[0], source.rows[1], original));
    QCOMPARE(preview.selection().value(), original);
    QVERIFY(preview.findChild<QLabel*>("summary")->text().startsWith("Agree"));
    original.profile = static_cast<mapp::SavedProfile>(4294967298LL);
    QVERIFY(!preview.preview(source.rows[0], source.rows[1], original));
    QVERIFY(!preview.selection());
    QCOMPARE(calls, 0);

    Preferences prefs(root.filePath("preferences.json"));
    Workspace w(prefs);
    QVERIFY(w.openProject(path));
    focus(w);
    QTest::keyClick(history(w), Qt::Key_B, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    auto* book = QApplication::activeModalWidget();
    auto* result = book->findChild<Comparison*>("savedComparison");
    auto* title = book->findChild<QLabel*>("snapshotReference");
    auto* list = book->findChild<QListWidget*>("snapshots");
    QVERIFY(title->text().contains("Unsupported profile version"));
    QVERIFY(title->text().contains("4294967298"));
    QVERIFY(book->findChild<QPlainTextEdit*>("savedNote")
                ->toPlainText()
                .contains("Keep this annotation"));
    QVERIFY(!result->isVisible());
    list->setCurrentRow(1);
    QVERIFY(result->isVisible());
    QVERIFY(result->findChild<QLabel*>("summary")->text().startsWith("Agree"));
    list->setCurrentRow(0);
    QVERIFY(!result->isVisible());
    QVERIFY(!result->selection());
    book->close();
}

void ProjectTest::historyFilter() {
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.filePath("filter.db");
    Snapshot saved;
    using mapp::har::BodyState;
    auto add = [&](size_t ordinal, int status, double ms, BodyState body = BodyState::unavailable) {
        saved.rows.push_back(
            {ordinal, "GET", "delivery", status, ms, mapp::har::MediaType::text_plain, body, {}});
    };
    add(1, 200, 10);
    saved.skipped = {{2, mapp::har::Reason::excluded}};
    add(3, 404, 20);
    add(4, 500, 15);
    add(5, 200, 15, BodyState::present); // Empty text has a known size of zero.
    add(6, 200, 20.5);
    add(7, 299, 9.5);
    add(8, 401, 15);
    mapp::Revision revision;
    {
        mapp::Project file(QFile(path).filesystemFileName());
        revision = file.save(saved).value();
    }

    Preferences prefs(root.filePath("preferences.json"));
    Workspace w(prefs);
    QVERIFY(w.openProject(path));
    focus(w);
    auto key = [](Qt::Key code, Qt::KeyboardModifiers mods = Qt::NoModifier) {
        QVERIFY(QApplication::focusWidget());
        QTest::keyClick(QApplication::focusWidget(), code, mods);
        QCoreApplication::processEvents();
    };
    auto open = [&] {
        key(Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(QApplication::activeModalWidget());
        QCOMPARE(QApplication::activeModalWidget()->objectName(), "historyFilter");
    };
    // Locate the intended control, then prove it is reachable without a mouse or setFocus().
    auto reach = [&](QString name, int which = 0) {
        auto* dialog = QApplication::activeModalWidget();
        QVERIFY(dialog);
        const auto controls = dialog->findChildren<QWidget*>();
        for (auto* control : controls) {
            auto* button = qobject_cast<QPushButton*>(control);
            if (control->accessibleName() != name && (!button || button->text() != name))
                continue;
            if (which-- != 0)
                continue;
            for (int i = 0; i < controls.size() && !control->hasFocus(); ++i)
                key(Qt::Key_Tab);
            QVERIFY2(control->hasFocus(), qPrintable(name));
            return;
        }
        QFAIL(qPrintable(name));
    };
    auto fill = [&](QString name, int row, QString value) {
        reach(name, row);
        auto* edit = qobject_cast<QLineEdit*>(QApplication::focusWidget());
        QVERIFY(edit);
        key(Qt::Key_A, Qt::ControlModifier);
        QTest::keyClicks(edit, value);
    };
    auto apply = [&](std::initializer_list<size_t> expected) {
        key(Qt::Key_Return, Qt::ControlModifier);
        QTRY_VERIFY(w.isActiveWindow());
        QCOMPARE(model(w).rowCount(), int(expected.size()));
        int i = 0;
        for (size_t id : expected)
            QVERIFY(model(w).at(i++) == (Identity{revision, id}));
    };

    open();
    reach("Conditions in this group");
    key(Qt::Key_Down);
    fill("Minimum", 0, "200");
    fill("Maximum", 0, "299");
    reach("Add condition");
    key(Qt::Key_Space);
    fill("Minimum", 1, "400");
    fill("Maximum", 1, "499");
    reach("Add group");
    key(Qt::Key_Space);
    reach("Field", 2);
    key(Qt::Key_Down);
    fill("Minimum", 2, "10");
    fill("Maximum", 2, "20");
    reach("Add condition", 1);
    key(Qt::Key_Space);
    reach("Field", 3);
    key(Qt::Key_End);
    reach("Unavailable values", 3);
    key(Qt::Key_End);
    if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty()) {
        QTest::qWait(60);
        QVERIFY(QApplication::activeModalWidget());
        QVERIFY(QApplication::activeModalWidget()->grab().save(folder + "/history-filter.png"));
    }
    apply({1, 3, 8});
    open();
    reach("Enable condition", 1);
    key(Qt::Key_Space);
    apply({1});
    open();
    reach("Enable condition", 1);
    key(Qt::Key_Space);
    reach("Range", 2);
    key(Qt::Key_Down);
    apply({6, 7});
    open();
    reach("Groups");
    key(Qt::Key_Down);
    reach("Enable condition");
    key(Qt::Key_Space);
    apply({3, 6, 7, 8});
    open();
    reach("Enable condition", 1);
    key(Qt::Key_Space);
    apply({6, 7});
    open();
    fill("Minimum", 2, "21"); // Inverted duration bounds must leave the dialog open.
    key(Qt::Key_Return, Qt::ControlModifier);
    QVERIFY(QApplication::activeModalWidget());
    key(Qt::Key_Escape);
    QTRY_VERIFY(w.isActiveWindow());
    QCOMPARE(model(w).rowCount(), 2);
    QCOMPARE(model(w).at(0)->ordinal, 6u);
    QCOMPARE(model(w).at(1)->ordinal, 7u);
    w.closeProject();
    mapp::Project reopened(QFile(path).filesystemFileName(), mapp::Project::Open::existing);
    QCOMPARE(reopened.latest().value(), revision);
    QVERIFY(reopened.load(revision).rows == saved.rows);
}

void ProjectTest::exportPreview() {
    using namespace mapp::evidence;
    const auto left = QByteArray("standard\r\nstandard\nexpress\t\\") + QByteArray("\0", 1) +
                      QByteArray::fromHex("e2808b");
    const auto right = QByteArray("standard\nexpress");
    const auto file = QStringLiteral("delivery.mappbundle");
    if (qEnvironmentVariableIsSet("MAPP_CHECK_RECIPIENT")) {
        // This fresh process sees just the exported file in its working directory.
        QCOMPARE(QDir().entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
                 QStringList{file});
        const auto data = contents(file);
        auto inspected = validate_frame(data.toStdString());
        auto* frame = std::get_if<ValidatedFrame>(&inspected);
        QVERIFY(frame);
        QCOMPARE(frame->bundle().members.size(), 5u);
        QVERIFY(frame->member("left.txt") == left.toStdString());
        QVERIFY(frame->member("right.txt") == right.toStdString());
        QVERIFY(frame->member("commentary.txt") == "Check the delivery options.");
        for (const auto& member : frame->bundle().members)
            QVERIFY(content_digest(*frame->member(member.name)) == member.sha256);
        return;
    }

    applyTheme();
    QTemporaryDir root, recipient;
    QVERIFY(root.isValid() && recipient.isValid());
    const auto settings = root.filePath("preferences.json");
    Preferences prefs(settings);
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    const auto path = root.filePath("delivery.db");
    const auto target = recipient.filePath(file);
    {
        mapp::Project db(QFile(path).filesystemFileName());
        auto source = texts(left.toStdString(), right.toStdString());
        source.rows.front().evidence = mapp::har::PreservedBytes{"private octets"};
        const auto revision = db.save(source).value();
        QVERIFY(
            db.save_note({revision, 1, 2, {}, "Private name", "Author", "local", "First draft"}));
        QVERIFY(db.save_note({revision, 2, 1, {}, "Reversed", "Reviewer", "", "Wrong order"}));
    }
    Workspace w(prefs);
    QVERIFY(w.openProject(path));
    focus(w);
    auto open = [&] {
        QTest::keyClick(history(w), Qt::Key_E, Qt::ControlModifier);
        QTRY_VERIFY(QApplication::activeModalWidget());
        QCOMPARE(QApplication::activeModalWidget()->objectName(), "exportPreview");
    };
    QTest::keyClick(history(w), Qt::Key_A, Qt::AltModifier);
    QTest::keyClick(history(w), Qt::Key_Down);
    QTest::keyClick(history(w), Qt::Key_B, Qt::AltModifier);
    open();
    auto* dialog = QApplication::activeModalWidget();
    auto* mode = dialog->findChild<QComboBox*>("exportMode");
    auto* a = dialog->findChild<QCheckBox*>("exportA");
    auto* b = dialog->findChild<QCheckBox*>("exportB");
    auto* annotation = dialog->findChild<QComboBox*>("exportAnnotation");
    auto* note = dialog->findChild<QPlainTextEdit*>("exportCommentary");
    auto* destination = dialog->findChild<QLineEdit*>("exportPath");
    auto* prepare = dialog->findChild<QPushButton*>("previewExport");
    auto* approve = dialog->findChild<QCheckBox*>("approveExport");
    auto* save = dialog->findChild<QPushButton*>("saveExport");
    auto* explanation = dialog->findChild<QLabel*>("exportExplanation");
    auto* inventory = dialog->findChild<QTreeWidget*>();
    auto* content = dialog->findChild<QPlainTextEdit*>("recipientContents");
    auto* exact = dialog->findChild<QCheckBox*>("escapedBytes");
    QVERIFY(mode && a && b && annotation && note && destination && prepare && approve && save &&
            explanation && inventory && content && exact);
    QVERIFY(!a->isChecked() && !b->isChecked() && !approve->isEnabled() && !save->isEnabled());
    QCOMPARE(annotation->count(), 3);
    QCOMPARE(annotation->currentIndex(), 0);
    destination->setText(target);
    QTest::keyClick(destination, Qt::Key_Return);
    QVERIFY(explanation->text().contains("Both approved sequences are missing"));
    QVERIFY(!approve->isEnabled());
    a->click();
    b->click();
    prepare->click();
    QCOMPARE(inventory->topLevelItemCount(), 5);
    QVERIFY(!content->toPlainText().contains("commentary.txt"));
    annotation->setCurrentIndex(1);
    prepare->click();
    QVERIFY(!approve->isEnabled());
    annotation->setCurrentIndex(2);
    QCOMPARE(note->toPlainText(), "First draft");
    prepare->click();
    approve->click();
    QVERIFY(save->isEnabled());
    note->setPlainText("Check the delivery options.");
    QVERIFY(!approve->isEnabled() && !approve->isChecked() && !save->isEnabled());
    QCOMPARE(inventory->topLevelItemCount(), 0);
    QVERIFY(content->toPlainText().isEmpty() && !QFile::exists(target));

    // Publication independently rechecks even a missed edit notification.
    prepare->click();
    approve->click();
    {
        const QSignalBlocker noEvents(note);
        note->setPlainText("Changed without a signal");
    }
    save->click();
    QVERIFY(!QFile::exists(target) && !approve->isChecked() && !save->isEnabled());
    note->setPlainText("Check the delivery options.");

    auto blocked = [&](const QString& name) {
        destination->setText(name);
        prepare->click();
        approve->click();
        save->click();
        QVERIFY(dialog->isVisible());
        QVERIFY(explanation->text().contains("Cannot save"));
        QVERIFY(!save->isEnabled());
    };
    const auto occupied = root.filePath(file);
    writeFile(occupied, "original");
    blocked(occupied);
    QCOMPARE(contents(occupied), "original");
    QVERIFY(QDir().mkpath(settings + ".reviews"));
    const auto reserved = settings + ".reviews/" + file;
    blocked(reserved);
    QVERIFY(!QFile::exists(reserved));
    QVERIFY(QDir().mkpath(settings + ".receipts"));
    blocked(settings + ".receipts/" + file);
    blocked(path);
    QVERIFY(!QFile::exists(prefs.receiptPath(model(w).revision().project)));

    destination->setText(QDir::root().filePath("Exports/" + file));
    prepare->click();
    QCOMPARE(inventory->topLevelItemCount(), 6);
    inventory->setCurrentItem(inventory->topLevelItem(4));
    exact->click();
    if (const auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty()) {
        QTest::qWait(60);
        QVERIFY(dialog->grab().save(folder + "/export-preview.png"));
    }
    exact->click();
    approve->click();
    destination->setText(target);
    QVERIFY(!save->isEnabled() && !approve->isEnabled());
    prepare->click();
    QVERIFY(dialog->findChild<QLabel*>("recipientTitle")->text().contains(file));
    QVERIFY(exact->isChecked());
    QVERIFY(content->toPlainText().startsWith("mapp-frame\\x201\\n\nentries\\x205\\n\n"));
    inventory->setCurrentItem(inventory->topLevelItem(2));
    QCOMPARE(content->toPlainText(),
             "standard\\r\\n\nstandard\\n\nexpress\\t\\\\\\x00\\xe2\\x80\\x8b");
    exact->click();
    const QStringList names{"Frame inventory", "manifest.txt", "left.txt",
                            "right.txt",       "result.txt",   "commentary.txt"};
    QList<QByteArray> preview;
    QByteArray full;
    for (int i = 0; i < names.size(); ++i) {
        auto* item = inventory->topLevelItem(i);
        inventory->setCurrentItem(item);
        QCOMPARE(item->text(0), names[i]);
        QCOMPARE(item->text(1).toLongLong(), full.size());
        const auto data = item->data(0, Qt::UserRole).toByteArray();
        QCOMPARE(item->text(2).toLongLong(), data.size());
        if (i)
            QCOMPARE(dialog->findChild<QLabel*>("partDigest")->text(),
                     "SHA-256  " +
                         QString::fromStdString(content_digest(data.toStdString()).value()));
        if (i != 2) // The text view normalizes the CRLF tested in escaped mode.
            QCOMPARE(content->toPlainText().toUtf8(), data);
        preview.append(data);
        full += data;
    }
    QVERIFY(!full.contains("First draft") && !full.contains("Private name") &&
            !full.contains("Author") && !full.contains("Local comparison") &&
            !full.contains("delivery.db") && !full.contains("private octets") &&
            !full.contains("Wrong order"));
    QVERIFY(!QFile::exists(target));
    QTest::keyClick(approve, Qt::Key_Space);
    QTest::keyClick(save, Qt::Key_Space);
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QCOMPARE(contents(target), full);
    auto inspected = validate_frame(contents(target).toStdString());
    auto* frame = std::get_if<ValidatedFrame>(&inspected);
    QVERIFY(frame);
    QCOMPARE(frame->bundle().members.size(), names.size() - 1);
    int index = 1;
    for (const auto& member : frame->bundle().members) {
        QCOMPARE(QString::fromStdString(member.name), names[index]);
        QCOMPARE(QByteArray::fromStdString(std::string(*frame->member(member.name))),
                 preview[index]);
        ++index;
    }
    QProcess reader;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert("MAPP_CHECK_RECIPIENT", "1");
    reader.setProcessEnvironment(environment);
    reader.setWorkingDirectory(recipient.path());
    reader.start(QCoreApplication::applicationFilePath(), {"exportPreview"});
    QVERIFY(reader.waitForFinished());
    QCOMPARE(reader.exitStatus(), QProcess::NormalExit);
    QVERIFY2(reader.exitCode() == 0, reader.readAllStandardOutput().constData());

    focus(w);
    open();
    dialog = QApplication::activeModalWidget();
    dialog->findChild<QComboBox*>("exportAnnotation")->setCurrentIndex(2);
    QCOMPARE(dialog->findChild<QPlainTextEdit*>("exportCommentary")->toPlainText(), "First draft");
    dialog->findChild<QComboBox*>("exportAnnotation")->setCurrentIndex(0);
    dialog->findChild<QCheckBox*>("exportA")->click();
    const auto summaryPath = root.filePath("summary.txt");
    dialog->findChild<QLineEdit*>("exportPath")->setText(summaryPath);
    prepare = dialog->findChild<QPushButton*>("previewExport");
    prepare->click();
    QVERIFY(!dialog->findChild<QCheckBox*>("approveExport")->isEnabled());
    mode = dialog->findChild<QComboBox*>("exportMode");
    mode->setCurrentIndex(1);
    prepare->click();
    QVERIFY(dialog->findChild<QLabel*>("exportExplanation")->text().contains("conclusion changed"));
    dialog->findChild<QCheckBox*>("escapedBytes")->click();
    const auto summary =
        dialog->findChild<QPlainTextEdit*>("recipientContents")->toPlainText().toUtf8();
    QVERIFY(summary.contains("conclusion unknown"));
    QVERIFY(!summary.contains("standard") && !summary.contains("Local comparison") &&
            !summary.contains("First draft"));
    dialog->findChild<QCheckBox*>("approveExport")->click();
    dialog->findChild<QPushButton*>("saveExport")->click();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QCOMPARE(contents(summaryPath), summary);
    focus(w);
    open();
    w.showSource(texts("new", "source"), {"other", 2}, "Replacement");
    QTRY_VERIFY(!QApplication::activeModalWidget());
}

void ProjectTest::exportReceipts() {
    applyTheme();
    QTemporaryDir root, recipient;
    QVERIFY(root.isValid() && recipient.isValid());
    const auto path = root.filePath("local.db");
    const auto bundle = recipient.filePath("private-delivery.mappbundle");
    const auto summary = recipient.filePath("private-summary.txt");
    Preferences prefs(root.filePath("preferences.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    {
        mapp::Project db(QFile(path).filesystemFileName());
        QVERIFY(db.save(texts("first private value", "second private value")));
    }
    Workspace w(prefs);
    QAction* show = nullptr;
    for (auto* item : w.findChildren<QAction*>())
        if (item->text() == "Export receipts…")
            show = item;
    QVERIFY(show && !show->isEnabled());
    QVERIFY(w.openProject(path));
    const auto id = model(w).revision().project;
    const auto local = prefs.receiptPath(id);
    QVERIFY(prefs.isStoragePath(local));
    focus(w);
    QTest::keyClick(history(w), Qt::Key_A, Qt::AltModifier);
    QTest::keyClick(history(w), Qt::Key_Down);
    QTest::keyClick(history(w), Qt::Key_B, Qt::AltModifier);
    auto publish = [&](QString target, bool blocked = false) {
        focus(w);
        QTest::keyClick(history(w), Qt::Key_E, Qt::ControlModifier);
        QTRY_VERIFY(QApplication::activeModalWidget());
        auto* dialog = QApplication::activeModalWidget();
        QCOMPARE(dialog->objectName(), "exportPreview");
        dialog->findChild<QComboBox*>("exportMode")
            ->setCurrentIndex(target.endsWith(".txt") ? 1 : 0);
        dialog->findChild<QCheckBox*>("exportA")->click();
        dialog->findChild<QCheckBox*>("exportB")->click();
        dialog->findChild<QLineEdit*>("exportPath")->setText(target);
        dialog->findChild<QPushButton*>("previewExport")->click();
        dialog->findChild<QCheckBox*>("approveExport")->click();
        dialog->findChild<QPushButton*>("saveExport")->click();
        if (blocked) {
            QVERIFY(dialog->isVisible());
            QVERIFY(dialog->findChild<QLabel*>("exportExplanation")
                        ->text()
                        .startsWith("No file saved"));
            QVERIFY(!QFile::exists(target));
            QTest::keyClick(dialog, Qt::Key_Escape);
        }
        QTRY_VERIFY(!QApplication::activeModalWidget());
    };
    publish(bundle);
    const auto exported = contents(bundle);
    QVERIFY(exported.contains("first private value"));
    const auto first = contents(local);
    QVERIFY(!first.isEmpty());
    const auto source = QJsonDocument::fromJson(first).object();
    const auto row = source["receipts"].toArray().first().toArray();
    QCOMPARE(row.size(), 5);
    auto invalid = row;
    invalid[1] = "Access ended"; // The log cannot supply external status claims.
    auto altered = source;
    altered["receipts"] = QJsonArray{invalid};
    writeFile(local, QJsonDocument(altered).toJson(QJsonDocument::Compact));
    QVERIFY(!ExportReceipts(prefs, id).available());
    QJsonArray full;
    for (int i = 0; i < 4096; ++i)
        full.append(row);
    altered["receipts"] = full;
    const auto atCapacity = QJsonDocument(altered).toJson(QJsonDocument::Compact);
    writeFile(local, atCapacity);
    QVERIFY(ExportReceipts(prefs, id).available());
    publish(recipient.filePath("over-limit.txt"), true);
    QCOMPARE(contents(local), atCapacity);
    writeFile(local, first);
    publish(summary);
    const auto summaryText = contents(summary);
    QVERIFY(!summaryText.isEmpty());
    const auto both = contents(local);
    QVERIFY(!both.contains("private") && !both.contains(recipient.path().toUtf8()));
    QVERIFY(!exported.contains(QByteArray::fromStdString(id)));
    QLockFile lock(local + ".lock");
    QVERIFY(lock.tryLock());
    const auto late = recipient.filePath("late.txt");
    publish(late);
    QCOMPARE(contents(late), summaryText);
    QVERIFY(w.statusBar()->currentMessage().contains("File saved, but"));
    QCOMPARE(contents(local), both);
    lock.unlock();
    writeFile(local, "{}");
    publish(recipient.filePath("blocked.txt"), true);
    QCOMPARE(contents(local), "{}");
    writeFile(local, both);

    QPointer<QWidget> dialog;
    QTreeWidget* list = nullptr;
    QPushButton* remove = nullptr;
    QCheckBox* confirm = nullptr;
    auto open = [&](int count) {
        focus(w);
        show->trigger();
        QTRY_VERIFY(QApplication::activeModalWidget());
        dialog = QApplication::activeModalWidget();
        QCOMPARE(dialog->objectName(), "exportReceipts");
        list = dialog->findChild<QTreeWidget*>();
        remove = dialog->findChild<QPushButton*>("removeReceipt");
        confirm = dialog->findChild<QCheckBox*>("confirmReceipt");
        QVERIFY(list && remove && confirm && !remove->isEnabled());
        QCOMPARE(list->topLevelItemCount(), count);
    };
    open(2);
    QCOMPARE(list->currentItem()->text(1), "Summary");
    QTest::keyClick(confirm, Qt::Key_Space);
    QVERIFY(remove->isEnabled());
    QVERIFY(w.createProject(root.filePath("other.db")));
    QTRY_VERIFY(!dialog);
    const auto other = prefs.receiptPath(model(w).revision().project);
    writeFile(other, both); // Copied receipts with a different owner must not be shown.
    open(0);
    QVERIFY(dialog->findChild<QLabel*>("receiptState")->text().contains("Cannot read"));
    QVERIFY(w.openProject(path));
    QTRY_VERIFY(!dialog);
    open(2);
    QTest::keyClick(confirm, Qt::Key_Space);
    QTest::keyClick(list, Qt::Key_Down);
    QVERIFY(!confirm->isChecked() && !remove->isEnabled());
    QCOMPARE(list->currentItem()->text(1), "Bundle");
    QCOMPARE(list->currentItem()->text(2), "r1");
    QCOMPARE(list->currentItem()->text(3), QString::number(exported.size()));
    const auto sha = QCryptographicHash::hash(exported, QCryptographicHash::Sha256).toHex();
    QVERIFY(dialog->findChild<QLabel*>("receiptDigest")->text().endsWith(QString::fromLatin1(sha)));
    QStringList labels;
    for (auto* label : dialog->findChildren<QLabel*>())
        if (label->isVisible())
            labels.append(label->text());
    for (const auto* fact :
         {"Exported", "Access ended", "Disposal reported", "Whereabouts unknown"})
        QVERIFY(labels.contains(fact));
    QVERIFY(labels.join(' ').contains("Unknown. MAPP collects no recipient reports."));
    QVERIFY(confirm->text().contains("External copies may remain"));
    if (const auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty()) {
        list->setFocus();
        QTest::qWait(60);
        QVERIFY(dialog->grab().save(folder + "/export-receipts.png"));
    }
    QTest::keyClick(confirm, Qt::Key_Space);
    writeFile(local, first); // Stale confirmations cannot erase a different row.
    QTest::keyClick(remove, Qt::Key_Space);
    QCOMPARE(contents(local), first);
    QVERIFY(!remove->isEnabled());
    QTest::keyClick(dialog, Qt::Key_Escape);
    QTRY_VERIFY(!dialog);
    writeFile(local, both);
    open(2);
    for (int i = 1; i >= 0; --i) {
        QTest::keyClick(confirm, Qt::Key_Space);
        QTest::keyClick(remove, Qt::Key_Space);
        QCOMPARE(list->topLevelItemCount(), i);
        QVERIFY(!remove->isEnabled());
        if (i)
            QCOMPARE(contents(local), first);
    }
    QVERIFY(dialog->findChild<QLabel*>("receiptState")->text().contains("may still exist"));
    QVERIFY(!QFile::exists(local));
    QCOMPARE(contents(other), both);
    QCOMPARE(contents(bundle), exported);
    QCOMPARE(contents(summary), summaryText);
    QTest::keyClick(dialog, Qt::Key_Escape);
    QTRY_VERIFY(!dialog);
    open(0);
    QVERIFY(!confirm->isEnabled());
}

void ProjectTest::diagnostics() {
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto source = root.filePath(QString::fromLatin1(bytes(Id::source_a)) + ".har");
    const auto target = root.filePath("report.txt");
    const auto existing = root.filePath("original.txt");
    const auto settings = root.filePath("preferences.json");
    writeFile(existing, bytes(Id::withheld_a));
    Preferences prefs(settings);
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    Workspace w(prefs, [](const QString& path, std::stop_token) -> std::optional<Snapshot> {
        throw std::runtime_error(path.toStdString() + " " + bytes(Id::invalid_a).toStdString());
    });
    focus(w);
    auto sample = texts(bytes(Id::approved_a).toStdString(), "After");
    using Reason = mapp::har::Reason;
    sample.skipped = {{3, Reason::invalid}, {4, Reason::oversize}, {5, Reason::excluded}};
    sample.evicted = 1;
    w.showSource(std::move(sample), {bytes(Id::note_a).toStdString(), 1}, source);
    w.findChild<QLineEdit*>("filter")->setText("After");
    QCOMPARE(model(w).rowCount(), 1);
    w.openLarge(source);
    QTRY_VERIFY(w.statusBar()->currentMessage().contains("original Large"));
    w.statusBar()->showMessage(source + QString::fromLatin1(bytes(Id::comment_a)));

    auto open = [&] {
        for (auto* action : w.findChildren<QAction*>())
            if (action->text() == "Review diagnostics…")
                action->trigger();
        QTRY_VERIFY(QApplication::activeModalWidget());
        QCOMPARE(QApplication::activeModalWidget()->objectName(), "diagnostics");
    };
    open();
    auto* dialog = QApplication::activeModalWidget();
    auto* preview = dialog->findChild<QPlainTextEdit*>("diagnosticPreview");
    QVERIFY(preview->isReadOnly());
    QVERIFY(dialog->findChild<QLabel*>("diagnosticOmissions")->isVisible());
    const auto report = preview->toPlainText().toUtf8();
    QVERIFY(report.startsWith("MAPP diagnostics v1\napp_version    "));
    QVERIFY(report.contains("\nqt_version     "));
    QVERIFY(
        report.contains("\nproject_schema " + QByteArray::number(mapp::Project::schema_version)));
    QVERIFY(
        report.endsWith("\n\ntotal          6\ninvalid        1\noversize       1\n"
                        "excluded       1\nadmitted       3\nevicted        1\nretained       2\n"
                        "\nimport_failure large_read_failed\n"));
    QVERIFY(!report.contains(root.path().toUtf8()));
    for (auto marker : markers)
        QVERIFY(!report.contains(QByteArray::fromStdString(std::string(marker.bytes))));
    QVERIFY(!report.contains('/') && !report.contains('\\'));
    QVERIFY(!QFile::exists(target));
    if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty())
        QVERIFY(dialog->grab().save(folder + "/diagnostics.png"));
    dialog->findChild<QLineEdit*>("diagnosticPath")->setText(target);
    QTest::keyClick(dialog, Qt::Key_Escape);
    QVERIFY(!QFile::exists(target));

    open();
    dialog = QApplication::activeModalWidget();
    auto* path = dialog->findChild<QLineEdit*>("diagnosticPath");
    QVERIFY(path->text().isEmpty());
    auto* save = dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save);
    QVERIFY(!save->isEnabled());
    auto reject = [&](const QString& destination) {
        path->setText(destination);
        save->click();
        QVERIFY(dialog->isVisible());
        QVERIFY(dialog->findChild<QLabel*>("diagnosticError")->isVisible());
    };
    reject(existing);
    QCOMPARE(contents(existing), bytes(Id::withheld_a));
    const auto managed = settings + ".retention";
    QVERIFY(QDir().mkpath(managed));
    reject(managed + "/report.txt");
    QVERIFY(!QFile::exists(managed + "/report.txt"));
    const auto searches = settings + ".searches";
    QVERIFY(QDir().mkpath(searches));
    reject(searches + "/report.txt");
    QVERIFY(!QFile::exists(searches + "/report.txt"));
#ifndef Q_OS_WIN
    const auto alias = root.filePath("alias");
    QVERIFY(QFile::link(managed, alias));
    reject(alias + "/alias.txt");
    QVERIFY(!QFile::exists(managed + "/alias.txt"));
    const auto link = root.filePath("link.txt");
    QVERIFY(QFile::link(target, link));
    reject(link);
    QVERIFY(QFileInfo(link).isSymLink());
#endif
    reject(root.filePath("missing/report.txt"));
    QVERIFY(!QFile::exists(target));
    path->setText(target);
    QCOMPARE(dialog->findChild<QPlainTextEdit*>("diagnosticPreview")->toPlainText().toUtf8(),
             report);
    QTest::keyClick(save, Qt::Key_Space);
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QCOMPARE(contents(target), report);
    QVERIFY(QDir(root.path()).entryList({".mapp-*"}, QDir::Hidden | QDir::Files).isEmpty());

    open();
    dialog = QApplication::activeModalWidget();
    const auto stale = root.filePath("stale.txt");
    dialog->findChild<QLineEdit*>("diagnosticPath")->setText(stale);
    w.showSource(texts("a", "b"), {"other", 2}, "Other");
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QVERIFY(!QFile::exists(stale));
    open();
    dialog = QApplication::activeModalWidget();
    QVERIFY(dialog->findChild<QPlainTextEdit*>("diagnosticPreview")
                ->toPlainText()
                .endsWith("import_failure none\n"));
    dialog->close();
}

void ProjectTest::revisionBackup() {
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto source = root.filePath("current.db");
    const auto saved = root.filePath("delivery.mapp-backup");
    const auto restored = root.filePath("restored.db");
    using mapp::Project;
    mapp::Revision selected;
    Snapshot expected;
    std::vector<mapp::ComparisonNote> notes;
    {
        Project file(QFile(source).filesystemFileName());
        const auto first = file.save(texts("other-revision", "initial")).value();
        QCOMPARE(file.save_note({first, 1, 2, {}, "First", "Reader", "", "earlier-note"}), 1);
        auto data = texts("first\nsecond", "second\nfirst");
        data.rows[1].ordinal = 3;
        data.rows[0].evidence = mapp::har::PreservedBytes{std::string("abc\0d", 5)};
        data.rows[0].request_fields = {{1, "X-Label", mapp::har::FieldState::present, "a"}};
        data.skipped.push_back({2, mapp::har::Reason::excluded});
        data.evicted = 4;
        selected = file.save(data).value();
        expected = file.load(selected);
        mapp::ComparisonNote note{
            selected,   3,        1,    {mapp::SavedProfile::distinct_v1, false, true},
            "Delivery", "Reader", "v2", "Keep this result",
            true};
        QCOMPARE(file.save_note(note), 2);
        note.selection = {mapp::SavedProfile::lines_v1, true, false, 1, 2};
        note.note = "Revised annotation";
        QCOMPARE(file.save_note(note), 3);
        notes = {file.note(3), file.note(2)};
        QVERIFY(file.save(texts("newer-revision", "last")));
    }

    Preferences prefs(root.filePath("preferences.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    Workspace writer(prefs);
    QVERIFY(writer.openProject(source));
    const auto writerState = state(writer);
    Workspace w(prefs);
    focus(w);
    QTimer::singleShot(30, &w, [] {
        auto* prompt = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        QVERIFY(prompt);
        for (auto* button : prompt->buttons())
            if (button->text() == "Open read-only") {
                button->click();
                return;
            }
        prompt->reject();
    });
    QVERIFY(w.openProject(source));
    QVERIFY(w.windowTitle().contains("Read-only"));
    w.findChild<QLineEdit*>("filter")->setText("Before");
    const auto before = state(w);
    auto open = [&](const QString& name) {
        for (auto* action : w.findChildren<QAction*>())
            if (action->text() == name)
                action->trigger();
        QTRY_VERIFY(QApplication::activeModalWidget());
        QCOMPARE(QApplication::activeModalWidget()->objectName(), "revisionBackup");
    };
    open("Back up revision…");
    auto* dialog = QApplication::activeModalWidget();
    auto* choices = dialog->findChild<QComboBox*>("backupRevision");
    QCOMPARE(choices->currentData().toLongLong(), 3);
    QTest::keyClick(choices, Qt::Key_Down);
    QCOMPARE(choices->currentData().toLongLong(), 2);
    auto* summary = dialog->findChild<QLabel*>("backupSummary");
    QVERIFY(summary->text().contains("2 rows"));
    QVERIFY(summary->text().contains("2 notes"));
    if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty())
        QVERIFY(dialog->grab().save(folder + "/revision-backup.png"));
    QTest::keyClick(choices, Qt::Key_Tab);
    auto* destination = dialog->findChild<QLineEdit*>("backupDestination");
    QTRY_VERIFY(destination->hasFocus());
    destination->setText(saved);
    auto* confirm = dialog->findChild<QPushButton*>("confirmBackup");
    QVERIFY(!confirm->isEnabled());
    auto* consent = dialog->findChild<QCheckBox*>("privateBackup");
    QTest::keyClick(destination, Qt::Key_Tab);
    QTRY_VERIFY(consent->hasFocus());
    QTest::keyClick(consent, Qt::Key_Space);
    QVERIFY(confirm->isEnabled());
    QTest::keyClick(confirm, Qt::Key_Space);
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QCOMPARE(state(w), before);
    const auto package = contents(saved);
    QVERIFY(package.startsWith("MAPP revision backup v1\n"));
    QVERIFY(!package.contains("other-revision") && !package.contains("earlier-note") &&
            !package.contains("newer-revision"));
    QVERIFY(!package.contains(QByteArray::fromStdString(selected.project)));
    QVERIFY(!validateBackup(source));

    open("Validate or restore backup…");
    dialog = QApplication::activeModalWidget();
    const auto damaged = root.filePath("damaged.mapp-backup");
    auto bad = package;
    bad[bad.size() / 2] ^= 1;
    writeFile(damaged, bad);
    auto* path = dialog->findChild<QLineEdit*>("backupSource");
    auto* target = dialog->findChild<QLineEdit*>("backupDestination");
    auto* validate = dialog->findChild<QPushButton*>("validateBackup");
    consent = dialog->findChild<QCheckBox*>("privateBackup");
    confirm = dialog->findChild<QPushButton*>("confirmBackup");
    target->setText(source);
    path->setText(damaged);
    validate->click();
    QVERIFY(!consent->isEnabled() && !confirm->isEnabled());
    path->setText(saved);
    QTest::keyClick(validate, Qt::Key_Space);
    consent->click();
    QVERIFY(confirm->isEnabled());
    path->clear();
    QVERIFY(!consent->isChecked() && !confirm->isEnabled());
    path->setText(saved);
    validate->click();
    consent->click();
    confirm->click();
    QVERIFY(dialog->findChild<QLabel*>("backupError")->isVisible());
    QCOMPARE(state(w), before);
    target->setText(restored);
    confirm->click();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QCOMPARE(state(w), before);
    {
        Project copy(QFile(restored).filesystemFileName(), Project::Open::existing);
        QVERIFY(copy.id() != selected.project);
        const mapp::Revision key{copy.id(), 2};
        QCOMPARE(copy.revisions(), std::vector<mapp::Revision>{key});
        const auto actual = copy.load(key);
        QCOMPARE(actual.rows, expected.rows);
        QCOMPARE(actual.skipped, expected.skipped);
        QCOMPARE(actual.evicted, expected.evicted);
        QCOMPARE(actual.policy, expected.policy);
        QCOMPARE(actual.route_ordinals, expected.route_ordinals);
        for (auto& note : notes)
            note.source = key;
        QCOMPARE(copy.notes(), notes);
    }
    Workspace other(prefs);
    QVERIFY(other.openProject(restored));
    QCOMPARE(model(other).revision().number, 2);
    QCOMPARE(model(other).rowCount(), 2);
    QCOMPARE(model(w).revision().project, selected.project);
    QCOMPARE(state(w), before);
    QCOMPARE(state(writer), writerState);
}

void ProjectTest::interruptedBackup() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    Preferences prefs(root.filePath("preferences.json"));
    const auto source = root.filePath("current.db");
    const auto previous = root.filePath("previous.mapp-backup");
    const auto next = root.filePath("next.mapp-backup");
    const auto copy = root.filePath("copy.db");
    using mapp::Project;
    Project file(QFile(source).filesystemFileName());
    const auto key = file.save(texts("first", "second")).value();
    Project reader(QFile(source).filesystemFileName(), Project::Open::read_only);
    const auto frozen = reader.backup(key);
    QVERIFY(file.save_note({key, 1, 2, {}, "Later", "Reader", "", ""}));
    QCOMPARE(frozen.results(), 0u);
    QVERIFY(saveBackup(frozen, prefs, previous));
    const auto bytes = contents(previous);
    const auto newer = reader.backup(key);
    QCOMPARE(newer.results(), 1u);
    QVERIFY(!saveBackup(newer, prefs, previous));
    static bool interrupted;
    interrupted = false;
    QVERIFY(!saveBackup(newer, prefs, next, [](QIODevice& stream, const QByteArray& chunk) {
        if (stream.pos() == 0)
            return stream.write(chunk);
        interrupted = true;
        return stream.write(chunk.constData(), chunk.size() - 1);
    }));
    QVERIFY(interrupted);
    QVERIFY(!QFileInfo::exists(next));
    QCOMPARE(contents(previous), bytes);
    const auto original = validateBackup(previous);
    QVERIFY(original);
    QCOMPARE(original->results(), 0u);
    QVERIFY(restoreBackup(*original, prefs, copy));
    Project recovered(QFile(copy).filesystemFileName(), Project::Open::existing);
    QCOMPARE(recovered.load(*recovered.latest()).rows, reader.load(key).rows);
    QVERIFY(recovered.notes().empty());
    QVERIFY(!restoreBackup(newer, prefs, copy));
    QVERIFY(!restoreBackup(newer, prefs, source));
    for (const auto& name :
         {"preferences.json.workspaces", "preferences.json.retention", "preferences.json.searches",
          "preferences.json.collections", "preferences.json.reviews", ".mapp-writer-42"}) {
        const auto directory = root.filePath(name);
        QVERIFY(QDir().mkpath(directory));
        QVERIFY(!restoreBackup(newer, prefs, directory + "/copy.db"));
        QVERIFY(!saveBackup(newer, prefs, directory + "/copy.mapp-backup"));
    }
    const auto conflict = root.filePath("missing.db");
    writeFile(conflict + "-journal", "recover");
    QVERIFY(!restoreBackup(newer, prefs, conflict));
    QVERIFY(!QFileInfo::exists(conflict));
    QCOMPARE(contents(conflict + "-journal"), "recover");
    writeFile(next, bytes.left(bytes.size() - 1));
    QVERIFY(!validateBackup(next));
    QVERIFY(!saveBackup(newer, prefs, next));
    QCOMPARE(contents(next), bytes.left(bytes.size() - 1));
}

void ProjectTest::movedStorage() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    Preferences prefs(root.filePath("preferences.json"));
    // Model a local sync mirror and a detachable backup folder, with no external service.
    const auto mirror = root.filePath("mirror");
    const auto renamed = root.filePath("renamed");
    const auto volume = root.filePath("backups");
    const auto detached = root.filePath("absent");
    QVERIFY(QDir().mkdir(mirror));
    QVERIFY(QDir().mkdir(volume));
    const auto original = mirror + "/project.db";
    const auto moved = renamed + "/project.db";
    const auto conflict = renamed + "/conflicted copy.db";
    const auto previous = volume + "/previous.mapp-backup";
    const auto target = volume + "/new.mapp-backup";
    mapp::Revision first;
    {
        mapp::Project file(QFile(original).filesystemFileName());
        first = file.save(texts("ice", "snow")).value();
        QVERIFY(saveBackup(file.backup(first), prefs, previous));
    }
    const auto backup = contents(previous);
    QVERIFY(!backup.isEmpty());
    Workspace w(prefs);
    QVERIFY(w.openProject(original));
    focus(w);
    QTest::keyClick(history(w), Qt::Key_Down);
    QCOMPARE(previewId(w), "snow");
    w.closeProject();
    QVERIFY(QDir().rename(mirror, renamed));
    QVERIFY(QFile::copy(moved, conflict));
    const auto copy = contents(conflict);
    // The local copy now trails the renamed project by one revision.
    {
        mapp::Project file(QFile(moved).filesystemFileName(), mapp::Project::Open::existing);
        QCOMPARE(file.save(texts("snow", "ice"))->number, first.number + 1);
    }
    QVERIFY(w.createProject(root.filePath("other.db")));
    const auto other = state(w);
    QVERIFY(!w.openProject(original));
    QCOMPARE(state(w), other);
    QVERIFY(!QFileInfo::exists(mirror));
    QVERIFY(w.openProject(moved));
    QCOMPARE(model(w).revision().project, first.project);
    QCOMPARE(model(w).revision().number, first.number + 1);
    auto* tabs = w.findChild<QTabBar*>("comparisonTabs");
    QVERIFY(tabs);
    QCOMPARE(tabs->count(), 2);
    tabs->setCurrentIndex(0);
    QCOMPARE(model(w).revision(), first);
    QCOMPARE(history(w)->currentIndex().row(), 1);
    QCOMPARE(previewId(w), "snow");
    tabs->setCurrentIndex(1);
    QCOMPARE(model(w).revision().number, first.number + 1);
    const auto active = state(w);
    QVERIFY(!w.openProject(conflict));
    QVERIFY(w.statusBar()->currentMessage().contains("already open"));
    QCOMPARE(state(w), active);

    for (auto* action : w.findChildren<QAction*>())
        if (action->text() == "Back up revision…")
            action->trigger();
    QTRY_VERIFY(QApplication::activeModalWidget());
    auto* dialog = QApplication::activeModalWidget();
    QCOMPARE(dialog->objectName(), "revisionBackup");
    dialog->findChild<QLineEdit*>("backupDestination")->setText(target);
    dialog->findChild<QCheckBox*>("privateBackup")->click();
    auto* save = dialog->findChild<QPushButton*>("confirmBackup");
    QVERIFY(save->isEnabled());
    QVERIFY(QDir().rename(volume, detached));
    save->click();
    QVERIFY(dialog->findChild<QLabel*>("backupError")->isVisible());
    QVERIFY(!validateBackup(previous));
    QVERIFY(!QFileInfo::exists(volume));
    QCOMPARE(state(w), active);
    QVERIFY(QDir().rename(detached, volume));
    QVERIFY(!QFileInfo::exists(target));
    save->click();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QCOMPARE(contents(previous), backup);
    const auto prior = validateBackup(previous);
    const auto retried = validateBackup(target);
    QVERIFY(prior && retried);
    QCOMPARE(prior->number(), first.number);
    QCOMPARE(retried->number(), first.number + 1);
    QCOMPARE(state(w), active);
    QCOMPARE(contents(conflict), copy);
}

void ProjectTest::storageRetention() {
    applyTheme();
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto child = qEnvironmentVariable("MAPP_STORAGE_REOPEN");
    const auto root = child.isEmpty() ? directory.path() : child;
    const auto source = root + "/private-original.har";
    const auto file = root + "/storage.db";
    const auto settings = root + "/preferences.json";
    const QByteArray row = R"({"time":1,"request":{"method":"GET"},"response":{"status":200}})";
    const QByteArray archive = R"({"log":{"version":"1.2","entries":[)" + row + ",{}," + row + "," +
                               row + "," + row + "]}}";
    if (child.isEmpty())
        writeFile(source, archive);
    QCOMPARE(contents(source), archive);
    std::istringstream input(archive.toStdString());
    auto data = mapp::har::import_archive(
        input, [](size_t) { return mapp::har::Approval{"GET", "delivery"}; });
    const auto snapshot = std::get<Snapshot>(data);
    QCOMPARE(snapshot.rows.size(), 4u);
    if (child.isEmpty()) {
        mapp::Project project(QFile(file).filesystemFileName());
        QVERIFY(project.save(snapshot));
    }
    Preferences prefs(settings);
    Workspace w(prefs, [snapshot](const QString&, std::stop_token) { return snapshot; });
    focus(w);
    QVERIFY(w.openProject(file));
    const auto policy = prefs.retentionPath(model(w).revision().project);
    QVERIFY(prefs.isStoragePath(policy));
    QVERIFY(prefs.isStoragePath(prefs.workspacePath(model(w).revision().project)));
    QVERIFY(prefs.isStoragePath(prefs.shortcutPath()));
    const auto original = model(w).revision();
    auto open = [&] {
        for (auto* action : w.findChildren<QAction*>())
            if (action->text() == "Storage and retention…")
                action->trigger();
        QTRY_VERIFY(QApplication::activeModalWidget());
        QCOMPARE(QApplication::activeModalWidget()->objectName(), "storage");
    };
    if (!child.isEmpty()) {
        open();
        auto* dialog = QApplication::activeModalWidget();
        auto* limit = dialog->findChild<QSpinBox*>("retentionRows");
        QVERIFY(limit);
        QCOMPARE(limit->value(), 2);
        QTest::keyClick(dialog, Qt::Key_Escape);
        w.openLarge(source);
        QTRY_COMPARE(model(w).rowCount(), 2);
        const auto& bounded = model(w).snapshot();
        QCOMPARE(bounded.evicted, 2u);
        QCOMPARE(bounded.skipped, snapshot.skipped);
        QCOMPARE(bounded.rows.front().ordinal, 4u);
        QCOMPARE(bounded.rows.back().ordinal, 5u);
        QCOMPARE(bounded.route_ordinals.at("delivery"), (std::vector<size_t>{4, 5}));
        QVERIFY(w.createProject(root + "/other.db"));
        w.openLarge(source);
        QTRY_COMPARE(model(w).rowCount(), 4);
        QCOMPARE(model(w).snapshot().evicted, 0u);
        return;
    }
    w.findChild<QLineEdit*>("filter")->setText("no match");
    QCOMPARE(model(w).rowCount(), 0);
    for (bool cancel : {true, false}) {
        open();
        auto* dialog = QApplication::activeModalWidget();
        auto* table = dialog->findChild<QTableWidget*>("storageInventory");
        auto* limit = dialog->findChild<QSpinBox*>("retentionRows");
        auto* preview = dialog->findChild<QPushButton*>("previewRetention");
        auto* message = dialog->findChild<QLabel*>("retentionImpact");
        auto* apply = dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Apply);
        QVERIFY(table && limit && preview && message && apply);
        auto cell = [&](QString name, int col) {
            for (int i = 0; i < table->rowCount(); ++i)
                if (table->item(i, 0)->text() == name)
                    return table->item(i, col)->text();
            return QString{};
        };
        QCOMPARE(cell("Project database", 1), QString::number(QFileInfo(file).size()) + " B");
        QVERIFY(cell("Project database", 2).contains(QFileInfo(file).canonicalFilePath()));
        QCOMPARE(cell("Search cache", 1), "0 B");
        QCOMPARE(cell("Note reviews", 2), prefs.reviewPath(original.project));
        QCOMPARE(cell("Export receipts", 2), prefs.receiptPath(original.project));
        QCOMPARE(cell("Collections", 2), prefs.collectionPath(original.project));
        QCOMPARE(cell("Project workspace", 2), prefs.workspacePath(original.project));
        QCOMPARE(cell("Keyboard shortcuts", 2), prefs.shortcutPath());
        QCOMPARE(cell("Managed backups", 1), "0 B");
        QCOMPARE(cell("External sources", 1), "Outside MAPP");
        QVERIFY(table->findItems("private-original.har", Qt::MatchContains).isEmpty());
        QCOMPARE(limit->value(), 0);
        limit->setValue(1);
        QVERIFY(!apply->isEnabled());
        preview->click();
        QVERIFY(apply->isEnabled());
        limit->setValue(2);
        QVERIFY(!apply->isEnabled());
        QTest::keyClick(preview, Qt::Key_Space);
        QVERIFY(message->text().contains("keep 2 and evict 2"));
        QVERIFY(message->text().contains("#1, #3"));
        QVERIFY(!QFile::exists(policy));
        if (cancel) {
            if (auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty()) {
                QTest::qWait(60);
                QVERIFY(dialog->grab().save(folder + "/storage.png"));
            }
            QTest::keyClick(dialog, Qt::Key_Escape);
            QVERIFY(!QFile::exists(policy));
        } else {
            apply->click();
            QCOMPARE(contents(policy), QByteArray("[1,2]"));
        }
        QTRY_VERIFY(!QApplication::activeModalWidget());
        QCOMPARE(model(w).revision(), original);
        QVERIFY(model(w).snapshot().rows == snapshot.rows);
    }
    w.closeProject();
    QProcess restart;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("MAPP_STORAGE_REOPEN", root);
    restart.setProcessEnvironment(env);
    restart.start(QCoreApplication::applicationFilePath(), {"storageRetention"});
    QVERIFY(restart.waitForFinished());
    QCOMPARE(restart.exitStatus(), QProcess::NormalExit);
    QVERIFY2(restart.exitCode() == 0, restart.readAllStandardOutput().constData());
    QCOMPARE(contents(source), archive);
    QVERIFY(w.openProject(file));
    QCOMPARE(model(w).revision(), original);
    QVERIFY(model(w).snapshot().rows == snapshot.rows);
    open();
    auto* stale = QApplication::activeModalWidget();
    stale->findChild<QSpinBox*>("retentionRows")->setValue(3);
    stale->findChild<QPushButton*>("previewRetention")->click();
    writeFile(policy, "[1,4]");
    stale->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Apply)->click();
    QVERIFY(stale->isVisible());
    QCOMPARE(contents(policy), QByteArray("[1,4]"));
    QTest::keyClick(stale, Qt::Key_Escape);
    writeFile(policy, "[99,1]");
    w.openLarge(source);
    QVERIFY(w.statusBar()->currentMessage().contains("Cannot read"));
    open();
    auto* dialog = QApplication::activeModalWidget();
    QVERIFY(!dialog->findChild<QSpinBox*>("retentionRows")->isEnabled());
    QTest::keyClick(dialog, Qt::Key_Escape);
    QCOMPARE(contents(policy), QByteArray("[99,1]"));
    // A project switch invalidates even a preview with Apply already enabled.
    writeFile(policy, "[1,2]");
    open();
    dialog = QApplication::activeModalWidget();
    dialog->findChild<QSpinBox*>("retentionRows")->setValue(1);
    dialog->findChild<QPushButton*>("previewRetention")->click();
    auto* apply = dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Apply);
    QVERIFY(apply->isEnabled());
    w.closeProject();
    QVERIFY(!QApplication::activeModalWidget());
    QCOMPARE(contents(policy), QByteArray("[1,2]"));
}

void ProjectTest::storageGuide() {
    applyTheme();
    QTemporaryDir root, separate;
    QVERIFY(root.isValid() && separate.isValid());
    const auto db = root.filePath("Practice.mapp");
    const auto a = root.filePath("before.txt");
    const auto b = root.filePath("after.txt");
    const auto backup = separate.filePath("practice.mapp-backup");
    const auto diagnostics = separate.filePath("diagnostics.txt");
    writeFile(a, "Express");
    writeFile(b, "Pickup");
    Preferences prefs(root.filePath("preferences.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    Workspace w(prefs);
    QVERIFY(w.createProject(db));
    w.openPair(a, b);
    commit(w, QMessageBox::Save);
    const auto owner = model(w).revision().project;
    QCOMPARE(model(w).revision().number, 1);
    auto open = [&](QString action, QString name) {
        focus(w);
        for (auto* item : w.findChildren<QAction*>())
            if (item->text() == action)
                item->trigger();
        QTRY_VERIFY(QApplication::activeModalWidget());
        QCOMPARE(QApplication::activeModalWidget()->objectName(), name);
    };
    open("Storage and retention…", "storage");
    auto* storage = QApplication::activeModalWidget();
    auto* table = storage->findChild<QTableWidget*>("storageInventory");
    auto* button = storage->findChild<QPushButton*>("openStorageGuide");
    QVERIFY(button && table);
    QCOMPARE(storage->findChild<QSpinBox*>("retentionRows")->value(), 0);
    button->setFocus();
    QTest::keyClick(button, Qt::Key_Space);
    QPointer<QDialog> guide = storage->findChild<QDialog*>("storageGuide");
    QVERIFY(guide);
    auto* topics = guide->findChild<QListWidget*>();
    auto* reader = guide->findChild<QTextEdit*>();
    QVERIFY(topics && reader && reader->isReadOnly());
    QTRY_VERIFY(topics->hasFocus());
    QCOMPARE(topics->count(), 8);
    if (const auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty())
        QVERIFY(guide->grab().save(folder + "/storage-guide.png"));
    QString content;
    for (int i = 0; i < topics->count(); ++i) {
        if (i)
            QTest::keyClick(topics, Qt::Key_Down);
        QCOMPARE(topics->currentRow(), i);
        const auto text = reader->toPlainText();
        QVERIFY(text.startsWith(topics->item(i)->text()));
        QVERIFY(!text.contains(root.path()) && !text.contains("Express"));
        content += text;
    }
    QVERIFY(content.contains("third-party sync"));
    QVERIFY(content.contains("physical erasure"));
    QVERIFY(content.contains("Keep all"));
    for (int row = 0; row < table->rowCount(); ++row) {
        const auto category = table->item(row, 0)->text();
        QVERIFY2(content.contains(category), qPrintable(category));
        const auto location = table->item(row, 2)->text();
        if (location.startsWith(prefs.storagePath())) {
            const auto localName = QDir(root.path()).relativeFilePath(location).section('/', 0, 0);
            QVERIFY2(content.contains(localName), qPrintable(category));
        }
    }
    QTest::keyClick(topics, Qt::Key_Tab);
    QTRY_VERIFY(reader->hasFocus());
    QTest::keyClick(reader, Qt::Key_Escape);
    QTRY_VERIFY(!guide);
    QTRY_VERIFY(button->hasFocus());
    QTest::keyClick(storage, Qt::Key_Escape);
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QVERIFY(!QFile::exists(prefs.retentionPath(owner)));

    open("Back up revision…", "revisionBackup");
    auto* save = QApplication::activeModalWidget();
    save->findChild<QLineEdit*>("backupDestination")->setText(backup);
    save->findChild<QCheckBox*>("privateBackup")->click();
    save->findChild<QPushButton*>("confirmBackup")->click();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    const auto copy = contents(backup);
    QVERIFY(!copy.isEmpty());

    open("Review diagnostics…", "diagnostics");
    auto* report = QApplication::activeModalWidget();
    report->findChild<QLineEdit*>("diagnosticPath")->setText(diagnostics);
    report->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    const auto saved = contents(diagnostics);
    QVERIFY(!saved.isEmpty());

    open("Storage and retention…", "storage");
    storage = QApplication::activeModalWidget();
    table = storage->findChild<QTableWidget*>("storageInventory");
    QVERIFY(table && table->findItems(separate.path(), Qt::MatchContains).isEmpty());
    QTest::keyClick(storage, Qt::Key_Escape);
    QTRY_VERIFY(!QApplication::activeModalWidget());
    open("Delete local project…", "deleteProject");
    auto* remove = QApplication::activeModalWidget();
    const auto target = remove->findChild<QLabel*>("deleteTarget")->text();
    QVERIFY(target.contains("Practice.mapp") && target.contains(QString::fromStdString(owner)));
    remove->findChild<QCheckBox*>("confirmDeletion")->click();
    remove->findChild<QPushButton*>("deleteNow")->click();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QVERIFY(!QFile::exists(db));
    QCOMPARE(contents(a), "Express");
    QCOMPARE(contents(b), "Pickup");
    QCOMPARE(contents(backup), copy);
    QCOMPARE(contents(diagnostics), saved);
    QVERIFY(validateBackup(backup));
}

void ProjectTest::inaccessibleRetention() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto settings = root.filePath("preferences.json");
    Preferences prefs(settings);
    Workspace w(prefs);
    QVERIFY(w.createProject(root.filePath("test.db")));
    const auto policy = prefs.retentionPath(model(w).revision().project);
    const auto directory = QFileInfo(policy).absolutePath();
    // A non-directory component is a storage error on every platform.
    writeFile(directory, "unrelated");
    w.openLarge(root.filePath("unused.har"));
    QVERIFY(w.statusBar()->currentMessage().contains("Cannot read"));
    QCOMPARE(contents(directory), QByteArray("unrelated"));
#ifdef Q_OS_UNIX
    QVERIFY(QFile::rename(directory, root.filePath("kept")));
    QVERIFY(QDir().mkpath(directory));
    writeFile(policy, "[1,2]");
    const auto before = QFile::permissions(directory);
    QVERIFY(QFile::setPermissions(directory, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
    // A readable directory without search permission hides the existing limit.
    // Restore it before any assertion, even if the lookup unexpectedly succeeded.
    const bool hidden = !QFileInfo::exists(policy);
    w.openLarge(root.filePath("unused.har"));
    const auto message = w.statusBar()->currentMessage();
    QVERIFY(QFile::setPermissions(directory, before));
    QCOMPARE(contents(policy), QByteArray("[1,2]"));
    if (hidden) // A privileged test process can still traverse this directory.
        QVERIFY2(message.contains("Cannot read"), qPrintable(message));
#endif
}

void ProjectTest::staleLargeImportDoesNotCrossProjects_data() {
    QTest::addColumn<bool>("returnToA");
    QTest::newRow("switch-to-B") << false;
    QTest::newRow("return-to-same-A-revision") << true;
}

void ProjectTest::staleLargeImportDoesNotCrossProjects() {
    QFETCH(bool, returnToA);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto pathA = dir.filePath("a"), pathB = dir.filePath("b");
    std::string idA, idB;
    {
        mapp::Project a(QFile(pathA).filesystemFileName());
        mapp::Project b(QFile(pathB).filesystemFileName());
        idA = a.id();
        idB = b.id();
        QVERIFY(a.save(texts("a-before", "a-after")));
        QVERIFY(b.save(texts("ice", "snow")));
    }
    Preferences preferences(dir.filePath("preferences.json"));
    QVERIFY(preferences.edit(visibleRows, Scope::project, idA, std::int64_t{60}).isEmpty());
    QVERIFY(preferences.edit(visibleRows, Scope::project, idB, std::int64_t{80}).isEmpty());

    struct WorkerGate {
        std::latch waiting{1};
        std::once_flag released;
        void release() {
            std::call_once(released, [this] { waiting.count_down(); });
        }
    } gate;
    std::latch entered{1};
    std::atomic<bool> observedStop{false};
    LargeLoader loader = [&](const QString&, std::stop_token token) -> std::optional<Snapshot> {
        entered.count_down();
        gate.waiting.wait();
        observedStop.store(token.stop_requested(), std::memory_order_release);
        return texts("stale-a", "stale-b");
    };
    Workspace workspace(preferences, std::move(loader));
    // A failed assertion must release the worker before Workspace is destroyed.
    struct ReleaseOnExit {
        WorkerGate& gate;
        ~ReleaseOnExit() {
            gate.release();
            QThreadPool::globalInstance()->waitForDone();
        }
    } releaseOnExit{gate};
    QVERIFY(workspace.openProject(pathA));
    QCOMPARE(model(workspace).revision().project, idA);
    const auto original = model(workspace).revision();
    workspace.openLarge("held-large-import");
    QTRY_VERIFY_WITH_TIMEOUT(entered.try_wait(), 5000);
    focus(workspace);
    QTest::keyClick(history(workspace), Qt::Key_N, Qt::ControlModifier | Qt::AltModifier);
    QVERIFY(workspace.statusBar()->currentMessage().contains("pending import"));
    QVERIFY(!QApplication::activeModalWidget());
    auto* watcher = workspace.findChild<QFutureWatcherBase*>();
    QVERIFY(watcher);
    QSignalSpy finished(watcher, &QFutureWatcherBase::finished);

    QVERIFY(workspace.openProject(pathB));
    QCOMPARE(model(workspace).revision().project, idB);
    QCOMPARE(previewId(workspace), "ice");
    if (returnToA) {
        QVERIFY(workspace.openProject(pathA));
        QCOMPARE(model(workspace).revision(), original);
        QCOMPARE(model(workspace).snapshot().route_ordinals.at("Before"),
                 std::vector<std::size_t>{1});
        history(workspace)->setCurrentIndex(history(workspace)->model()->index(1, 0));
        QCOMPARE(workspace.findChild<QPlainTextEdit*>("sourcePreview")->toPlainText(), "a-after");
    }
    QSignalSpy resets(&model(workspace), &QAbstractItemModel::modelReset);
    QSignalSpy messages(workspace.statusBar(), &QStatusBar::messageChanged);
    QSignalSpy previews(workspace.findChild<QPlainTextEdit*>("sourcePreview"),
                        &QPlainTextEdit::textChanged);
    const auto expectedState = state(workspace);
    const auto expectedTitle = workspace.windowTitle();
    const auto expectedStatus = workspace.statusBar()->currentMessage();
    const auto expectedVisible = workspace.findChild<QLabel*>("visibleRows")->text();
    const auto expectedFiles = QDir(dir.path()).entryList(QDir::Files | QDir::Hidden);

    gate.release();
    QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 2000);
    QVERIFY(observedStop.load(std::memory_order_acquire));
    QCOMPARE(resets.size(), 0);
    QCOMPARE(messages.size(), 0);
    QCOMPARE(previews.size(), 0);
    QCOMPARE(state(workspace), expectedState);
    QCOMPARE(workspace.windowTitle(), expectedTitle);
    QCOMPARE(workspace.statusBar()->currentMessage(), expectedStatus);
    QCOMPARE(workspace.findChild<QLabel*>("visibleRows")->text(), expectedVisible);
    QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden), expectedFiles);
    QCOMPARE(std::get<std::int64_t>(preferences.resolve(visibleRows, idB).value), 80);
    QVERIFY(!expectedState.contains("stale"));
}

void ProjectTest::comparisonTabs() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto childRoot = qEnvironmentVariable("MAPP_TABS_REOPEN");
    const auto root = childRoot.isEmpty() ? dir.path() : childRoot;
    const auto path = root + "/project.db", old = root + "/without-note.db";
    Preferences prefs(root + "/preferences.json");
    Workspace w(prefs);
    auto* tabs = w.findChild<QTabBar*>("comparisonTabs");
    auto* table = w.findChild<QTableView*>("comparison");
    auto* profiles = w.findChild<QTabBar*>("profiles");
    auto* panes = w.findChild<QSplitter*>();
    auto* filter = w.findChild<QLineEdit*>("filter");
    QVERIFY(tabs && table && profiles && panes && filter);
    auto checkSnapshot = [&] {
        QCOMPARE(tabs->count(), 2);
        QCOMPARE(tabs->currentIndex(), 1);
        QVERIFY(tabs->tabText(1).contains("Snapshot #1"));
        QCOMPARE(history(w)->currentIndex().row(), 1);
        QCOMPARE(table->currentIndex().row(), 1);
        QCOMPARE(table->model()->index(1, 0).data().toInt(), 2);
        QCOMPARE(table->model()->index(1, 3).data().toInt(), 1);
        QCOMPARE(w.findChild<QComboBox*>("pairing")->currentIndex(), 1);
        QVERIFY(profiles->isEnabled());
        QVERIFY(filter->text().isEmpty());
    };
    if (!childRoot.isEmpty()) {
        QVERIFY(w.openProject(path));
        focus(w);
        checkSnapshot();
        QCoreApplication::processEvents();
        const auto screen = QGuiApplication::primaryScreen()->availableGeometry();
        QVERIFY(screen.contains(w.frameGeometry()));
        const auto sizes = panes->sizes();
        const double ratio = sizes[0] / double(sizes[0] + sizes[1]);
        QVERIFY(std::abs(ratio - qEnvironmentVariable("MAPP_TABS_RATIO").toDouble()) < 0.02);
        QTest::keyClick(&w, Qt::Key_Tab, Qt::ControlModifier);
        QCOMPARE(tabs->currentIndex(), 0);
        QCOMPARE(history(w)->currentIndex().row(), 1);
        QCOMPARE(profiles->currentIndex(), 1);
        QVERIFY(state(w).contains("A   #3"));
        QVERIFY(state(w).contains("B   #1"));
        tabs->setCurrentIndex(1);
        checkSnapshot();
        return;
    }
    {
        mapp::Project file(QFile(path).filesystemFileName());
        auto source = texts("repeat\nrepeat\nprivate-text\n", "repeat\nprivate-text\n");
        source.rows.back().ordinal = 3;
        source.skipped = {{2, mapp::har::Reason::excluded}};
        QVERIFY(file.save(source));
    }
    QVERIFY(QFile::copy(path, old));
    {
        mapp::Project file(QFile(path).filesystemFileName(), mapp::Project::Open::existing);
        mapp::ComparisonNote note;
        note.source = *file.latest();
        note.a = 1;
        note.b = 3;
        note.selection = {mapp::SavedProfile::lines_v1, true, false, 2, 1};
        note.name = "private-name";
        note.author = "private-author";
        QCOMPARE(file.save_note(note), 1);
    }
    focus(w);
    QVERIFY(w.openProject(path));
    const auto store = prefs.workspacePath(model(w).revision().project);
    const auto area = QGuiApplication::primaryScreen()->availableGeometry();
    w.resize(QSize(1100, 700).boundedTo(area.size() - QSize(70, 70)));
    QTest::keyClick(&w, Qt::Key_B, Qt::AltModifier);
    QTest::keyClick(history(w), Qt::Key_Down);
    QTest::keyClick(&w, Qt::Key_A, Qt::AltModifier);
    QTest::keyClick(&w, Qt::Key_Return, Qt::ControlModifier);
    profiles->setCurrentIndex(1);
    QTest::keyClick(&w, Qt::Key_B, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    auto* open = QApplication::activeModalWidget()->findChild<QPushButton*>("openSnapshotTab");
    QVERIFY(open && open->isEnabled());
    open->click();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    history(w)->setCurrentIndex(model(w).index(1, 0));
    checkSnapshot();
    panes->setSizes({450, 550});
    QCoreApplication::processEvents();
    const auto sizes = panes->sizes();
    const auto ratio = sizes[0] / double(sizes[0] + sizes[1]);
    filter->setText("private-filter");
    w.close();
    const auto bytes = contents(store);
    QVERIFY(!bytes.isEmpty());
    QVERIFY(!bytes.contains("private-"));
    QVERIFY(!bytes.contains(path.toUtf8()));
    auto layout = QJsonDocument::fromJson(bytes).object();
    layout["x"] = 900000;
    layout["y"] = -400000;
    writeFile(store, QJsonDocument(layout).toJson());
    QProcess child;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("MAPP_TABS_REOPEN", root);
    env.insert("MAPP_TABS_RATIO", QString::number(ratio));
    child.setProcessEnvironment(env);
    child.start(QCoreApplication::applicationFilePath(), {"comparisonTabs"});
    QVERIFY(child.waitForFinished());
    QCOMPARE(child.exitStatus(), QProcess::NormalExit);
    QVERIFY2(child.exitCode() == 0, child.readAllStandardOutput().constData());

    focus(w);
    QVERIFY(w.openProject(old));
    QCOMPARE(w.windowTitle(), "MAPP   /   " + QString::fromStdString(model(w).revision().project));
    QCOMPARE(tabs->count(), 2);
    QVERIFY(tabs->tabText(1).contains("Unavailable"));
    QCOMPARE(table->model()->rowCount(), 0);
    QCOMPARE(model(w).rowCount(), 0);
    QVERIFY(w.statusBar()->currentMessage().contains("unavailable"));
    tabs->setCurrentIndex(0);
    QCOMPARE(profiles->currentIndex(), 1);
    QCOMPARE(history(w)->currentIndex().row(), 1);
    tabs->setCurrentIndex(1);
    w.closeProject();
    QVERIFY(w.openProject(path));
    checkSnapshot();
    while (tabs->count() < 16) {
        const auto count = tabs->count();
        QTest::keyClick(&w, Qt::Key_T, Qt::ControlModifier | Qt::AltModifier);
        QCOMPARE(tabs->count(), count + 1);
    }
    QTest::keyClick(&w, Qt::Key_B, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    auto* notebook = QApplication::activeModalWidget();
    auto* blocked = notebook->findChild<QPushButton*>("openSnapshotTab");
    QVERIFY(blocked && !blocked->isEnabled());
    QVERIFY(notebook->findChild<QLabel*>("snapshotReference")->text().contains("Close a tab"));
    QTest::keyClick(notebook, Qt::Key_Escape);
}

void ProjectTest::profileReopen_data() {
    QTest::addColumn<bool>("switchProfiles");
    QTest::addColumn<int>("selectedRow");
    QTest::newRow("direct-reopen") << false << 1;
    QTest::newRow("profile-round-trip") << true << 1;
    QTest::newRow("profile-round-trip-required") << true << 2;
}

void ProjectTest::profileReopen() {
    QFETCH(bool, switchProfiles);
    QFETCH(int, selectedRow);
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.filePath("delivery.db");
    Preferences prefs(root.filePath("preferences.json"));
    Workspace w(prefs);
    focus(w);
    const auto ctrl = Qt::ControlModifier;
    const auto ctrlShift = ctrl | Qt::ShiftModifier;
    auto key = [](Qt::Key code, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        QVERIFY(QApplication::focusWidget());
        QTest::keyClick(QApplication::focusWidget(), code, modifiers);
        QCoreApplication::processEvents();
    };
    auto chooseProject = [&](Qt::Key action) {
        bool entered = false;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &w, [&] {
            auto* dialog = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            entered = true;
            dialog->setTextValue(path);
            dialog->accept();
        });
        timer.start(30);
        key(action, ctrlShift);
        QVERIFY(entered);
        QVERIFY(!QApplication::activeModalWidget());
        QTRY_VERIFY(w.isActiveWindow());
    };
    chooseProject(Qt::Key_N);
    key(Qt::Key_D, ctrl);
    commit(w, QMessageBox::Save);
    focus(w);
    const auto revision = model(w).revision();
    QCOMPARE(revision.number, 1);
    QCOMPARE(model(w).rowCount(), 2);
    key(Qt::Key_H, ctrl);
    QVERIFY(history(w)->hasFocus());
    QCOMPARE(history(w)->currentIndex().row(), 0);
    key(Qt::Key_A, Qt::AltModifier);
    key(Qt::Key_Down);
    key(Qt::Key_B, Qt::AltModifier);
    key(Qt::Key_Return, ctrl);
    key(Qt::Key_J, ctrl);

    auto* table = w.findChild<QTableView*>("comparison");
    auto* profiles = w.findChild<QTabBar*>("profiles");
    auto* pairing = w.findChild<QComboBox*>("pairing");
    auto* slotInfo = w.findChild<QLabel*>("slots");
    QVERIFY(table && profiles && pairing && slotInfo);
    const auto assigned = slotInfo->text();
    QVERIFY(assigned.contains("A   #1") && assigned.contains("B   #2"));
    QCOMPARE(assigned.count("Available"), 2);
    QCOMPARE(table->model()->rowCount(), 3);
    QCOMPARE(table->currentIndex().row(), 1);
    QCOMPARE(pairing->currentIndex(), 1);
    auto checkRows = [&] {
        QCOMPARE(table->model()->rowCount(), 3);
        auto* api = QAccessible::queryAccessibleInterface(table);
        QVERIFY(api && api->tableInterface());
        auto* accessible = api->tableInterface();
        QCOMPARE(accessible->rowCount(), 3);
        const QStringList expected{"− Omitted. A line 1", "○ Optional. A line 2. B line 1",
                                   "● Required. A line 3. B line 2"};
        for (int row = 0; row < expected.size(); ++row) {
            auto* cell = accessible->cellAt(row, 2);
            QVERIFY(cell);
            QCOMPARE(cell->text(QAccessible::Name), expected.at(row));
        }
    };
    checkRows();
    if (selectedRow == 2)
        key(Qt::Key_Down);
    QCOMPARE(table->currentIndex().row(), selectedRow);
    if (switchProfiles) {
        profiles->setFocus();
        QVERIFY(profiles->hasFocus());
        key(Qt::Key_Right);
        key(Qt::Key_Right);
        QCOMPARE(profiles->tabText(profiles->currentIndex()), "Distinct values");
        QVERIFY(!table->isVisible());
        key(Qt::Key_Left);
        key(Qt::Key_Left);
        QCOMPARE(profiles->tabText(profiles->currentIndex()), "Ordered lines");
        QVERIFY(profiles->hasFocus());
        QCOMPARE(pairing->currentIndex(), 1);
        checkRows();
    }
    qInfo() << "Display scale" << w.devicePixelRatioF() << "before close: rows"
            << table->model()->rowCount() << "current" << table->currentIndex().row() << "pairing"
            << pairing->currentIndex();
    // No interaction with the comparison table following the profile round trip.
    key(Qt::Key_W, ctrl);
    QVERIFY(w.statusBar()->currentMessage().startsWith("Project closed."));
    QCOMPARE(table->model()->rowCount(), 0);
    QVERIFY(!profiles->isEnabled());
    chooseProject(Qt::Key_O);
    // Inspect the restored view before issuing any further input.
    qInfo() << "Reopened: rows" << table->model()->rowCount() << "current"
            << table->currentIndex().row() << "profiles enabled" << profiles->isEnabled()
            << "pairing" << pairing->currentIndex() << "slots" << slotInfo->text();
    QCOMPARE(model(w).revision(), revision);
    QCOMPARE(slotInfo->text(), assigned);
    QVERIFY(profiles->isEnabled());
    QCOMPARE(profiles->tabText(profiles->currentIndex()), "Ordered lines");
    QVERIFY(table->isVisible());
    QCOMPARE(pairing->currentIndex(), 1);
    QCOMPARE(pairing->currentText(), "Match A line 2 with B line 1");
    checkRows();
    QCOMPARE(table->currentIndex().row(), selectedRow);
    QVERIFY(table->selectionModel()->isRowSelected(selectedRow, {}));
}

void ProjectTest::workspaceReset() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    Preferences prefs(root.filePath("preferences.json"));
    const auto path = root.filePath("project.db");
    {
        mapp::Project file(QFile(path).filesystemFileName());
        QVERIFY(file.save(texts("first", "second")));
    }
    Workspace w(prefs);
    focus(w);
    QVERIFY(w.openProject(path));
    const auto store = prefs.workspacePath(model(w).revision().project);
    auto* tabs = w.findChild<QTabBar*>("comparisonTabs");
    const auto ctrlAlt = Qt::ControlModifier | Qt::AltModifier;
    const auto reset = [&] {
        QTest::keyClick(&w, Qt::Key_0, Qt::ControlModifier | Qt::ShiftModifier);
    };
    QTest::keyClick(&w, Qt::Key_T, ctrlAlt);
    QCOMPARE(tabs->count(), 2);
    QTest::keyClick(&w, Qt::Key_W, ctrlAlt);
    QCOMPARE(tabs->count(), 1);
    QTest::keyClick(&w, Qt::Key_T, ctrlAlt);
    QTest::keyClick(history(w), Qt::Key_Down);
    QTest::keyClick(&w, Qt::Key_A, Qt::AltModifier);
    QTest::keyClick(&w, Qt::Key_D, Qt::ControlModifier);
    QVERIFY(tabs->isHidden());
    QVERIFY(w.createProject(root.filePath("other.db")));
    QCOMPARE(tabs->count(), 1);
    QVERIFY(w.openProject(path));
    QCOMPARE(tabs->count(), 2);
    QCOMPARE(history(w)->currentIndex().row(), 1);
    QVERIFY(state(w).contains("A   #2"));
    reset();
    QCOMPARE(tabs->count(), 1);
    QCOMPARE(history(w)->currentIndex().row(), 0);
    QVERIFY(state(w).contains("A   Unassigned"));
    w.closeProject();
    QVERIFY(w.openProject(path));
    QCOMPARE(tabs->count(), 1);
    w.closeProject();
    const auto future = QByteArray(R"({"version":999})");
    writeFile(store, future);
    QVERIFY(w.openProject(path));
    QCOMPARE(tabs->count(), 1);
    w.closeProject();
    QCOMPARE(contents(store), future);
    QVERIFY(w.openProject(path));
    reset();
    QVERIFY(contents(store) != future);
    QCOMPARE(model(w).snapshot().rows.back().text, "second");
}

namespace {
void importMarkerProject(const QString& path, bool first) {
    QVERIFY(!QFile::exists(path));
    mapp::Project file(QFile(path).filesystemFileName());
    std::istringstream input(source_text(first));
    const auto report = mapp::import_revision(file, input, review_for_this_input());
    const auto* saved = std::get_if<mapp::ImportedRevision>(&report);
    QVERIFY(saved);
    QCOMPARE(saved->admitted, 2u);
    QCOMPARE(saved->skipped.size(), 2u);
}

void searchMarkers(Workspace& w, Id expected) {
    focus(w);
    QTest::keyClick(history(w), Qt::Key_F, Qt::ControlModifier | Qt::AltModifier);
    QPointer<QDialog> dialog = w.findChild<QDialog*>("textSearch");
    QVERIFY(dialog);
    QTRY_VERIFY(dialog->isActiveWindow());
    auto* term = dialog->findChild<QLineEdit*>();
    auto* scope = dialog->findChild<QComboBox*>();
    auto* status = dialog->findChild<QLabel*>("searchStatus");
    auto* list = dialog->findChild<QTreeWidget*>();
    auto* preview = dialog->findChild<QPlainTextEdit*>("searchSource");
    QVERIFY(term && scope && status && list && preview);
    QVERIFY(term->text().isEmpty() && preview->toPlainText().isEmpty());
    scope->setCurrentIndex(2);
    QVERIFY(scope->currentText().startsWith("Project"));
    // A common prefix also finds withheld bodies, omitted metadata and the other project.
    term->setText("MAPP39_");
    QTest::keyClick(term, Qt::Key_Return);
    QTRY_VERIFY(status->text().startsWith("Complete"));
    QCOMPARE(list->topLevelItemCount(), 1);
    QCOMPARE(list->topLevelItem(0)->text(2), "1");
    list->setCurrentItem(list->topLevelItem(0));
    list->setFocus();
    QTest::keyClick(list, Qt::Key_Return);
    QTRY_VERIFY(preview->isVisible());
    QVERIFY(approvedOnly(preview->toPlainText().toUtf8(), expected));
    // Never touch the operator's system clipboard.
    if (QGuiApplication::platformName() == "offscreen") {
        preview->selectAll();
        QTest::keySequence(preview, QKeySequence::Copy);
        QTRY_VERIFY(QApplication::activeModalWidget() != dialog);
        auto* copy = QApplication::activeModalWidget();
        QVERIFY(copy && copy->objectName() == "reviewCopy");
        const auto text = copy->findChild<QPlainTextEdit*>("copyPreview")->toPlainText();
        QVERIFY(approvedOnly(text.toUtf8(), expected));
        auto* clipboard = QGuiApplication::clipboard();
        clipboard->clear();
        copy->findChild<QPushButton*>("confirmCopy")->click();
        QVERIFY(clipboard->text() == text);
        clipboard->clear();
        QTRY_COMPARE(QApplication::activeModalWidget(), dialog.data());
    }
    dialog->reject();
    QTRY_VERIFY(!dialog);
}

QWidget* openMarkerDialog(Workspace& w, const QString& actionName, const QString& dialogName) {
    for (auto* action : w.findChildren<QAction*>())
        if (action->text() == actionName && action->isEnabled()) {
            action->trigger();
            auto* dialog = QApplication::activeModalWidget();
            if (dialog && dialog->objectName() == dialogName)
                return dialog;
        }
    return nullptr;
}

void exportMarkers(Workspace& w, const QString& path) {
    using namespace mapp::evidence;
    focus(w);
    QTest::keyClick(history(w), Qt::Key_A, Qt::AltModifier);
    QTest::keyClick(history(w), Qt::Key_Down);
    QTest::keyClick(history(w), Qt::Key_B, Qt::AltModifier);
    QTest::keyClick(history(w), Qt::Key_E, Qt::ControlModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    auto* dialog = QApplication::activeModalWidget();
    QCOMPARE(dialog->objectName(), "exportPreview");
    dialog->findChild<QLineEdit*>("exportPath")->setText(path);
    for (const auto* side : {"exportA", "exportB"})
        dialog->findChild<QCheckBox*>(side)->click();
    dialog->findChild<QPushButton*>("previewExport")->click();
    auto* parts = dialog->findChild<QTreeWidget*>();
    auto* visible = dialog->findChild<QPlainTextEdit*>("recipientContents");
    QCOMPARE(parts->topLevelItemCount(), 5);
    QByteArray candidate, shown;
    for (int i = 0; i < parts->topLevelItemCount(); ++i) {
        auto* item = parts->topLevelItem(i);
        parts->setCurrentItem(item);
        candidate += item->data(0, Qt::UserRole).toByteArray();
        shown += visible->toPlainText().toUtf8();
    }
    QVERIFY(approvedOnly(shown, Id::approved_a));
    QVERIFY(approvedOnly(candidate, Id::approved_a));
    dialog->findChild<QCheckBox*>("approveExport")->click();
    dialog->findChild<QPushButton*>("saveExport")->click();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    const auto actual = contents(path);
    QVERIFY(actual == candidate);
    QVERIFY(approvedOnly(actual, Id::approved_a));
    QCOMPARE(verify_frame(actual.toStdString()).reproduction, Reproduction::matched);

    // A structurally valid, reproducible file can still disclose the wrong project's text.
    const auto broken =
        serialize({marker(Id::approved_a).bytes, "After", marker(Id::approved_b).bytes});
    const auto* leaked = std::get_if<SerializedBundle>(&broken);
    QVERIFY(leaked);
    QCOMPARE(verify_frame(leaked->bytes).reproduction, Reproduction::matched);
    const auto contaminated = QByteArray::fromStdString(leaked->bytes);
    QVERIFY(contaminated.contains(bytes(Id::approved_a)) &&
            contaminated.contains(bytes(Id::approved_b)));
    QVERIFY(!approvedOnly(contaminated, Id::approved_a));
}
} // namespace

void ProjectTest::privacyLifecycle() {
    if (qEnvironmentVariableIsSet("MAPP_TEST_PRIVACY_INTERRUPT")) {
        // Only a new file in the child's empty test directory can be interrupted.
        QVERIFY(QDir().isEmpty());
        importMarkerProject("a.db", true);
        QVERIFY(!QTest::currentTestFailed());
        Preferences prefs(QDir().absoluteFilePath("preferences.json"));
        Workspace writer(prefs);
        QVERIFY(writer.openProject("a.db"));
        sqlite3* db = nullptr;
        QCOMPARE(sqlite3_open_v2("a.db", &db, SQLITE_OPEN_READWRITE, nullptr), SQLITE_OK);
        const QByteArray sql = "BEGIN IMMEDIATE; UPDATE entry SET content='" +
                               bytes(Id::contamination) + "' WHERE rev=1 AND ordinal=1";
        QCOMPARE(sqlite3_exec(db, sql.constData(), nullptr, nullptr, nullptr), SQLITE_OK);
        QCOMPARE(sqlite3_changes(db), 1);
        QCOMPARE(sqlite3_db_cacheflush(db), SQLITE_OK);
        std::_Exit(42); // Skip rollback, workspace save and writer teardown.
    }

    QTemporaryDir root, sources, external;
    QVERIFY(root.isValid() && sources.isValid() && external.isValid());
    const auto a = root.filePath("a.db"), b = root.filePath("b.db");
    const auto report = external.filePath("diagnostics.txt");
    const auto exported = external.filePath("delivery.mappbundle");
    const auto backup = external.filePath("a.mapp-backup");
    const auto restored = external.filePath("restored.db");

    QProcess writer;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("MAPP_TEST_PRIVACY_INTERRUPT", "1");
    writer.setProcessEnvironment(env);
    writer.setWorkingDirectory(root.path());
    writer.start(QCoreApplication::applicationFilePath(), {"privacyLifecycle"});
    QVERIFY(writer.waitForFinished());
    QCOMPARE(writer.exitStatus(), QProcess::NormalExit);
    QCOMPARE(writer.exitCode(), 42);
    QVERIFY(
        approvedOnly(writer.readAllStandardOutput() + writer.readAllStandardError(), std::nullopt));
    QVERIFY(contents(a).contains(bytes(Id::contamination)));
    QVERIFY(approvedOnly(contents(a + "-journal"), Id::approved_a));

    importMarkerProject(b, false);
    Preferences prefs(root.filePath("preferences.json"));
    Workspace w(prefs, [](const QString&, std::stop_token) {
        return texts(bytes(Id::withheld_a).toStdString(), bytes(Id::comment_a).toStdString());
    });
    QVERIFY(w.openProject(a));
    const auto owner = model(w).revision().project;
    QCOMPARE(previewId(w), "approved-a");
    QVERIFY(!QFile::exists(a + "-journal"));
    searchMarkers(w, Id::approved_a);

    auto* diagnostics = openMarkerDialog(w, "Review diagnostics…", "diagnostics");
    QVERIFY(diagnostics);
    const auto preview =
        diagnostics->findChild<QPlainTextEdit*>("diagnosticPreview")->toPlainText().toUtf8();
    QVERIFY(preview.contains("invalid        1") && preview.contains("excluded       1"));
    QVERIFY(approvedOnly(preview, std::nullopt));
    diagnostics->findChild<QLineEdit*>("diagnosticPath")->setText(report);
    diagnostics->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QVERIFY(contents(report) == preview);

    // The pair editor needs two present texts. Use the recovered, approved row and a neutral text.
    const auto left = sources.filePath(QString::fromLatin1(bytes(Id::source_a)));
    const auto right = sources.filePath(QString::fromLatin1(bytes(Id::source_b)));
    writeFile(left, QByteArray::fromStdString(model(w).snapshot().rows.front().text));
    writeFile(right, "After");
    w.openPair(left, right);
    commit(w, QMessageBox::Save);
    QCOMPARE(model(w).revision().number, 2);
    QCOMPARE(previewId(w), "approved-a");
    exportMarkers(w, exported);
    const auto recipient = contents(exported);
    QVERIFY(!recipient.isEmpty());

    auto* save = openMarkerDialog(w, "Back up revision…", "revisionBackup");
    QVERIFY(save);
    save->findChild<QLineEdit*>("backupDestination")->setText(backup);
    save->findChild<QCheckBox*>("privateBackup")->click();
    save->findChild<QPushButton*>("confirmBackup")->click();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    const auto package = contents(backup);
    QVERIFY(approvedOnly(package, Id::approved_a));
    auto* restore = openMarkerDialog(w, "Validate or restore backup…", "revisionBackup");
    QVERIFY(restore);
    restore->findChild<QLineEdit*>("backupSource")->setText(backup);
    restore->findChild<QPushButton*>("validateBackup")->click();
    restore->findChild<QLineEdit*>("backupDestination")->setText(restored);
    restore->findChild<QCheckBox*>("privateBackup")->click();
    restore->findChild<QPushButton*>("confirmBackup")->click();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QVERIFY(approvedOnly(contents(restored), Id::approved_a));

    // Queue a completed A result, switch to B before dispatching it and observe the callback.
    w.openLarge(left);
    auto* watcher = w.findChild<QFutureWatcherBase*>();
    QVERIFY(watcher);
    QSignalSpy finished(watcher, &QFutureWatcherBase::finished);
    QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
    const auto* completed = dynamic_cast<QFutureWatcher<std::optional<Snapshot>>*>(watcher);
    QVERIFY(completed && completed->future().isFinished());
    QCOMPARE(completed->future().resultCount(), 1);
    const auto pending = completed->future().result();
    QVERIFY(pending && pending->rows.size() == 2);
    QVERIFY(pending->rows.front().text == marker(Id::withheld_a).bytes);
    QCOMPARE(finished.size(), 0);
    QVERIFY(w.openProject(b));
    QCOMPARE(finished.size(), 0);
    const auto other = model(w).revision().project;
    QVERIFY(other != owner);
    QCOMPARE(previewId(w), "approved-b");
    QSignalSpy resets(&model(w), &QAbstractItemModel::modelReset);
    QSignalSpy changed(w.findChild<QPlainTextEdit*>("sourcePreview"), &QPlainTextEdit::textChanged);
    QSignalSpy messages(w.statusBar(), &QStatusBar::messageChanged);
    QTRY_COMPARE(finished.size(), 1);
    QCOMPARE(resets.size(), 0);
    QCOMPARE(changed.size(), 0);
    QCOMPARE(messages.size(), 0);
    QCOMPARE(previewId(w), "approved-b");
    searchMarkers(w, Id::approved_b);
    QVERIFY(approvedOnly(contents(a), Id::approved_a));
    QVERIFY(w.openProject(restored));
    QVERIFY(model(w).revision().project != owner && model(w).revision().project != other);
    QCOMPARE(previewId(w), "approved-a");
    searchMarkers(w, Id::approved_a);

    QVERIFY(w.openProject(a));
    auto* remove = openMarkerDialog(w, "Delete local project…", "deleteProject");
    QVERIFY(remove);
    remove->findChild<QCheckBox*>("confirmDeletion")->click();
    remove->findChild<QPushButton*>("deleteNow")->click();
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QCOMPARE(previewId(w), "empty");
    QVERIFY(!QFile::exists(a) && !QFile::exists(prefs.workspacePath(owner)));
    QVERIFY(w.openProject(b));
    QCOMPARE(model(w).revision().project, other);
    searchMarkers(w, Id::approved_b);
    w.closeProject();

    QVERIFY(approvedOnly(contents(b), Id::approved_b));
    QDirIterator files(root.path(), QDir::Hidden | QDir::Files, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        QFile file(files.next());
        QVERIFY(approvedOnly(file.fileName().toUtf8(), std::nullopt));
        if (file.fileName() == b)
            continue;
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(approvedOnly(file.readAll(), std::nullopt));
        QCOMPARE(file.error(), QFile::NoError);
    }
    const QStringList expectedFiles{"a.mapp-backup", "delivery.mappbundle", "diagnostics.txt",
                                    "restored.db"};
    QCOMPARE(QDir(external.path()).entryList(QDir::Hidden | QDir::Files, QDir::Name),
             expectedFiles);
    QVERIFY(contents(left) == bytes(Id::approved_a) && contents(right) == "After");
    QVERIFY(contents(report) == preview && contents(exported) == recipient);
    QVERIFY(contents(backup) == package && approvedOnly(contents(restored), Id::approved_a));
}

void ProjectTest::recovery() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto root = qEnvironmentVariable("MAPP_TEST_REOPEN");
    Preferences prefs((root.isEmpty() ? dir.path() : root) + "/preferences.json");
    Workspace a(prefs), b(prefs);
    if (!root.isEmpty()) {
        QVERIFY(b.openProject(root + "/b"));
        QVERIFY(a.openProject(root + "/a"));
        verifyRecovered(a, b, true);
        qInfo().noquote() << "Restart" << state(a) << state(b);
        return;
    }
    const auto pathA = dir.filePath("a"), pathB = dir.filePath("b");
    const auto text = dir.filePath(QString::fromLatin1(bytes(Id::source_a)));
    const auto after = dir.filePath("second");
    writeFile(after, "snow");
    writeFile(text, "rain");
    QVERIFY(a.createProject(pathA));
    QVERIFY(b.createProject(pathB));
    QVERIFY(!model(a).rowCount());
    a.openPair(text, after);
    commit(a, QMessageBox::Save);
    auto first = model(a).revision();
    QCOMPARE(first.number, 1);
    a.closeProject();
    {
        mapp::Project file(QFile(pathA).filesystemFileName(), mapp::Project::Open::existing);
        auto approved = texts(bytes(Id::approved_a).toStdString(), "ice");
        approved.rows.back().ordinal = 3;
        approved.skipped = {{2, mapp::har::Reason::excluded}};
        QCOMPARE(file.save(approved)->number, 2);
        std::stop_source stop;
        stop.request_stop();
        QVERIFY(
            !file.save(texts(bytes(Id::withheld_a).toStdString(), "cancelled"), stop.get_token()));
        QCOMPARE(file.latest()->number, 2);
        QCOMPARE(file.load(first).rows[0].text, "rain");
    }
    QVERIFY(a.openProject(pathA));
    writeFile(text, bytes(Id::approved_b));
    b.openPair(text, after);
    commit(b, QMessageBox::Save);
    verifyRecovered(a, b);
    writeFile(text, bytes(Id::contamination));
    a.openPair(text, after);
    commit(a, QMessageBox::Cancel);
    a.recoverProject();
    QCoreApplication::processEvents();
    verifyRecovered(a, b);
    focus(a);
    QTest::keyClick(history(a), Qt::Key_Down);
    QTest::keyClick(history(a), Qt::Key_A, Qt::AltModifier);
    focus(b);
    QTest::keyClick(history(b), Qt::Key_B, Qt::AltModifier);
    auto beforeA = state(a), beforeB = state(b);
    QVERIFY(beforeA.contains("A   #3"));
    QVERIFY(beforeB.contains("B   #1"));
    qInfo().noquote() << "Before" << beforeA << beforeB;
    a.recoverProject();
    a.closeProject();
    QCoreApplication::processEvents();
    QCOMPARE(model(a).rowCount(), 0);
    QCOMPARE(state(b), beforeB);
    qInfo().noquote() << "Closed A" << state(a) << state(b);
    QVERIFY(a.openProject(pathA));
    QCOMPARE(model(a).revision().project, first.project);
    QCOMPARE(model(a).revision().number, 2);
    QCOMPARE(state(b), beforeB);
    qInfo().noquote() << "Recovered A" << state(a) << state(b);
    auto recovered = state(a);
    QTest::keyClick(history(b), Qt::Key_Down);
    QVERIFY(state(b).contains("#2  After"));
    b.recoverProject();
    b.closeProject();
    QCoreApplication::processEvents();
    QCOMPARE(state(a), recovered);
    QCOMPARE(model(b).rowCount(), 0);
    QVERIFY(b.openProject(pathB));
    verifyRecovered(a, b, true);
    QCOMPARE(state(a), recovered);
    qInfo().noquote() << "Recovered B" << state(a) << state(b);
    a.closeProject();
    b.closeProject();
    QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden).size(), 4);
    QVERIFY(approvedOnly(contents(pathA), Id::approved_a));
    QVERIFY(approvedOnly(contents(pathB), Id::approved_b));
    QVERIFY(!approvedOnly(contents(pathA) + bytes(Id::contamination), Id::approved_a));
    QProcess child;
    const auto report = dir.filePath("recovery-child.txt");
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("MAPP_TEST_REOPEN", dir.path());
    child.setProcessEnvironment(env);
    child.start(QCoreApplication::applicationFilePath(), {"recovery", "-o", report + ",txt"});
    QVERIFY(child.waitForFinished());
    QFile logged(report);
    QVERIFY(logged.open(QIODevice::ReadOnly));
    auto output = logged.readAll();
    for (size_t i = 0; i < markers.size(); ++i)
        QVERIFY(!output.contains(bytes(static_cast<Id>(i))));
    QCOMPARE(child.exitStatus(), QProcess::NormalExit);
    QCOMPARE(child.exitCode(), 0);
    QVERIFY(output.contains("Restart"));
    QVERIFY(output.contains(first.project.c_str()));
    qInfo().noquote() << output;
}

void ProjectTest::secondWriter() {
    using mapp::Project;
    const auto childPath = qEnvironmentVariable("MAPP_TEST_WRITER");
    if (!childPath.isEmpty()) {
        Project writer(QFile(childPath).filesystemFileName());
        QCOMPARE(writer.save(texts("ice", "snow"))->number, 1);
        std::cout << "WRITER_READY" << std::endl;
        std::string action;
        QVERIFY(std::getline(std::cin, action));
        QCOMPARE(writer.save(texts("snow", "ice"))->number, 2);
        if (action == "interrupt") {
            // Leave an uncommitted revision and skip both SQLite close and lease teardown.
            sqlite3* db = nullptr;
            QCOMPARE(sqlite3_open(childPath.toUtf8().constData(), &db), SQLITE_OK);
            QCOMPARE(sqlite3_exec(db,
                                  "BEGIN IMMEDIATE; INSERT INTO revision(policy) "
                                  "VALUES('uncommitted')",
                                  nullptr, nullptr, nullptr),
                     SQLITE_OK);
            QCOMPARE(sqlite3_db_cacheflush(db), SQLITE_OK);
            std::_Exit(0);
        }
        return;
    }

    for (const auto& action : {QByteArray("close\n"), QByteArray("interrupt\n")}) {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const auto path = root.filePath("local.db");
        QProcess child;
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("MAPP_TEST_WRITER", path);
        child.setProcessEnvironment(env);
        child.start(QCoreApplication::applicationFilePath(), {"secondWriter"});
        QVERIFY(child.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(child.peek(65536).contains("WRITER_READY"), 10000);

        Preferences prefs(root.filePath("preferences.json"));
        Workspace viewer(prefs);
        QVERIFY(viewer.createProject(root.filePath("original.db")));
        focus(viewer);
        const auto original = state(viewer);
        auto open = [&](bool accept) {
            bool offered = false;
            QTimer answer;
            answer.setSingleShot(true);
            connect(&answer, &QTimer::timeout, &viewer, [&] {
                auto* prompt = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                QVERIFY(prompt);
                QTimer::singleShot(2000, prompt, &QDialog::reject);
                QCOMPARE(prompt->standardButton(prompt->defaultButton()), QMessageBox::Cancel);
                QVERIFY(prompt->informativeText().contains("reopen"));
                for (auto* button : prompt->buttons())
                    if (button->text() == "Open read-only") {
                        offered = true;
                        (accept ? button : prompt->button(QMessageBox::Cancel))->click();
                        return;
                    }
                QFAIL("No read-only choice");
            });
            answer.start(30);
            QCOMPARE(viewer.openProject(path), accept);
            QVERIFY(offered);
        };
        open(false);
        QCOMPARE(state(viewer), original);
        open(true);
        const auto first = model(viewer).revision();
        const auto layoutPath = prefs.workspacePath(first.project);
        QVERIFY(!QFile::exists(layoutPath));
        QCOMPARE(first.number, 1);
        QCOMPARE(previewId(viewer), "ice");
        QVERIFY(viewer.windowTitle().contains("Read-only"));
        focus(viewer);
        QTest::keyClick(history(viewer), Qt::Key_B, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(viewer.statusBar()->currentMessage().contains("No snapshots"));
        QVERIFY(!viewer.statusBar()->currentMessage().contains("Ctrl+Alt+N"));
        for (auto* action : viewer.findChildren<QAction*>())
            if (action->text() == "Storage and retention…")
                action->trigger();
        QTRY_VERIFY(QApplication::activeModalWidget());
        auto* storage = QApplication::activeModalWidget();
        QCOMPARE(storage->objectName(), "storage");
        QVERIFY(!storage->findChild<QSpinBox*>("retentionRows")->isEnabled());
        QVERIFY(!storage->findChild<QPushButton*>("previewRetention")->isEnabled());
        QVERIFY(storage->findChild<QLabel*>("retentionImpact")->text().contains("Read-only"));
        QTest::keyClick(storage, Qt::Key_Escape);
        QVERIFY(!QFile::exists(prefs.retentionPath(first.project)));
        QVERIFY(ExportReceipts(prefs, first.project).record(1, true, "Fictional receipt test"));
        for (auto* command : viewer.findChildren<QAction*>())
            if (command->text() == "Export receipts…")
                command->trigger();
        QTRY_VERIFY(QApplication::activeModalWidget());
        auto* receipts = QApplication::activeModalWidget();
        QCOMPARE(receipts->objectName(), "exportReceipts");
        QCOMPARE(receipts->findChild<QTreeWidget*>()->topLevelItemCount(), 1);
        QVERIFY(!receipts->findChild<QCheckBox*>("confirmReceipt")->isEnabled());
        QVERIFY(!receipts->findChild<QPushButton*>("removeReceipt")->isEnabled());
        QTest::keyClick(receipts, Qt::Key_Escape);
        auto writable = [&](bool allowed) {
            int found = 0;
            for (auto* command : viewer.findChildren<QAction*>())
                if (command->text() == "Commit text pair" ||
                    command->text() == "Save comparison snapshot…") {
                    ++found;
                    QCOMPARE(command->isEnabled(), allowed);
                }
            QCOMPARE(found, 2);
        };
        writable(false);
        // A short, overlapping SELECT in this process must not lose the owner's commit.
        sqlite3* shared = nullptr;
        QCOMPARE(sqlite3_open_v2(path.toUtf8().constData(), &shared, SQLITE_OPEN_READONLY, nullptr),
                 SQLITE_OK);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> reader(shared, sqlite3_close);
        QCOMPARE(sqlite3_exec(shared, "BEGIN; SELECT id FROM project", nullptr, nullptr, nullptr),
                 SQLITE_OK);
        QCOMPARE(child.write(action), action.size());
        QVERIFY(child.waitForBytesWritten());
        QTest::qWait(50);
        reader.reset();
        QVERIFY(child.waitForFinished());
        QCOMPARE(child.exitStatus(), QProcess::NormalExit);
        QCOMPARE(child.exitCode(), 0);

        // Recovery of a hot journal needs a writer. This session cannot silently become one.
        writable(false);
        {
            Workspace owner(prefs);
            QVERIFY(owner.openProject(path));
            QCOMPARE(model(owner).revision().number, 2);
            QVERIFY(!owner.windowTitle().contains("Read-only"));
            Project recovered(QFile(path).filesystemFileName(), Project::Open::read_only);
            QCOMPARE(recovered.latest()->number, 2);
            QCOMPARE(recovered.load(first).rows.front().text, "ice");
            QCOMPARE(recovered.load(*recovered.latest()).rows.front().text, "snow");
            focus(viewer);
            QTest::keyClick(&viewer, Qt::Key_T, Qt::ControlModifier | Qt::AltModifier);
            QCOMPARE(model(viewer).revision().number, 2);
            QTest::keyClick(&viewer, Qt::Key_Tab, Qt::ControlModifier);
            QCOMPARE(model(viewer).revision().number, 1);
            viewer.recoverProject();
            QTRY_COMPARE(model(viewer).revision().number, 2);
            QCOMPARE(previewId(viewer), "snow");
            writable(false);
            viewer.closeProject();
            QVERIFY(!QFile::exists(layoutPath));
            open(true); // The same file in another local window also offers inspection.
            writable(false);
            owner.closeProject();
        }
        const auto ownerLayout = contents(layoutPath);
        QVERIFY(!ownerLayout.isEmpty());
        focus(viewer);
        QTest::keyClick(&viewer, Qt::Key_T, Qt::ControlModifier | Qt::AltModifier);
        viewer.closeProject();
        QCOMPARE(contents(layoutPath), ownerLayout);
        QVERIFY(viewer.openProject(path));
        QVERIFY(!viewer.windowTitle().contains("Read-only"));
        writable(true);
        QCOMPARE(model(viewer).revision().number, 2);
        QCOMPARE(previewId(viewer), "snow");
    }
}

void ProjectTest::errors() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Preferences prefs(dir.filePath("preferences.json"));
    Workspace a(prefs), b(prefs);
    auto path = dir.filePath("project");
    auto copy = dir.filePath("copy");
    auto missing = dir.filePath("private-name");
    QVERIFY(a.createProject(path));
    QVERIFY(b.createProject(dir.filePath("other")));
    focus(b);
    auto original = state(b);
    QTimer::singleShot(40, &b, [] {
        auto* dialog = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        dialog->reject();
    });
    QTest::keyClick(history(b), Qt::Key_O, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(state(b), original);
    QVERIFY(!b.openProject(missing));
    QVERIFY(!QFileInfo::exists(missing));
    QVERIFY(b.statusBar()->currentMessage().contains("missing"));
    QVERIFY(!b.statusBar()->currentMessage().contains("private-name"));
    QVERIFY(!b.createProject(path));
    QVERIFY(QFile::copy(path, copy));
    QVERIFY(!b.openProject(copy));
    QVERIFY(b.statusBar()->currentMessage().contains("already open"));
    auto id = model(a).revision().project;
    a.closeProject();
    QVERIFY(a.openProject(copy));
    QCOMPARE(model(a).revision().project, id);
    a.closeProject();
    auto future = contents(copy);
    QVERIFY(future.size() > 64);
    future[63] = 99; // SQLite user_version, big endian
    for (auto data : {future, bytes(Id::invalid_b), QByteArray{}}) {
        writeFile(copy, data);
        QVERIFY(!b.openProject(copy));
        QCOMPARE(contents(copy), data);
        QVERIFY(b.statusBar()->currentMessage().contains("supported"));
        QVERIFY(
            !b.statusBar()->currentMessage().contains(QString::fromLatin1(bytes(Id::invalid_b))));
        QCOMPARE(state(b), original);
    }
    QVERIFY(a.openProject(path));
    QCOMPARE(model(a).revision().project, id);
    QCOMPARE(model(a).rowCount(), 0);
    QCOMPARE(state(b), original);
}
void ProjectTest::migration() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("legacy");
    const auto copy = dir.filePath("copy");
    Preferences prefs(dir.filePath("preferences.json"));
    Workspace a(prefs), b(prefs);
    auto change = [&](const char* sql) {
        sqlite3* db = nullptr;
        QCOMPARE(sqlite3_open(path.toUtf8().constData(), &db), SQLITE_OK);
        const auto rc = sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
        QCOMPARE(sqlite3_close(db), SQLITE_OK);
        QCOMPARE(rc, SQLITE_OK);
    };
    change(R"sql(
        PRAGMA application_id=0x4D415050;
        PRAGMA user_version=1;
        CREATE TABLE project(id TEXT NOT NULL);
        CREATE TABLE revision(id INTEGER PRIMARY KEY, policy TEXT NOT NULL);
        CREATE TABLE entry(rev INTEGER, ordinal INTEGER, reason INTEGER, method TEXT,
                           route TEXT, status INTEGER, duration REAL, media INTEGER, body INTEGER,
                           content TEXT, PRIMARY KEY(rev,ordinal));
        INSERT INTO revision VALUES(1,'review-v1');
    )sql");
    auto invalid = contents(path);
    QVERIFY(!a.openProject(path));
    QCOMPARE(contents(path), invalid);
    change("INSERT INTO project VALUES(lower(hex(randomblob(16))));"
           "INSERT INTO entry(rev,ordinal,reason) VALUES(1,0,1);");
    invalid = contents(path);
    QVERIFY(!a.openProject(path));
    QCOMPARE(contents(path), invalid);
    change("UPDATE entry SET ordinal=2");
    const auto valid = contents(path);
    QVERIFY(QFile::copy(path, copy));
    QVERIFY(a.openProject(path));
    QCOMPARE(model(a).snapshot().evicted, 0u);
    QCOMPARE(model(a).snapshot().skipped.size(), 1u);
    QCOMPARE(contents(path).at(63), char(mapp::Project::schema_version));
    QVERIFY(!b.openProject(copy));
    QVERIFY(b.statusBar()->currentMessage().contains("already open"));
    QCOMPARE(contents(copy), valid);
    a.closeProject();
    QVERIFY(b.openProject(copy));
    QCOMPARE(contents(copy).at(63), char(mapp::Project::schema_version));
    b.closeProject();
    change("DELETE FROM revision; DROP TABLE entry;");
    invalid = contents(path);
    QVERIFY(!a.openProject(path));
    QCOMPARE(contents(path), invalid);
}
QTEST_MAIN(ProjectTest)
#include "projects_test.moc"
