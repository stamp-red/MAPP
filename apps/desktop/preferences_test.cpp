#include "workspace.hpp"
#include <QtTest>
class PreferencesTest : public QObject {
    Q_OBJECT
  private slots:
    void matrix();
    void errors();
    void search();
    void shortcuts();
    void staged();
    void drafts();
};
QTEST_MAIN(PreferencesTest)
#include "preferences_test.moc"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QHeaderView>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTableView>
#include <QToolButton>
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
#include <QAccessibilityHints>
#include <QStyleHints>
#endif
#include <functional>
using namespace desktop;

#include "../../fixtures/har-v1/privacy-markers.hpp"
#include <QLockFile>
namespace {
QByteArray contents(const QString& path) {
    QFile f(path);
    if (!f.open(QFile::ReadOnly))
        return {};
    return f.readAll();
}
QTableView* table(Workspace& w) {
    return w.findChild<QTableView*>("history");
}
void preferencesDialog(Workspace& w, const std::function<void(QDialog&)>& body) {
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    bool opened = false;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &w, [&] {
        auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        QVERIFY(d);
        opened = true;
        QTimer::singleShot(2000, d, &QDialog::reject);
        body(*d);
    });
    timer.start(40);
    QTest::keyClick(table(w), Qt::Key_Comma, Qt::ControlModifier);
    QVERIFY(opened);
}
void change(Workspace& w, Scope scope, int value) {
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    bool opened = false;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &w, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        opened = true;
        QTimer::singleShot(1200, dialog, &QDialog::reject);
        dialog->findChild<QComboBox*>("settingsScope")
            ->setCurrentIndex(scope == Scope::user ? 0 : 1);
        if (value) {
            auto* edit = dialog->findChild<QLineEdit*>("settingsValue");
            edit->setText(QString::number(value));
            dialog->findChild<QPushButton*>("settingsApply")->click();
            if (value == 9 || value == 501) {
                QVERIFY(dialog->isVisible());
                QVERIFY(dialog->findChild<QLabel*>("warning")->text().contains("whole number"));
                dialog->reject();
            }
        } else {
            dialog->findChild<QPushButton*>("settingsReset")->click();
            dialog->findChild<QPushButton*>("settingsApply")->click();
        }
    });
    timer.start(40);
    QTest::keyClick(table(w), Qt::Key_Comma, Qt::ControlModifier);
    QVERIFY(opened);
}
void check(Workspace& w, int expected, QString source) {
    auto text = w.findChild<QLabel*>("visibleRows")->text();
    QCOMPARE(text, QString("Visible rows  %1 · %2").arg(expected).arg(source));
    qInfo().noquote() << text << "row height" << table(w)->rowHeight(0);
}
void display(Workspace& w) {
    Snapshot data;
    for (size_t i = 1; i <= 260; ++i)
        data.rows.push_back({i, "GET", "Delivery", 200, 1, mapp::har::MediaType::text_plain,
                             mapp::har::BodyState::present, "same"});
    w.showSource(std::move(data), {"sample", 1}, "Delivery list");
    w.resize(1050, 700);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
}
void checkDensity(QTableView* view, int target) {
    // Window managers can cap top-level windows at the available screen height.
    // Exercise both layouts by sizing the tables inside the windows instead.
    const int minHeight = view->minimumHeight();
    const int maxHeight = view->maximumHeight();
    const int minimum =
        qMax(view->fontMetrics().height() + 6, view->verticalHeader()->minimumSectionSize());
    view->setFixedHeight(minHeight);
    QTRY_COMPARE(view->rowHeight(0), minimum);

    // At this height 40 rows have room to grow, while 80 stay at the minimum.
    const int tall = 40 * (minimum + 4);
    const int frame = view->height() - view->viewport()->height();
    view->setFixedHeight(tall + frame);
    QTRY_COMPARE(view->viewport()->height(), tall);
    QCOMPARE(view->rowHeight(0), target == 40 ? minimum + 4 : minimum);
    qInfo() << "Target" << target << "compact" << minimum << "tall" << view->rowHeight(0);
    view->setMinimumHeight(minHeight);
    view->setMaximumHeight(maxHeight);
}
} // namespace
void PreferencesTest::matrix() {
    auto root = qEnvironmentVariable("MAPP_MATRIX_DIR");
    if (root.isEmpty()) {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        // Each stage exits completely before the next process is launched.
        for (auto stage : {"start", "reverse", "normal", "clean"}) {
            QProcess process;
            const auto report = dir.filePath(QString("matrix-%1.txt").arg(stage));
            auto env = QProcessEnvironment::systemEnvironment();
            env.insert("MAPP_MATRIX_DIR", dir.path());
            env.insert("MAPP_MATRIX_STAGE", stage);
            process.setProcessEnvironment(env);
            process.setProcessChannelMode(QProcess::MergedChannels);
            process.start(QCoreApplication::applicationFilePath(), {"matrix", "-o", report + ",txt"});
            QVERIFY(process.waitForFinished());
            QFile logged(report);
            QVERIFY(logged.open(QIODevice::ReadOnly));
            auto out = logged.readAll();
            for (const auto& marker : mapp::fixtures::privacy::markers)
                QVERIFY(!out.contains(QByteArray::fromStdString(std::string(marker.bytes))));
            qInfo().noquote() << out;
            QCOMPARE(process.exitStatus(), QProcess::NormalExit);
            QCOMPARE(process.exitCode(), 0);
            QVERIFY(out.contains("matrix complete"));
        }
        return;
    }
    applyTheme();
    auto stage = qEnvironmentVariable("MAPP_MATRIX_STAGE");
    auto path = root + "/preferences.json";
    auto pathA = root + "/a/item", pathB = root + "/b/item", renamed = root + "/a/new";
    Preferences prefs(path);
    QApplication::setEffectEnabled(Qt::UI_General, true);
    Workspace a(prefs), b(prefs);
    if (stage != "start") {
        QVERIFY(std::get<bool>(prefs.resolve("appearance.reduced_motion", "").value));
        QVERIFY(!QApplication::isEffectEnabled(Qt::UI_General));
    }
    QVERIFY(prefs.warning().isEmpty());
    qInfo().noquote() << "Matrix stage" << stage;
    if (stage == "start") {
        QVERIFY(QDir(root).mkdir("a"));
        QVERIFY(QDir(root).mkdir("b"));
        QVERIFY(a.createProject(pathA));
        QVERIFY(b.createProject(pathB));
    } else if (stage == "reverse") {
        QVERIFY(QFile::rename(pathA, renamed));
        QVERIFY(b.openProject(pathB));
        QVERIFY(a.openProject(renamed));
    } else {
        QVERIFY(a.openProject(renamed));
        QVERIFY(b.openProject(pathB));
    }
    auto idA = a.windowTitle().right(32).toStdString(),
         idB = b.windowTitle().right(32).toStdString();
    QVERIFY(idA != idB);
    display(a);
    display(b);
    if (stage == "start") {
        check(a, 50, "Built-in");
        check(b, 50, "Built-in");
        change(a, Scope::project, 9);
        change(a, Scope::user, 501);
        QVERIFY(!QFile::exists(path));
        change(b, Scope::user, 60);
        check(a, 60, "User");
        check(b, 60, "User");
        change(a, Scope::project, 80);
        check(a, 80, "Project");
        check(b, 60, "User");
        change(b, Scope::user, 40);
        QVERIFY(prefs.edit("appearance.reduced_motion", Scope::user, "", true).isEmpty());
        QVERIFY(!QApplication::isEffectEnabled(Qt::UI_General));
        QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
        bool nativeContrast = false;
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        nativeContrast = qApp->styleHints()->accessibility()->contrastPreference() ==
                         Qt::ContrastPreference::HighContrast;
#endif
        if (!nativeContrast)
            QVERIFY(a.palette().base().color().lightness() < 128);
        QVERIFY(prefs.edit("appearance.high_contrast", Scope::user, "", true).isEmpty());
        if (!nativeContrast) {
            QCOMPARE(b.palette().base().color(), QColor(Qt::black));
            QCOMPARE(b.palette().text().color(), QColor(Qt::white));
        }
        QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("light")).isEmpty());
        if (!nativeContrast) {
            QCOMPARE(a.palette().base().color(), QColor(Qt::white));
            QCOMPARE(a.palette().text().color(), QColor(Qt::black));
        }
        QVERIFY(prefs.edit("appearance.high_contrast", Scope::user, "", {}).isEmpty());
        QVERIFY(prefs.edit("appearance.theme", Scope::user, "", {}).isEmpty());
        QCOMPARE(a.palette().base().color(), qApp->palette().base().color());
    }
    if (stage != "clean") {
        check(a, 80, "Project");
        check(b, 40, "User");
        checkDensity(table(a), 80);
        checkDensity(table(b), 40);
        QVERIFY(prefs.stored(visibleRows, Scope::project, idA));
        QVERIFY(!prefs.stored(visibleRows, Scope::project, idB));
        auto data = contents(path);
        QVERIFY(data.contains(idA.c_str()));
        QVERIFY(!data.contains(idB.c_str()));
        QVERIFY(!data.contains("same"));
        QVERIFY(!data.contains("item"));
        for (const auto& marker : mapp::fixtures::privacy::markers)
            QVERIFY(!data.contains(QByteArray::fromStdString(std::string(marker.bytes))));
        if (stage == "reverse" && qEnvironmentVariableIsSet("MAPP_SHOTS")) {
            auto dir = qEnvironmentVariable("MAPP_SHOTS");
            QVERIFY(a.grab(QRect(0, 0, 1050, 560)).save(dir + "/project.png"));
            QVERIFY(b.grab(QRect(0, 0, 1050, 560)).save(dir + "/user.png"));
        }
    }
    if (stage == "normal") {
        change(a, Scope::project, 0);
        check(a, 40, "User");
        check(b, 40, "User");
        change(b, Scope::user, 0);
    }
    if (stage == "clean" || stage == "normal") {
        check(a, 50, "Built-in");
        check(b, 50, "Built-in");
        QVERIFY(!contents(path).contains(visibleRows));
    }
    for (auto* w : {&a, &b}) {
        auto* rows = table(*w)->model();
        while (rows->canFetchMore({}))
            rows->fetchMore({});
        QCOMPARE(rows->rowCount(), 260);
        QCOMPARE(table(*w)->currentIndex().row(), 0);
    }
    qInfo() << "matrix complete";
}

void PreferencesTest::errors() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("preferences.json");
    const std::string id(32, 'a');
    Preferences prefs(path);
    auto set = [&](Value value) { return prefs.edit(visibleRows, Scope::user, "", value); };
    QVERIFY(set(std::int64_t{10}).isEmpty());
    QCOMPARE(std::get<std::int64_t>(prefs.resolve(visibleRows, id).value), 10);
    Preferences other(path);
    QVERIFY(set(std::int64_t{500}).isEmpty());
    auto original = contents(path);
    QVERIFY(!original.isEmpty());
    QVERIFY(!other.edit(visibleRows, Scope::user, "", std::int64_t{80}).isEmpty());
    QVERIFY(!set(std::int64_t{9}).isEmpty());
    QVERIFY(!set(std::int64_t{501}).isEmpty());
    QVERIFY(!set(false).isEmpty());
    QVERIFY(!set(std::string("60")).isEmpty());
    QVERIFY(!prefs.edit("appearance.theme", Scope::project, id, std::string("dark")).isEmpty());
    QVERIFY(!prefs.edit(visibleRows, Scope::project, "", std::int64_t{80}).isEmpty());
    QLockFile lock(path + ".lock");
    QVERIFY(lock.tryLock());
    QVERIFY(!set(std::int64_t{50}).isEmpty());
    lock.unlock();
    QCOMPARE(contents(path), original);
    QCOMPARE(std::get<std::int64_t>(prefs.resolve(visibleRows, id).value), 500);
    QCOMPARE(std::get<std::int64_t>(Preferences(path).resolve(visibleRows, id).value), 500);
    Preferences unavailable(path + "/child");
    QVERIFY(!unavailable.edit(visibleRows, Scope::user, "", std::int64_t{50}).isEmpty());
    QCOMPARE(unavailable.resolve(visibleRows, id).source, Source::builtin);
    QCOMPARE(contents(path), original);
    for (
        QByteArray bytes :
        {"{", R"({"schema":3,"values":{}})",
         R"({"schema":2,"values":{"user":{"tables.visible_rows":"50"}}})",
         R"({"schema":2,"values":{"user":{"tables.visible_rows":40},"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa":{"tables.visible_rows":999}}})"}) {
        QFile f(path);
        QVERIFY(f.open(QFile::WriteOnly));
        QCOMPARE(f.write(bytes), bytes.size());
        f.close();
        Preferences rejected(path);
        QVERIFY(!rejected.warning().isEmpty());
        QVERIFY(!rejected.edit(visibleRows, Scope::user, "", std::int64_t{60}).isEmpty());
        QCOMPARE(contents(path), bytes);
        QCOMPARE(rejected.resolve(visibleRows, id).source,
                 bytes.contains("999") ? Source::user : Source::builtin);
    }
}

void PreferencesTest::shortcuts() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto inherited = qEnvironmentVariable("MAPP_SHORTCUT_TEST");
    const auto path = inherited.isEmpty() ? dir.filePath("preferences.json") : inherited;
    Preferences prefs(path);
    Workspace w(prefs);
    const auto action = [](Workspace& window, QString name) -> QAction* {
        for (auto* menu : window.findChildren<QMenu*>())
            for (auto* item : menu->actions())
                if (item->text() == name)
                    return item;
        return nullptr;
    };
    auto* delivery = action(w, "Open delivery example");
    auto* editor = action(w, "Keyboard shortcuts…");
    auto* closeProject = action(w, "Close project");
    QVERIFY(delivery && editor && closeProject);
    const auto original = QKeySequence("Ctrl+D");
    const auto custom = QKeySequence("Ctrl+Shift+Y");
    auto activate = [&] {
        w.show();
        w.activateWindow();
        table(w)->setFocus();
        QVERIFY(QTest::qWaitForWindowActive(&w));
    };
    auto palette = [&](QString query, QString key) {
        activate();
        bool observed = false;
        QTimer timer;
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, &w, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            QTimer::singleShot(2000, dialog, &QDialog::reject);
            auto* list = dialog->findChild<QListWidget*>();
            auto* search = dialog->findChild<QLineEdit*>();
            QVERIFY(list && search);
            QTest::keyClicks(search, query);
            QCOMPARE(list->count(), key.isEmpty() ? 0 : 1);
            if (!key.isEmpty())
                QVERIFY(list->item(0)->text().endsWith(key));
            observed = true;
            QTest::keyClick(search, Qt::Key_Escape);
        });
        timer.start(50);
        QTest::keyClick(table(w), Qt::Key_K, Qt::ControlModifier);
        QTRY_VERIFY(observed);
        QTRY_VERIFY(w.isActiveWindow());
    };
    const auto edit = [&](const std::function<void(QDialog&)>& test) {
        activate();
        bool observed = false;
        QTimer timer;
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, &w, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            QTimer::singleShot(5000, dialog, &QDialog::reject);
            QCOMPARE(dialog->objectName(), "shortcutEditor");
            observed = true;
            test(*dialog);
        });
        timer.start(50);
        editor->trigger();
        QVERIFY(observed);
    };
    const auto apply = [](QDialog& dialog) {
        return dialog.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Apply);
    };
    const auto reset = [](QDialog& dialog) {
        for (auto* button : dialog.findChildren<QPushButton*>())
            if (button->text() == "Reset all") {
                button->click();
                return;
            }
        QFAIL("Missing reset");
    };
    if (!inherited.isEmpty()) {
        QCOMPARE(delivery->shortcut(), custom);
        palette("Open delivery", custom.toString());
        QTest::keySequence(table(w), original);
        QCOMPARE(table(w)->model()->rowCount(), 0);
        QTest::keySequence(table(w), custom);
        QCOMPARE(table(w)->model()->rowCount(), 2);
        edit([&](QDialog& dialog) {
            reset(dialog);
            QVERIFY(apply(dialog)->isEnabled());
            apply(dialog)->click();
        });
        QCOMPARE(delivery->shortcut(), original);
        palette("Open delivery", original.toString());
        return;
    }
    QCOMPARE(delivery->shortcut(), original);
    QVERIFY(!closeProject->isEnabled());
    palette("Close project", {});
    palette("New comparison tab", {});
    palette("Search text", "Ctrl+Alt+F");
    palette("Commit text pair", {});
    palette("Save comparison snapshot", {});
    QVERIFY(w.createProject(dir.filePath("sample.db")));
    QVERIFY(closeProject->isEnabled());
    palette("Close project", "Ctrl+W");
    palette("New comparison tab", "Ctrl+Alt+T");
    palette("Commit text pair", "Ctrl+Alt+S");
    palette("Save comparison snapshot", "Ctrl+Alt+N");
    w.closeProject();

    Workspace other(prefs);
    auto* otherDelivery = action(other, "Open delivery example");
    QVERIFY(otherDelivery);
    edit([&](QDialog& dialog) {
        auto* choice = dialog.findChild<QComboBox*>();
        auto* sequence = dialog.findChild<QKeySequenceEdit*>();
        auto* status = dialog.findChild<QLabel*>("shortcutStatus");
        QVERIFY(choice && sequence && status);
        choice->setCurrentIndex(choice->findData("file.delivery"));
        QCOMPARE(sequence->keySequence(), original);
        QTest::keyClick(choice, Qt::Key_Tab);
        QVERIFY(sequence->hasFocus());
        QTest::keySequence(sequence, QKeySequence("Ctrl+F"));
        QTRY_VERIFY(status->text().contains("Filter history"));
        QVERIFY(!apply(dialog)->isEnabled());
        dialog.findChild<QPushButton*>("clearBinding")->click();
        QVERIFY(sequence->keySequence().isEmpty());
        QVERIFY(apply(dialog)->isEnabled());
        sequence->setKeySequence(QKeySequence("Ctrl+="));
        QVERIFY(status->text().contains("Zoom in"));
        sequence->setKeySequence(QKeySequence("Ctrl+W"));
        QVERIFY(status->text().contains("Close project"));
        sequence->setKeySequence(QKeySequence("Ctrl+Alt+T"));
        QVERIFY(status->text().contains("New comparison tab"));
        sequence->setKeySequence(QKeySequence("Y"));
        QVERIFY(!apply(dialog)->isEnabled());
        QTest::keySequence(sequence, custom);
        QTRY_VERIFY(apply(dialog)->isEnabled());
        QCOMPARE(delivery->shortcut(), original);
        QVERIFY(!QFile::exists(prefs.shortcutPath()));
        if (const auto folder = qEnvironmentVariable("MAPP_SHOTS"); !folder.isEmpty())
            QVERIFY(dialog.grab().save(folder + "/shortcuts.png"));
        for (int i = 0; i < 10 && !apply(dialog)->hasFocus(); ++i)
            QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
        QVERIFY(apply(dialog)->hasFocus());
        QTest::keyClick(apply(dialog), Qt::Key_Space);
    });
    QCOMPARE(delivery->shortcut(), custom);
    QCOMPARE(otherDelivery->shortcut(), custom);
    QVERIFY(w.findChild<QLabel*>("emptyHistory")->text().contains(custom.toString()));
    QToolButton* shortcutButton = nullptr;
    for (auto* button : w.findChildren<QToolButton*>())
        if (button->defaultAction() == delivery)
            shortcutButton = button;
    QVERIFY(shortcutButton && shortcutButton->text().contains(custom.toString()));
    QVERIFY(prefs.isStoragePath(prefs.shortcutPath()));
    QVERIFY(prefs.isStoragePath(prefs.shortcutPath() + ".lock"));
    const auto before = contents(prefs.shortcutPath());
    QVERIFY(before.contains("file.delivery"));
    QVERIFY(!before.contains("sample.db"));
    edit([&](QDialog& dialog) {
        reset(dialog);
        dialog.reject();
    });
    QCOMPARE(delivery->shortcut(), custom);
    QCOMPARE(contents(prefs.shortcutPath()), before);

    QProcess child;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert("MAPP_SHORTCUT_TEST", path);
    child.setProcessEnvironment(environment);
    child.start(QCoreApplication::applicationFilePath(), {"shortcuts"});
    QVERIFY(child.waitForFinished());
    QCOMPARE(child.exitStatus(), QProcess::NormalExit);
    QVERIFY2(child.exitCode() == 0, child.readAllStandardOutput().constData());
    // A window holding the older file must not overwrite the child's reset.
    edit([&](QDialog& dialog) {
        reset(dialog);
        apply(dialog)->click();
        QVERIFY(dialog.findChild<QLabel*>("shortcutStatus")->text().contains("changed on disk"));
        dialog.reject();
    });
    Preferences reopened(path);
    Workspace restarted(reopened);
    QCOMPARE(action(restarted, "Open delivery example")->shortcut(), original);

    QFile file(prefs.shortcutPath());
    const QByteArray invalid = R"({"schema":1,"bindings":{"file.delivery":"Ctrl+F"}})";
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(invalid), invalid.size());
    file.close();
    Preferences conflicting(path);
    Workspace fallback(conflicting);
    QCOMPARE(action(fallback, "Open delivery example")->shortcut(), original);
    QVERIFY(fallback.statusBar()->currentMessage().contains("Using defaults"));
    QCOMPARE(contents(prefs.shortcutPath()), invalid);
}

void PreferencesTest::search() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("preferences.json");
    Preferences prefs(path);
    Workspace w(prefs);
    QVERIFY(w.createProject(dir.filePath("sample")));
    const auto id = w.windowTitle().right(32).toStdString();
    QVERIFY(prefs.edit("appearance.high_contrast", Scope::user, "", true).isEmpty());
    QVERIFY(prefs.edit(visibleRows, Scope::user, "", std::int64_t{60}).isEmpty());
    // An explicit override counts even when it equals the built-in default.
    QVERIFY(prefs.edit("project.history_default_rows", Scope::project, id, std::int64_t{1024})
                .isEmpty());
    const auto before = contents(path);
    display(w);
    preferencesDialog(w, [&](QDialog& d) {
        auto* search = d.findChild<QLineEdit*>("settingsSearch");
        auto* scope = d.findChild<QComboBox*>("settingsScope");
        auto* categories = d.findChild<QComboBox*>("settingsCategory");
        auto* modified = d.findChild<QCheckBox*>("settingsModified");
        auto* keys = d.findChild<QComboBox*>("settingsKey");
        auto* edit = d.findChild<QLineEdit*>("settingsValue");
        auto* reset = d.findChild<QPushButton*>("settingsReset");
        QVERIFY(search && scope && categories && modified && keys && edit && reset);
        QVERIFY(search->hasFocus());
        QCOMPARE(keys->currentData().toString(), visibleRows);
        QTest::keyClick(search, Qt::Key_Return);
        QTest::keyClick(keys, Qt::Key_Home);
        QCOMPARE(keys->currentData().toString(), "appearance.high_contrast");
        QTest::keySequence(keys, QKeySequence::Find);
        QTest::keyClicks(search, "Reduced motion");
        QCOMPARE(keys->count(), 1);
        QCOMPARE(keys->currentData().toString(), "appearance.reduced_motion");
        QVERIFY(keys->currentText().contains("false (Built-in)"));
        QTest::keyClick(search, Qt::Key_Return);
        QVERIFY(keys->hasFocus());
        QTest::keySequence(keys, QKeySequence::Find);
        QVERIFY(search->hasFocus());
        QTest::keyClicks(search, " ANIMATION ");
        QCOMPARE(keys->count(), 1);
        QCOMPARE(keys->currentData().toString(), "appearance.reduced_motion");
        QTest::keySequence(search, QKeySequence::SelectAll);
        QTest::keyClicks(search, "accessibility");
        QCOMPARE(keys->count(), 2);
        QTest::keyClick(search, Qt::Key_Return);
        QTest::keyClick(keys, Qt::Key_End);
        QCOMPARE(keys->currentData().toString(), "appearance.reduced_motion");
        QTest::keySequence(keys, QKeySequence::Find);
        QTest::keyClick(search, Qt::Key_Backspace);
        QCOMPARE(keys->currentData().toString(), "appearance.high_contrast");
        QVERIFY(keys->currentText().contains("true (User)"));
        QTest::keyClick(search, Qt::Key_Tab);
        QVERIFY(scope->hasFocus());
        QTest::keyClick(scope, Qt::Key_Down);
        QCOMPARE(scope->currentText(), "Project");
        QCOMPARE(keys->currentData().toString(), visibleRows);
        QVERIFY(keys->currentText().contains("60 (User)"));
        QVERIFY(categories->findText("Appearance") < 0);
        QTest::keyClick(scope, Qt::Key_Tab);
        QVERIFY(categories->hasFocus());
        QTest::keyClick(categories, Qt::Key_End);
        QCOMPARE(categories->currentText(), "Tables");
        QCOMPARE(keys->count(), 2);
        QTest::keyClick(categories, Qt::Key_Home);
        QTest::keyClick(categories, Qt::Key_Tab);
        QVERIFY(modified->hasFocus());
        QTest::keyClick(modified, Qt::Key_Space);
        QCOMPARE(keys->count(), 1);
        QCOMPARE(keys->currentData().toString(), "project.history_default_rows");
        QVERIFY(keys->currentText().contains("1024 (Project)"));
        if (qEnvironmentVariableIsSet("MAPP_SHOTS"))
            QVERIFY(d.grab().save(qEnvironmentVariable("MAPP_SHOTS") + "/preferences.png"));
        edit->setText("invalid");
        QVERIFY(!search->isEnabled() && !categories->isEnabled() && !modified->isEnabled());
        reset->click();
        QCOMPARE(keys->count(), 0);
        QVERIFY(edit->text().isEmpty() && !edit->isEnabled() && !reset->isEnabled());
        QVERIFY(search->isEnabled() && categories->isEnabled() && modified->isEnabled());
        QTest::keyClick(modified, Qt::Key_Space);
        QTest::keySequence(modified, QKeySequence::Find);
        QTest::keyClicks(search, "row density");
        QCOMPARE(keys->currentData().toString(), visibleRows);
        edit->setText("70");
        QVERIFY(keys->currentText().contains("70 (Project)"));
        auto* guide = d.findChild<QPushButton*>("openStorageGuide");
        QVERIFY(guide && guide->isEnabled());
        QTest::keyClick(guide, Qt::Key_Space);
        auto* reader = QApplication::activeModalWidget();
        QVERIFY(reader && reader->objectName() == "storageGuide");
        QTest::keyClick(reader, Qt::Key_Escape);
        QTRY_COMPARE(QApplication::activeModalWidget(), &d);
        QVERIFY(keys->currentText().contains("70 (Project)"));
        QCOMPARE(contents(path), before);
        QTest::keyClick(modified, Qt::Key_Space);
        QCOMPARE(keys->count(), 1);
        QCOMPARE(keys->currentData().toString(), visibleRows);
        d.reject();
    });
    QCOMPARE(contents(path), before);
}

void PreferencesTest::staged() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("preferences.json");
    Preferences prefs(path);
    Workspace a(prefs), b(prefs);
    QVERIFY(a.createProject(dir.filePath("a")));
    QVERIFY(b.createProject(dir.filePath("b")));
    const auto idA = a.windowTitle().right(32).toStdString();
    const auto idB = b.windowTitle().right(32).toStdString();
    QVERIFY(idA != idB);
    QVERIFY(prefs.edit(visibleRows, Scope::user, "", std::int64_t{60}).isEmpty());
    QVERIFY(prefs.edit(visibleRows, Scope::project, idA, std::int64_t{80}).isEmpty());
    QVERIFY(prefs.edit(visibleRows, Scope::project, idB, std::int64_t{90}).isEmpty());
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    QVERIFY(prefs.edit("appearance.high_contrast", Scope::user, "", true).isEmpty());
    QVERIFY(prefs.edit("project.history_default_rows", Scope::project, idB, std::int64_t{777})
                .isEmpty());
    display(a);
    display(b);
    check(a, 80, "Project");
    check(b, 90, "Project");
    QSignalSpy changes(&prefs, &Preferences::changed);
    QVERIFY(changes.isValid());
    const auto choose = [&](QDialog& d, Scope layer, const char* key) {
        auto* scope = d.findChild<QComboBox*>("settingsScope");
        auto* keys = d.findChild<QComboBox*>("settingsKey");
        QVERIFY(scope);
        QVERIFY(keys);
        scope->setCurrentIndex(layer == Scope::user ? 0 : 1);
        const int index = keys->findData(QString::fromLatin1(key));
        QVERIFY(index >= 0);
        keys->setCurrentIndex(index);
    };
    const auto unchanged = [&](const QByteArray& bytes, qsizetype changeCount) {
        QCOMPARE(contents(path), bytes);
        QCOMPARE(changes.size(), changeCount);
    };
    const auto finish = [&](QDialog& d, bool apply) {
        if (apply) {
            auto* button = d.findChild<QPushButton*>("settingsApply");
            QVERIFY(button);
            QVERIFY(button->isEnabled());
            button->click();
        } else {
            auto* buttons = d.findChild<QDialogButtonBox*>();
            QVERIFY(buttons);
            auto* cancel = buttons->button(QDialogButtonBox::Cancel);
            QVERIFY(cancel);
            cancel->click();
        }
    };
    for (bool apply : {false, true}) {
        const auto before = contents(path);
        const auto changeCount = changes.size();
        preferencesDialog(a, [&](QDialog& d) {
            choose(d, Scope::user, visibleRows);
            auto* edit = d.findChild<QLineEdit*>("settingsValue");
            QVERIFY(edit);
            edit->setText("63");
            unchanged(before, changeCount);
            QVERIFY(prefs.stored(visibleRows, Scope::user, "") == Value{std::int64_t{60}});
            finish(d, apply);
        });
        if (!apply)
            unchanged(before, changeCount);
        else
            QCOMPARE(changes.size(), changeCount + 1);
    }
    QVERIFY(prefs.stored(visibleRows, Scope::user, "") == Value{std::int64_t{63}});
    check(a, 80, "Project");
    check(b, 90, "Project");
    for (bool apply : {false, true}) {
        const auto before = contents(path);
        const auto changeCount = changes.size();
        preferencesDialog(a, [&](QDialog& d) {
            choose(d, Scope::project, visibleRows);
            auto* reset = d.findChild<QPushButton*>("settingsReset");
            auto* preview = d.findChild<QLabel*>("settingsPreview");
            QVERIFY(reset);
            QVERIFY(preview);
            QVERIFY(reset->isEnabled());
            reset->click();
            QVERIFY(preview->text().contains("80"));
            QVERIFY(preview->text().contains("63"));
            QVERIFY(preview->text().contains("Project"));
            QVERIFY(preview->text().contains("User"));
            unchanged(before, changeCount);
            QVERIFY(prefs.stored(visibleRows, Scope::project, idA) == Value{std::int64_t{80}});
            finish(d, apply);
        });
        if (!apply) {
            unchanged(before, changeCount);
            check(a, 80, "Project");
        } else {
            QCOMPARE(changes.size(), changeCount + 1);
            QVERIFY(!prefs.stored(visibleRows, Scope::project, idA));
            check(a, 63, "User");
        }
        check(b, 90, "Project");
    }
    for (bool apply : {false, true}) {
        const auto before = contents(path);
        const auto changeCount = changes.size();
        preferencesDialog(a, [&](QDialog& d) {
            choose(d, Scope::user, "appearance.theme");
            auto* reset = d.findChild<QPushButton*>("settingsResetCategory");
            auto* preview = d.findChild<QLabel*>("settingsPreview");
            QVERIFY(reset);
            QVERIFY(preview);
            QVERIFY(reset->isEnabled());
            reset->click();
            QVERIFY(preview->text().contains("dark"));
            QVERIFY(preview->text().contains("system"));
            QVERIFY(preview->text().contains("true", Qt::CaseInsensitive));
            QVERIFY(preview->text().contains("false", Qt::CaseInsensitive));
            unchanged(before, changeCount);
            QVERIFY(prefs.stored("appearance.theme", Scope::user, "") ==
                    Value{std::string("dark")});
            QVERIFY(prefs.stored("appearance.high_contrast", Scope::user, "") == Value{true});
            finish(d, apply);
        });
        if (!apply)
            unchanged(before, changeCount);
        else
            QCOMPARE(changes.size(), changeCount + 1);
    }
    QVERIFY(!prefs.stored("appearance.theme", Scope::user, ""));
    QVERIFY(!prefs.stored("appearance.high_contrast", Scope::user, ""));
    QVERIFY(prefs.resolve("appearance.theme", idA).value == Value{std::string("system")});
    QVERIFY(prefs.resolve("appearance.high_contrast", idB).value == Value{false});
    QVERIFY(prefs.stored(visibleRows, Scope::user, "") == Value{std::int64_t{63}});
    check(a, 63, "User");
    check(b, 90, "Project");
    const auto before = contents(path);
    const auto changeCount = changes.size();
    preferencesDialog(a, [&](QDialog& d) {
        choose(d, Scope::user, visibleRows);
        auto* reset = d.findChild<QPushButton*>("settingsResetCategory");
        auto* preview = d.findChild<QLabel*>("settingsPreview");
        QVERIFY(reset);
        QVERIFY(preview);
        QVERIFY(reset->isEnabled());
        reset->click();
        QVERIFY(preview->text().contains("63"));
        QVERIFY(preview->text().contains("50"));
        QVERIFY(preview->text().contains("User"));
        QVERIFY(preview->text().contains("Built-in"));
        unchanged(before, changeCount);
        finish(d, true);
    });
    QCOMPARE(changes.size(), changeCount + 1);
    check(a, 50, "Built-in");
    check(b, 90, "Project");
    // Several staged edits survive scope switches; Escape and close discard
    // the entire draft rather than persisting the valid earlier edits.
    for (bool close : {false, true}) {
        const auto bytes = contents(path);
        const auto count = changes.size();
        preferencesDialog(a, [&](QDialog& d) {
            choose(d, Scope::user, "shortcuts.keymap");
            auto* edit = d.findChild<QLineEdit*>("settingsValue");
            edit->setText("vim");
            choose(d, Scope::project, "project.history_default_rows");
            edit->setText("500");
            choose(d, Scope::user, "shortcuts.keymap");
            QCOMPARE(edit->text(), "vim");
            auto* preview = d.findChild<QLabel*>("settingsPreview");
            QVERIFY(preview->text().contains("vim"));
            QVERIFY(preview->text().contains("500"));
            unchanged(bytes, count);
            if (close)
                d.close();
            else
                QTest::keyClick(&d, Qt::Key_Escape);
        });
        unchanged(bytes, count);
        QVERIFY(!prefs.stored("shortcuts.keymap", Scope::user, ""));
        QVERIFY(!prefs.stored("project.history_default_rows", Scope::project, idA));
    }
    {
        const auto bytes = contents(path);
        const auto count = changes.size();
        preferencesDialog(a, [&](QDialog& d) {
            choose(d, Scope::user, "shortcuts.keymap");
            auto* edit = d.findChild<QLineEdit*>("settingsValue");
            edit->setText("vim");
            choose(d, Scope::project, "project.history_default_rows");
            edit->setText("500");
            unchanged(bytes, count);
            finish(d, true);
        });
        QCOMPARE(changes.size(), count + 1);
        QVERIFY(prefs.stored("shortcuts.keymap", Scope::user, "") == Value{std::string("vim")});
        QVERIFY(prefs.stored("project.history_default_rows", Scope::project, idA) ==
                Value{std::int64_t{500}});
    }
    Preferences reopened(path);
    QVERIFY(reopened.warning().isEmpty());
    QVERIFY(!reopened.stored(visibleRows, Scope::user, ""));
    QVERIFY(!reopened.stored(visibleRows, Scope::project, idA));
    QVERIFY(!reopened.stored("appearance.theme", Scope::user, ""));
    QVERIFY(!reopened.stored("appearance.high_contrast", Scope::user, ""));
    QVERIFY(reopened.stored("shortcuts.keymap", Scope::user, "") == Value{std::string("vim")});
    QVERIFY(reopened.stored("project.history_default_rows", Scope::project, idA) ==
            Value{std::int64_t{500}});
    QVERIFY(reopened.stored(visibleRows, Scope::project, idB) == Value{std::int64_t{90}});
    QVERIFY(reopened.stored("project.history_default_rows", Scope::project, idB) ==
            Value{std::int64_t{777}});
}

void PreferencesTest::drafts() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("preferences.json");
    const std::string a(32, 'a'), b(32, 'b');
    Preferences prefs(path);
    QSignalSpy changes(&prefs, &Preferences::changed);
    {
        auto draft = prefs.begin(a);
        QVERIFY(prefs.stage(draft, visibleRows, Scope::user, std::int64_t{80}).isEmpty());
        QVERIFY(!QFile::exists(path));
    }
    QVERIFY(!QFile::exists(path));
    QCOMPARE(changes.size(), 0);
    QVERIFY(prefs.apply(prefs.begin(a)).isEmpty());
    QVERIFY(!QFile::exists(path));
    auto draft = prefs.begin(a);
    QVERIFY(prefs.stage(draft, visibleRows, Scope::user, std::int64_t{80}).isEmpty());
    QVERIFY(prefs.stage(draft, visibleRows, Scope::project, std::int64_t{80}).isEmpty());
    QVERIFY(prefs.stage(draft, "appearance.theme", Scope::user, std::string("dark")).isEmpty());
    QVERIFY(
        !prefs.stage(draft, "appearance.theme", Scope::project, std::string("light")).isEmpty());
    QCOMPARE(prefs.resolve(draft, visibleRows, Scope::project).source, Source::project);
    QVERIFY(!QFile::exists(path));
    QVERIFY(prefs.apply(draft).isEmpty());
    QCOMPARE(changes.size(), 1);
    const auto committed = contents(path);
    QVERIFY(!committed.isEmpty());

    // Same value, different source. Reset reveals the live inherited value,
    // rather than installing a duplicate explicit project setting.
    auto reset = prefs.begin(a);
    QVERIFY(prefs.stage(reset, visibleRows, Scope::project, {}).isEmpty());
    QCOMPARE(prefs.resolve(reset, visibleRows, Scope::project, true).source, Source::project);
    QCOMPARE(prefs.resolve(reset, visibleRows, Scope::project).source, Source::user);
    QVERIFY(prefs.resolve(reset, visibleRows, Scope::project, true).value ==
            prefs.resolve(reset, visibleRows, Scope::project).value);
    QCOMPARE(contents(path), committed);
    QLockFile lock(path + ".lock");
    QVERIFY(lock.tryLock());
    QVERIFY(!prefs.apply(reset).isEmpty());
    lock.unlock();
    QCOMPARE(contents(path), committed);
    QCOMPARE(changes.size(), 1);
    QVERIFY(prefs.stored(visibleRows, Scope::project, a));
    QVERIFY(prefs.apply(reset).isEmpty());
    QCOMPARE(changes.size(), 2);
    QVERIFY(!prefs.stored(visibleRows, Scope::project, a));

    // Same process change invalidates stale previews without overwriting it.
    auto stale = prefs.begin(a);
    QVERIFY(prefs.stage(stale, visibleRows, Scope::user, {}).isEmpty());
    QVERIFY(prefs.edit(visibleRows, Scope::project, b, std::int64_t{100}).isEmpty());
    auto updated = contents(path);
    QVERIFY(!prefs.apply(stale).isEmpty());
    QCOMPARE(contents(path), updated);
    QCOMPARE(changes.size(), 3);
    QVERIFY(prefs.stored(visibleRows, Scope::project, b) == Value{std::int64_t{100}});

    // A separate process/store's change is also detected under the existing lock.
    auto diskStale = prefs.begin(a);
    QVERIFY(prefs.stage(diskStale, visibleRows, Scope::user, {}).isEmpty());
    Preferences other(path);
    QVERIFY(other.edit("appearance.theme", Scope::user, "", std::string("light")).isEmpty());
    updated = contents(path);
    QVERIFY(!prefs.apply(diskStale).isEmpty());
    QCOMPARE(contents(path), updated);
    QCOMPARE(changes.size(), 3);
    QVERIFY(prefs.stored(visibleRows, Scope::user, "") == Value{std::int64_t{80}});
}
