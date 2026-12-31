#include "mapp/project.hpp"
#include "privacy-markers.hpp"
#include "workspace.hpp"
#include <atomic>
#include <latch>
#include <mutex>
#include <stop_token>
#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStatusBar>
#include <QTableView>
#include <QThreadPool>
#include <QtTest>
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
bool approvedOnly(const QByteArray& data, Id allowed) {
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
void verifyRecovered(Workspace& a, Workspace& b) {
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
    QCOMPARE(previewId(a), "approved-a");
    QCOMPARE(previewId(b), "approved-b");
    QVERIFY(state(a).contains("Unassigned"));
    QVERIFY(state(b).contains("Unassigned"));
}
} // namespace

class ProjectTest : public QObject {
    Q_OBJECT
  private slots:
    void recovery();
    void errors();
    void migration();
    void staleLargeImportDoesNotCrossProjects();
};

void ProjectTest::staleLargeImportDoesNotCrossProjects() {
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
        void release() { std::call_once(released, [this] { waiting.count_down(); }); }
    } gate;
    std::latch entered{1};
    std::atomic<bool> observedStop{false};
    LargeLoader loader = [&](const QString&, std::stop_token token)
        -> std::optional<Snapshot> {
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
    workspace.openLarge("held-large-import");
    QTRY_VERIFY_WITH_TIMEOUT(entered.try_wait(), 5000);
    auto* watcher = workspace.findChild<QFutureWatcherBase*>();
    QVERIFY(watcher);
    QSignalSpy finished(watcher, &QFutureWatcherBase::finished);

    QVERIFY(workspace.openProject(pathB));
    QCOMPARE(model(workspace).revision().project, idB);
    QCOMPARE(previewId(workspace), "ice");
    const auto expectedState = state(workspace);
    const auto expectedTitle = workspace.windowTitle();
    const auto expectedStatus = workspace.statusBar()->currentMessage();
    const auto expectedVisible = workspace.findChild<QLabel*>("visibleRows")->text();
    const auto expectedFiles = QDir(dir.path()).entryList(QDir::Files | QDir::Hidden);

    gate.release();
    QVERIFY(QThreadPool::globalInstance()->waitForDone(5000));
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 2000);
    QVERIFY(observedStop.load(std::memory_order_acquire));
    QCOMPARE(state(workspace), expectedState);
    QCOMPARE(workspace.windowTitle(), expectedTitle);
    QCOMPARE(workspace.statusBar()->currentMessage(), expectedStatus);
    QCOMPARE(workspace.findChild<QLabel*>("visibleRows")->text(), expectedVisible);
    QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden), expectedFiles);
    QCOMPARE(std::get<std::int64_t>(preferences.resolve(visibleRows, idB).value), 80);
    QVERIFY(!expectedState.contains("stale"));
}

void ProjectTest::recovery() {
    Workspace a, b;
    auto root = qEnvironmentVariable("MAPP_TEST_REOPEN");
    if (!root.isEmpty()) {
        QVERIFY(b.openProject(root + "/b"));
        QVERIFY(a.openProject(root + "/a"));
        verifyRecovered(a, b);
        qInfo().noquote() << "Restart" << state(a) << state(b);
        return;
    }
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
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
    verifyRecovered(a, b);
    QCOMPARE(state(a), recovered);
    qInfo().noquote() << "Recovered B" << state(a) << state(b);
    a.closeProject();
    b.closeProject();
    QCOMPARE(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden).size(), 4);
    QVERIFY(approvedOnly(contents(pathA), Id::approved_a));
    QVERIFY(approvedOnly(contents(pathB), Id::approved_b));
    QVERIFY(!approvedOnly(contents(pathA) + bytes(Id::contamination), Id::approved_a));
    QProcess child;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("MAPP_TEST_REOPEN", dir.path());
    child.setProcessEnvironment(env);
    child.start(QCoreApplication::applicationFilePath(), {"recovery"});
    QVERIFY(child.waitForFinished());
    auto output = child.readAllStandardOutput();
    for (size_t i = 0; i < markers.size(); ++i)
        QVERIFY(!output.contains(bytes(static_cast<Id>(i))));
    QVERIFY(output.contains("Restart"));
    QVERIFY(output.contains(first.project.c_str()));
    QCOMPARE(child.exitStatus(), QProcess::NormalExit);
    QCOMPARE(child.exitCode(), 0);
    qInfo().noquote() << output;
}

void ProjectTest::errors() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Workspace a, b;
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
    Workspace a, b;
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
