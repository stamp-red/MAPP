#include "privacy-markers.hpp"
#include "workspace.hpp"
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStatusBar>
#include <QTableView>
#include <QtTest>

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
QString state(Workspace& w) {
    auto& rows = model(w);
    auto revision = rows.revision();
    return QString::fromStdString(revision.project) + " r" + QString::number(revision.number) +
           " rows=" + QString::number(rows.rowCount()) + " | " +
           w.findChild<QLabel*>("details")->text() + " | " +
           w.findChild<QPlainTextEdit*>()->toPlainText() + " | " +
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
    QCOMPARE(model(a).lookup(*model(a).at(0))->text, bytes(Id::approved_a).toStdString());
    QCOMPARE(model(b).lookup(*model(b).at(0))->text, bytes(Id::approved_b).toStdString());
    QVERIFY(state(a).contains("Unassigned"));
    QVERIFY(state(b).contains("Unassigned"));
}
} // namespace

class ProjectTest : public QObject {
    Q_OBJECT
  private slots:
    void recovery();
    void errors();
};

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
QTEST_MAIN(ProjectTest)
#include "projects_test.moc"
