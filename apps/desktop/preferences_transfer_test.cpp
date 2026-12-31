#include "mapp/history_layout.hpp"
#include "mapp/project.hpp"
#include "portable_preferences.hpp"
#include "preference_transfer_dialog.hpp"
#include "workspace.hpp"
#include <QAction>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QLockFile>
#include <QProcess>
#include <QPushButton>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>
#include <algorithm>
#include <functional>
using namespace desktop;
namespace {
using C = mapp::HistoryColumn;
constexpr auto theme = "appearance.theme";
constexpr auto sourceMarker = "SYNTHETIC_PRIVATE_PROJECT_CONTENT";
constexpr auto pathMarker = "SYNTHETIC_PRIVATE_SOURCE_PATH";
const mapp::HistoryLayout layout{{{C::ordinal, 74, true, false},
                                  {C::duration, 230, true, false},
                                  {C::route, 155, true, true},
                                  {C::text, 100, false, false},
                                  {C::method, 120, true, false},
                                  {C::status, 80, false, false},
                                  {C::start, 220, true, false}},
                                 {{C::route, false}, {C::start, true}}};
const std::string layoutBytes = mapp::encode_history_layout(layout);
std::string oldLayout() {
    auto old = mapp::default_history_layout();
    old.columns[1].width = 177;
    return mapp::encode_history_layout(old);
}
QByteArray contents(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
void write(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), bytes.size());
}
QJsonArray expectedEnvelope() {
    return QJsonArray{
        QString("mapp-preferences"), 1,
        QJsonArray{QJsonArray{QString(theme), QString("dark")},
                   QJsonArray{QString(historyLayout), QString::fromStdString(layoutBytes)}}};
}
QByteArray bundle() {
    return QJsonDocument(expectedEnvelope()).toJson(QJsonDocument::Compact);
}
void makeProject(const QString& path, std::string& id) {
    using namespace mapp::har;
    mapp::Project p(QFile(path).filesystemFileName());
    id = p.id();
    desktop::Snapshot snapshot;
    for (int n = 1; n <= 3; ++n) {
        mapp::har::Record row{size_t(n),
                              "GET",
                              n == 1 ? "beta" : "alpha",
                              200,
                              12,
                              MediaType::text_plain,
                              BodyState::present,
                              std::string(sourceMarker) + std::to_string(n)};
        if (n != 1)
            row.timing.emplace().start =
                parse_start_time(n == 2 ? "2024-01-01T00:00:01Z" : "2024-01-01T00:00:02Z");
        snapshot.route_ordinals[row.route].push_back(row.ordinal);
        snapshot.rows.push_back(std::move(row));
    }
    QVERIFY(p.save(snapshot));
}
void seedSource(Preferences& prefs, const std::string& project) {
    QVERIFY(mapp::parse_history_layout(layoutBytes) == layout);
    QVERIFY(prefs.edit(theme, Scope::user, "", std::string("dark")).isEmpty());
    QVERIFY(prefs.edit(historyLayout, Scope::user, "", layoutBytes).isEmpty());
    QVERIFY(prefs.edit(visibleRows, Scope::user, "", std::int64_t{64}).isEmpty());
    QVERIFY(prefs.edit("appearance.high_contrast", Scope::user, "", true).isEmpty());
    QVERIFY(prefs.edit("shortcuts.keymap", Scope::user, "", std::string("vim")).isEmpty());
    QVERIFY(prefs.edit(historyLayout, Scope::project, project, oldLayout()).isEmpty());
    QVERIFY(prefs.edit("project.history_default_rows", Scope::project, project, std::int64_t{777})
                .isEmpty());
}
void show(Workspace& w) {
    w.resize(1050, 700);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
}
int rowFor(QTableWidget& table, const char* key) {
    for (int row = 0; row < table.rowCount(); ++row)
        if (auto* item = table.item(row, 0); item && item->data(Qt::UserRole).toString() == key)
            return row;
    return -1;
}
void selectExport(QDialog& d, const std::vector<const char*>& keys) {
    auto* table = d.findChild<QTableWidget*>("transferEntries");
    auto* apply = d.findChild<QPushButton*>("transferApply");
    QVERIFY(table);
    QVERIFY(apply);
    QVERIFY(!apply->isEnabled());
    for (int row = 0; row < table->rowCount(); ++row)
        if (auto* item = table->item(row, 0); item && (item->flags() & Qt::ItemIsUserCheckable))
            QCOMPARE(item->checkState(), Qt::Unchecked);
    for (const auto* key : keys) {
        const int row = rowFor(*table, key);
        QVERIFY(row >= 0);
        auto* item = table->item(row, 0);
        QVERIFY(item->flags() & Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Checked);
    }
}
void click(QDialog& d, const char* name) {
    auto* button = d.findChild<QPushButton*>(name);
    QVERIFY(button);
    QVERIFY(button->isEnabled());
    button->click();
}
// Real menu action, real non-native file chooser, real transfer modal.
void action(Workspace& w, const char* name, const QString& path, const char* label,
            const std::function<void(QDialog&)>& inspect) {
    auto* entry = w.findChild<QAction*>(name);
    QVERIFY(entry);
    bool chose = false, opened = false;
    int chooserTicks = 0;
    int ticks = 0;
    QTimer timer;
    timer.setInterval(30);
    QObject::connect(&timer, &QTimer::timeout, &w, [&] {
        auto* current = QApplication::activeModalWidget();
        if (++ticks > 130) {
            if (auto* dialog = qobject_cast<QDialog*>(current))
                dialog->reject();
            return;
        }
        if (auto* chooser = qobject_cast<QFileDialog*>(current); chooser) {
            if (!chose) {
                chose = true;
                chooser->setDirectory(QFileInfo(path).absolutePath());
                chooserTicks = 0;
            } else if (++chooserTicks == 3) {
                auto* edit = chooser->findChild<QLineEdit*>("fileNameEdit");
                QVERIFY(edit);
                edit->setText(QFileInfo(path).fileName());
            } else if (chooserTicks >= 5) {
                auto* buttons = chooser->findChild<QDialogButtonBox*>();
                QVERIFY(buttons);
                const auto mode = chooser->acceptMode();
                auto* accept =
                    buttons->button(mode == QFileDialog::AcceptSave ? QDialogButtonBox::Save
                                                                    : QDialogButtonBox::Open);
                QVERIFY(accept);
                if (accept->isEnabled())
                    accept->click();
            }
            return;
        }
        auto* dialog = qobject_cast<QDialog*>(current);
        if (!dialog || dialog->objectName() != label || opened)
            return;
        opened = true;
        timer.stop();
        QTimer::singleShot(2000, dialog, &QDialog::reject);
        inspect(*dialog);
    });
    timer.start();
    entry->trigger();
    timer.stop();
    QVERIFY(chose);
    QVERIFY(opened);
}
void modal(Workspace& w, const char* name, const std::function<void(QDialog&)>& inspect,
           const std::function<bool()>& open, bool accepted) {
    QTimer timer;
    timer.setSingleShot(true);
    bool opened = false;
    QObject::connect(&timer, &QTimer::timeout, &w, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        QVERIFY(dialog);
        QTimer::singleShot(2000, dialog, &QDialog::reject);
        QCOMPARE(dialog->objectName(), QString(name));
        opened = true;
        inspect(*dialog);
    });
    timer.start(40);
    QCOMPARE(open(), accepted);
    QVERIFY(opened);
}
void inspectImport(QDialog& d, bool conflict) {
    auto* table = d.findChild<QTableWidget*>("transferEntries");
    auto* summary = d.findChild<QLabel*>("transferStatus");
    QVERIFY(table);
    QVERIFY(summary);
    QCOMPARE(table->rowCount(), 2);
    QVERIFY(summary->text().contains(conflict ? "2 replacement" : "0 replacement"));
    QVERIFY(summary->text().contains("User"));
    const int t = rowFor(*table, theme), l = rowFor(*table, historyLayout);
    QVERIFY(t >= 0);
    QVERIFY(l >= 0);
    QVERIFY(
        table->item(t, 1)->text().contains(conflict ? "light" : "Inherited", Qt::CaseInsensitive));
    QVERIFY(table->item(t, 2)->text().contains("dark", Qt::CaseInsensitive));
    QVERIFY(table->item(t, 3)->text().contains(conflict ? "light" : "system", Qt::CaseInsensitive));
    QVERIFY(table->item(t, 4)->text().contains("dark", Qt::CaseInsensitive));
    QVERIFY(table->item(t, 4)->text().contains("User", Qt::CaseInsensitive));
    for (int row : {t, l}) {
        QVERIFY(table->item(row, 6)->text().contains(conflict ? "Replace" : "Create",
                                                     Qt::CaseInsensitive));
        QVERIFY(table->item(row, 4)->text().contains("User", Qt::CaseInsensitive));
    }
    QVERIFY(table->item(l, 1)->text() != table->item(l, 2)->text());
}
void checkCleanPreview(Preferences& prefs, const QByteArray& data) {
    auto result = previewPortablePreferences(prefs, data, Scope::user, "");
    auto* preview = std::get_if<PortableImportPreview>(&result);
    QVERIFY(preview);
    QCOMPARE(preview->destination, Scope::user);
    QCOMPARE(preview->changes.size(), size_t{2});
    for (const auto& change : preview->changes) {
        QVERIFY(!change.beforeStored);
        QVERIFY(!change.conflict);
        QCOMPARE(change.beforeEffective.source, Source::builtin);
        QCOMPARE(change.afterEffective.source, Source::user);
        if (change.key == theme) {
            QVERIFY(change.beforeEffective.value == Value{std::string("system")});
            QVERIFY(change.afterStored == Value{std::string("dark")});
        } else {
            QCOMPARE(change.key, std::string(historyLayout));
            QVERIFY(change.beforeEffective.value ==
                    Value{mapp::encode_history_layout(mapp::default_history_layout())});
            QVERIFY(change.afterStored == Value{layoutBytes});
        }
    }
}
void checkWorkspaceLayout(Workspace& w) {
    auto* table = w.findChild<QTableView*>("history");
    auto* anchor = w.findChild<QTableView*>("pinnedHistory");
    QVERIFY(table);
    QVERIFY(anchor);
    QTRY_VERIFY(anchor->isVisible());
    QCOMPARE(table->model(), anchor->model());
    QVERIFY(table->isColumnHidden(int(C::route)));
    QVERIFY(!anchor->isColumnHidden(int(C::route)));
    QCOMPARE(anchor->columnWidth(int(C::route)), 155);
    QVERIFY(table->isColumnHidden(int(C::text)));
    QVERIFY(!table->isColumnHidden(int(C::duration)));
    QCOMPARE(table->columnWidth(int(C::duration)), 230);
    QVERIFY(table->horizontalHeader()->visualIndex(int(C::duration)) <
            table->horizontalHeader()->visualIndex(int(C::method)));
    auto* model = static_cast<Rows*>(table->model());
    QCOMPARE(model->rowCount(), 3);
    QCOMPARE(model->at(0)->ordinal, size_t{3});
    QCOMPARE(model->at(1)->ordinal, size_t{2});
    QCOMPARE(model->at(2)->ordinal, size_t{1});
}
} // namespace

class PreferencesTransferTest : public QObject {
    Q_OBJECT
  private slots:
    void cleanRoundTrip();
    void conflictScopeAndCancel();
    void atomicity();
    void exportProtection();
};
void PreferencesTransferTest::cleanRoundTrip() {
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    const auto childPrefs = qEnvironmentVariable("MAPP_TRANSFER_REOPEN_PREFS");
    if (!childPrefs.isEmpty()) {
        Preferences reopened(childPrefs);
        QVERIFY(reopened.warning().isEmpty());
        QVERIFY(reopened.stored(theme, Scope::user, "") == Value{std::string("dark")});
        QVERIFY(reopened.stored(historyLayout, Scope::user, "") == Value{layoutBytes});
        Workspace window(reopened);
        QVERIFY(window.openProject(qEnvironmentVariable("MAPP_TRANSFER_REOPEN_PROJECT")));
        show(window);
        checkWorkspaceLayout(window);
        return;
    }
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto sourcePath = dir.filePath(QString(pathMarker) + "/preferences.json");
    const auto sourceProject = dir.filePath("source.db"), targetProject = dir.filePath("target.db");
    const auto exportPath = dir.filePath("selected.mapp-preferences.json"),
               targetPath = dir.filePath("clean/preferences.json");
    std::string sourceId, targetId;
    makeProject(sourceProject, sourceId);
    makeProject(targetProject, targetId);
    QVERIFY(sourceId != targetId);
    Preferences source(sourcePath);
    seedSource(source, sourceId);
    auto before = contents(sourcePath);
    QVERIFY(!before.isEmpty());
    Workspace sourceWindow(source);
    QVERIFY(sourceWindow.openProject(sourceProject));
    show(sourceWindow);
    auto exported =
        exportPortablePreferences(source, Scope::user, sourceId, {historyLayout, theme});
    auto* expected = std::get_if<QByteArray>(&exported);
    QVERIFY(expected);
    QCOMPARE(QJsonDocument::fromJson(*expected).array(), expectedEnvelope());
    action(sourceWindow, "preferencesExportAction", exportPath, "preferenceExportDialog",
           [&](QDialog& d) {
               selectExport(d, {theme, historyLayout});
               QVERIFY(!QFile::exists(exportPath));
               QCOMPARE(contents(sourcePath), before);
               click(d, "transferCancel");
           });
    QVERIFY(!QFile::exists(exportPath));
    action(sourceWindow, "preferencesExportAction", exportPath, "preferenceExportDialog",
           [&](QDialog& d) {
               selectExport(d, {theme, historyLayout});
               click(d, "transferApply");
           });
    const auto bytes = contents(exportPath);
    QCOMPARE(bytes, *expected);
    QVERIFY(!bytes.contains(pathMarker));
    QVERIFY(!bytes.contains(sourceMarker));
    QVERIFY(!bytes.contains(sourceId.c_str()));
    QVERIFY(!bytes.contains("project.default_history_rows"));
    QVERIFY(!bytes.contains("tables.visible_rows"));
    QVERIFY(!bytes.contains("shortcuts.keymap"));
    QCOMPARE(contents(sourcePath), before);
    {
        Preferences target(targetPath);
        QSignalSpy changed(&target, &Preferences::changed);
        Workspace targetWindow(target);
        QVERIFY(targetWindow.openProject(targetProject));
        show(targetWindow);
        checkCleanPreview(target, bytes);
        QVERIFY(!QFile::exists(targetPath));
        action(targetWindow, "preferencesImportAction", exportPath, "preferenceImportDialog",
               [&](QDialog& d) {
                   inspectImport(d, false);
                   QVERIFY(!QFile::exists(targetPath));
                   QCOMPARE(changed.size(), 0);
                   click(d, "transferCancel");
               });
        QVERIFY(!QFile::exists(targetPath));
        QCOMPARE(changed.size(), 0);
        action(targetWindow, "preferencesImportAction", exportPath, "preferenceImportDialog",
               [&](QDialog& d) {
                   inspectImport(d, false);
                   QVERIFY(!QFile::exists(targetPath));
                   click(d, "transferApply");
               });
        QCOMPARE(changed.size(), 1);
        QVERIFY(target.stored(theme, Scope::user, "") == Value{std::string("dark")});
        QVERIFY(target.stored(historyLayout, Scope::user, "") == Value{layoutBytes});
        QVERIFY(!target.stored(historyLayout, Scope::project, targetId));
        QVERIFY(!target.stored(visibleRows, Scope::user, ""));
        checkWorkspaceLayout(targetWindow);
        const auto stable = contents(targetPath);
        auto again = previewPortablePreferences(target, bytes, Scope::user, targetId);
        auto* noOp = std::get_if<PortableImportPreview>(&again);
        QVERIFY(noOp);
        QVERIFY(std::none_of(noOp->changes.begin(), noOp->changes.end(),
                             [](const auto& c) { return c.conflict; }));
        QVERIFY(applyPortablePreferences(target, *noOp, targetId).isEmpty());
        QCOMPARE(contents(targetPath), stable);
        QCOMPARE(changed.size(), 1);
    }
    QProcess child;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("MAPP_TRANSFER_REOPEN_PREFS", targetPath);
    env.insert("MAPP_TRANSFER_REOPEN_PROJECT", targetProject);
    child.setProcessEnvironment(env);
    child.setProcessChannelMode(QProcess::MergedChannels);
    child.start(QCoreApplication::applicationFilePath(), {"cleanRoundTrip"});
    QVERIFY(child.waitForFinished(60000));
    qInfo().noquote() << child.readAll();
    QCOMPARE(child.exitStatus(), QProcess::NormalExit);
    QCOMPARE(child.exitCode(), 0);
}
void PreferencesTransferTest::conflictScopeAndCancel() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("destination.json"), data = dir.filePath("fixture.json");
    const auto projectA = dir.filePath("a.db"), projectB = dir.filePath("b.db");
    std::string idA, idB;
    makeProject(projectA, idA);
    makeProject(projectB, idB);
    write(data, bundle());
    Preferences prefs(path);
    QVERIFY(prefs.edit(theme, Scope::user, "", std::string("light")).isEmpty());
    QVERIFY(prefs.edit(historyLayout, Scope::user, "", oldLayout()).isEmpty());
    QVERIFY(prefs.edit(historyLayout, Scope::project, idB, oldLayout()).isEmpty());
    QVERIFY(prefs.edit(visibleRows, Scope::project, idB, std::int64_t{90}).isEmpty());
    QVERIFY(prefs.edit(visibleRows, Scope::user, "", std::int64_t{40}).isEmpty());
    auto stable = contents(path);
    QSignalSpy changed(&prefs, &Preferences::changed);
    Workspace a(prefs), b(prefs);
    QVERIFY(a.openProject(projectA));
    QVERIFY(b.openProject(projectB));
    show(a);
    show(b);
    const auto invoke = [&] {
        return showPreferenceImport(&b, prefs, data, idB, [&] { return idB; });
    };
    modal(
        b, "preferenceImportDialog",
        [&](QDialog& d) {
            auto* scope = d.findChild<QComboBox*>("transferScope");
            auto* apply = d.findChild<QPushButton*>("transferApply");
            auto* table = d.findChild<QTableWidget*>("transferEntries");
            QVERIFY(scope);
            QVERIFY(apply);
            QVERIFY(table);
            scope->setCurrentIndex(1);
            QVERIFY(!apply->isEnabled());
            QCOMPARE(table->rowCount(), 0);
            scope->setCurrentIndex(0);
            inspectImport(d, true);
            const auto l = rowFor(*table, historyLayout);
            QVERIFY(l >= 0);
            QVERIFY(table->item(l, 5)->text().contains("Project", Qt::CaseInsensitive));
            QCOMPARE(contents(path), stable);
            QCOMPARE(changed.size(), 0);
            click(d, "transferCancel");
        },
        invoke, false);
    QCOMPARE(contents(path), stable);
    QCOMPARE(changed.size(), 0);
    modal(
        b, "preferenceImportDialog",
        [&](QDialog& d) {
            inspectImport(d, true);
            QCOMPARE(contents(path), stable);
            click(d, "transferApply");
        },
        invoke, true);
    QCOMPARE(changed.size(), 1);
    QVERIFY(prefs.resolve(historyLayout, idA).value == Value{layoutBytes});
    QVERIFY(prefs.resolve(historyLayout, idB).value == Value{oldLayout()});
    QVERIFY(prefs.resolve(theme, idB).value == Value{std::string("dark")});
    QVERIFY(prefs.resolve(visibleRows, idB).value == Value{std::int64_t{90}});
    QVERIFY(prefs.resolve(visibleRows, idA).value == Value{std::int64_t{40}});
    a.activateWindow();
    checkWorkspaceLayout(a);
    auto projectBundle = exportPortablePreferences(prefs, Scope::project, idB, {historyLayout});
    auto* projectBytes = std::get_if<QByteArray>(&projectBundle);
    QVERIFY(projectBytes);
    QVERIFY(!projectBytes->contains(idB.c_str()));
    QCOMPARE(QJsonDocument::fromJson(*projectBytes).array().at(2).toArray().size(), 1);
    auto planned = previewPortablePreferences(prefs, *projectBytes, Scope::project, idA);
    auto* toA = std::get_if<PortableImportPreview>(&planned);
    QVERIFY(toA);
    QCOMPARE(toA->destination, Scope::project);
    QCOMPARE(toA->destinationProject, idA);
    QVERIFY(!toA->changes.front().conflict);
    stable = contents(path);
    QVERIFY(!applyPortablePreferences(prefs, *toA, idB).isEmpty());
    QCOMPARE(contents(path), stable);
    const auto projectData = dir.filePath("project-layout.json");
    write(projectData, *projectBytes);
    modal(
        a, "preferenceImportDialog",
        [&](QDialog& d) {
            auto* scope = d.findChild<QComboBox*>("transferScope");
            auto* table = d.findChild<QTableWidget*>("transferEntries");
            QVERIFY(scope);
            QVERIFY(table);
            scope->setCurrentIndex(1);
            QCOMPARE(table->rowCount(), 1);
            QVERIFY(table->item(0, 1)->text().contains("Inherited"));
            QVERIFY(table->item(0, 4)->text().contains("Project"));
            QCOMPARE(contents(path), stable);
            click(d, "transferApply");
        },
        [&] { return showPreferenceImport(&a, prefs, projectData, idA, [&] { return idA; }); },
        true);
    QCOMPARE(changed.size(), 2);
    QVERIFY(prefs.stored(historyLayout, Scope::project, idA) == Value{oldLayout()});
    QVERIFY(prefs.stored(historyLayout, Scope::project, idB) == Value{oldLayout()});
    QVERIFY(prefs.stored(historyLayout, Scope::user, "") == Value{layoutBytes});
    Preferences reopened(path);
    QVERIFY(reopened.warning().isEmpty());
    QVERIFY(reopened.stored(theme, Scope::user, "") == Value{std::string("dark")});
    QVERIFY(reopened.stored(historyLayout, Scope::user, "") == Value{layoutBytes});
    QVERIFY(reopened.stored(historyLayout, Scope::project, idB) == Value{oldLayout()});
}
void PreferencesTransferTest::atomicity() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("existing.json");
    Preferences prefs(path);
    QVERIFY(prefs.edit(theme, Scope::user, "", std::string("light")).isEmpty());
    QVERIFY(prefs.edit(historyLayout, Scope::user, "", oldLayout()).isEmpty());
    auto stable = contents(path);
    QSignalSpy changed(&prefs, &Preferences::changed);
    const QList<QByteArray> invalidEntries{
        R"(["tables.history_layout","v99;SYNTHETIC_PRIVATE_PATH"])",
        R"(["unknown.SYNTHETIC_PRIVATE_PATH","secrets"])",
        R"(["appearance.theme","light"])",
        R"(["tables.visible_rows",501])",
        R"(["tables.visible_rows",9])",
        R"(["tables.visible_rows",50.0000000000000000000001])",
        R"(["tables.visible_rows",5e1])",
        R"(["tables.visible_rows","50"])",
        R"(["tables.visible_rows",true])",
        R"(["tables.visible_rows",null])",
        R"(["project.default_history_rows",40])",
        R"({"key":"tables.visible_rows","key":"appearance.theme","value":50})"};
    auto reject = [&](const QByteArray& input, Scope scope = Scope::user,
                      const std::string& project = {}) {
        auto invalid = previewPortablePreferences(prefs, input, scope, project);
        QVERIFY(std::holds_alternative<QString>(invalid));
        QVERIFY(!std::get<QString>(invalid).contains("SYNTHETIC_PRIVATE_PATH"));
        QCOMPARE(contents(path), stable);
        QCOMPARE(changed.size(), 0);
        QVERIFY(prefs.stored(theme, Scope::user, "") == Value{std::string("light")});
    };
    for (const auto& bad : invalidEntries) {
        const QByteArray good = R"(["appearance.theme","dark"])";
        for (bool validFirst : {true, false})
            reject(QByteArray("[\"mapp-preferences\",1,[") +
                   (validFirst ? good + "," + bad : bad + "," + good) + "]]");
    }
    reject(bundle().chopped(1));
    reject(bundle() + QByteArray(1, '\0'));
    reject(bundle() + QByteArray(portablePreferencesLimit, ' '));
    reject(QByteArray("[\"mapp-preferences\",2,[[\"appearance.theme\",\"dark\"]]]"));
    reject(QByteArray("[\"mapp-preferences\",1.0,[[\"appearance.theme\",\"dark\"]]]"));
    reject(QByteArray("[\"mapp-preferences\",1,[[\"appearance.theme\",\"dark\"]],{}]"));
    reject(bundle(), Scope::project, std::string(32, 'a'));
    auto pending = previewPortablePreferences(prefs, bundle(), Scope::user, "");
    QVERIFY(std::holds_alternative<PortableImportPreview>(pending));
    auto* preview = std::get_if<PortableImportPreview>(&pending);
    QLockFile lock(path + ".lock");
    QVERIFY(lock.tryLock());
    QVERIFY(!applyPortablePreferences(prefs, *preview, "").isEmpty());
    lock.unlock();
    QCOMPARE(contents(path), stable);
    QCOMPARE(changed.size(), 0);
    QVERIFY(prefs.edit(visibleRows, Scope::user, "", std::int64_t{65}).isEmpty());
    stable = contents(path);
    QVERIFY(!applyPortablePreferences(prefs, *preview, "").isEmpty());
    QCOMPARE(contents(path), stable);
    QCOMPARE(changed.size(), 1);
    Preferences external(path);
    const auto identical =
        exportPortablePreferences(external, Scope::user, "", {theme, historyLayout});
    QVERIFY(std::holds_alternative<QByteArray>(identical));
    auto staleNoOp =
        previewPortablePreferences(external, std::get<QByteArray>(identical), Scope::user, "");
    QVERIFY(std::holds_alternative<PortableImportPreview>(staleNoOp));
    auto stale = previewPortablePreferences(external, bundle(), Scope::user, "");
    QVERIFY(std::holds_alternative<PortableImportPreview>(stale));
    QVERIFY(prefs.edit(visibleRows, Scope::user, "", std::int64_t{66}).isEmpty());
    stable = contents(path);
    QVERIFY(
        !applyPortablePreferences(external, std::get<PortableImportPreview>(stale), "").isEmpty());
    QVERIFY(!applyPortablePreferences(external, std::get<PortableImportPreview>(staleNoOp), "")
                 .isEmpty());
    QCOMPARE(contents(path), stable);
    QCOMPARE(changed.size(), 2);
    Preferences reopened(path);
    QVERIFY(reopened.warning().isEmpty());
    QVERIFY(reopened.resolve(theme, "").value == Value{std::string("light")});
    QVERIFY(reopened.resolve(historyLayout, "").value == Value{oldLayout()});
    QVERIFY(reopened.resolve(visibleRows, "").value == Value{std::int64_t{66}});
}
void PreferencesTransferTest::exportProtection() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto prefsPath = dir.filePath("preferences.json");
    const auto existing = dir.filePath("already-there.json");
    const auto race = dir.filePath("created-after-preview.json");
    const QByteArray sentinel("SYNTHETIC_EXISTING_FILE_CONTENT_DO_NOT_REPLACE");
    write(existing, sentinel);
    Preferences prefs(prefsPath);
    QVERIFY(prefs.edit(theme, Scope::user, "", std::string("dark")).isEmpty());
    QVERIFY(prefs.edit(historyLayout, Scope::user, "", layoutBytes).isEmpty());
    const auto sourceBefore = contents(prefsPath);
    Workspace w(prefs);
    show(w);
    for (const auto& forbidden : {existing, prefsPath, prefsPath + ".lock"}) {
        modal(
            w, "preferenceExportDialog",
            [&](QDialog& d) {
                selectExport(d, {theme, historyLayout});
                auto* apply = d.findChild<QPushButton*>("transferApply");
                auto* status = d.findChild<QLabel*>("transferStatus");
                QVERIFY(apply);
                QVERIFY(status);
                QVERIFY(!apply->isEnabled());
                QVERIFY(!status->text().isEmpty());
                click(d, "transferCancel");
            },
            [&] {
                return showPreferenceExport(&w, prefs, forbidden, "", [] { return std::string{}; });
            },
            false);
        QCOMPARE(contents(existing), sentinel);
        QCOMPARE(contents(prefsPath), sourceBefore);
        QVERIFY(!QFile::exists(prefsPath + ".lock"));
    }
    modal(
        w, "preferenceExportDialog",
        [&](QDialog& d) {
            selectExport(d, {theme, historyLayout});
            auto* apply = d.findChild<QPushButton*>("transferApply");
            QVERIFY(apply);
            QVERIFY(apply->isEnabled());
            QVERIFY(!QFile::exists(race));
            write(race, sentinel);
            apply->click();
            QCOMPARE(contents(race), sentinel);
            QVERIFY(d.isVisible());
            auto* status = d.findChild<QLabel*>("transferStatus");
            QVERIFY(status);
            QVERIFY(!status->text().isEmpty());
            click(d, "transferCancel");
        },
        [&] { return showPreferenceExport(&w, prefs, race, "", [] { return std::string{}; }); },
        false);
    QCOMPARE(contents(race), sentinel);
    QCOMPARE(contents(prefsPath), sourceBefore);
    const auto freshPath = dir.filePath("first-run/preferences.json");
    Preferences fresh(freshPath);
    QVERIFY(fresh.isStoragePath(freshPath));
    QVERIFY(fresh.isStoragePath(freshPath + ".lock"));
    QVERIFY(fresh.isStoragePath(dir.filePath("first-run/../first-run/preferences.json")));
    QVERIFY(!QFile::exists(freshPath));
    QVERIFY(!QFile::exists(freshPath + ".lock"));
}
QTEST_MAIN(PreferencesTransferTest)
#include "preferences_transfer_test.moc"
