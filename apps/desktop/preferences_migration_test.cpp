#include "mapp/history_layout.hpp"
#include "portable_preferences.hpp"
#include "preferences.hpp"
#include "settings_migration.hpp"
#include "workspace.hpp"
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLockFile>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTableView>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>
#include <algorithm>
#include <vector>
using namespace desktop;
namespace {
constexpr auto oldKey = "project.default_history_rows";
constexpr auto newKey = "project.history_default_rows";
const std::string a(32, 'a'), b(32, 'b'), c(32, 'c'), d(32, 'd');
const QString A = QString::fromStdString(a), B = QString::fromStdString(b),
              C = QString::fromStdString(c);
std::string customLayout(int width) {
    auto layout = mapp::default_history_layout();
    layout.columns[1].width = width;
    layout.columns[1].pinned = true;
    layout.sort = {{mapp::HistoryColumn::route, false}};
    return mapp::encode_history_layout(layout);
}
const std::string userLayout = customLayout(141), projectLayout = customLayout(223);
QJsonObject legacyFixture() {
    return {
        {"schema", 1},
        {"values",
         QJsonObject{
             {"user", QJsonObject{{"appearance.theme", "dark"},
                                  {"appearance.high_contrast", true},
                                  {"tables.visible_rows", 60},
                                  {"tables.history_layout", QString::fromStdString(userLayout)}}},
             {A, QJsonObject{{oldKey, 1000}, {"tables.visible_rows", 90}}},
             {B, QJsonObject{{oldKey, 2500},
                             {"tables.history_layout", QString::fromStdString(projectLayout)}}},
             {C, QJsonObject{{"tables.visible_rows", 80}}}}}};
}
// Independently specified v2 expected result. No implicit default is materialized.
QJsonObject expectedFixture() {
    return {
        {"schema", 2},
        {"values",
         QJsonObject{
             {"user", QJsonObject{{"appearance.theme", "dark"},
                                  {"appearance.high_contrast", true},
                                  {"tables.visible_rows", 60},
                                  {"tables.history_layout", QString::fromStdString(userLayout)}}},
             {A, QJsonObject{{newKey, 1000}, {"tables.visible_rows", 90}}},
             {B, QJsonObject{{newKey, 2500},
                             {"tables.history_layout", QString::fromStdString(projectLayout)}}},
             {C, QJsonObject{{"tables.visible_rows", 80}}}}}};
}
QByteArray json(const QJsonObject& obj, QJsonDocument::JsonFormat format = QJsonDocument::Compact) {
    return QJsonDocument(obj).toJson(format);
}
QByteArray legacy() {
    return json(legacyFixture(), QJsonDocument::Indented);
}
void write(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(file.write(bytes), bytes.size());
}
QByteArray read(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
void checkValues(const Preferences& prefs, std::int64_t inherited = 1024) {
    QVERIFY(!prefs.registry.find(oldKey));
    QVERIFY(prefs.registry.find(newKey));
    QVERIFY(prefs.stored(newKey, Scope::project, a) == Value{std::int64_t{1000}});
    QVERIFY(prefs.stored(newKey, Scope::project, b) == Value{std::int64_t{2500}});
    QVERIFY(!prefs.stored(newKey, Scope::project, c));
    QVERIFY(!prefs.stored(newKey, Scope::project, d));
    QVERIFY(!prefs.stored(newKey, Scope::user, ""));
    QVERIFY(!prefs.stored(oldKey, Scope::project, a));
    QVERIFY(prefs.resolve(newKey, a).value == Value{std::int64_t{1000}});
    QVERIFY(prefs.resolve(newKey, b).value == Value{std::int64_t{2500}});
    QVERIFY(prefs.resolve(newKey, c).value == Value{inherited});
    QVERIFY(prefs.resolve(newKey, d).value == Value{inherited});
    QCOMPARE(prefs.resolve(newKey, a).source, Source::project);
    QCOMPARE(prefs.resolve(newKey, c).source, Source::builtin);
    QVERIFY(prefs.resolve("appearance.theme", a).value == Value{std::string("dark")});
    QVERIFY(prefs.resolve("appearance.high_contrast", b).value == Value{true});
    QVERIFY(prefs.resolve(visibleRows, a).value == Value{std::int64_t{90}});
    QVERIFY(prefs.resolve(visibleRows, b).value == Value{std::int64_t{60}});
    QVERIFY(prefs.resolve(visibleRows, c).value == Value{std::int64_t{80}});
    QVERIFY(prefs.resolve(historyLayout, a).value == Value{userLayout});
    QVERIFY(prefs.resolve(historyLayout, b).value == Value{projectLayout});
}
const QByteArray oldPortable =
    R"(["mapp-preferences",1,[["project.default_history_rows",3456],["tables.visible_rows",72]]])";
} // namespace

class PreferencesMigrationTest : public QObject {
    Q_OBJECT
  private slots:
    void deterministic();
    void rejection();
    void interruptedAndLocked();
    void staleAndAtomic();
    void portableV1();
    void recoveryUi();
};
void PreferencesMigrationTest::deterministic() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QCOMPARE(mapp::SettingsRegistry::schema_version, uint32_t{2});
    const auto expected = expectedFixture();
    QByteArray first;
    // Two independent identical v1 files plus a differently serialized equivalent.
    const auto values = legacyFixture().value("values").toObject();
    const auto reordered = QByteArray("{\"values\":") + json(values) + ",\"schema\":1}";
    const std::vector<QByteArray> inputs{legacy(), legacy(), reordered};
    for (size_t i = 0; i < inputs.size(); ++i) {
        const auto path = dir.filePath(QString("copy-%1.json").arg(qulonglong(i)));
        write(path, inputs[i]);
        auto pure = migratePreferencesV1(inputs[i], mapp::SettingsRegistry::builtins());
        QVERIFY(std::holds_alternative<QJsonObject>(pure));
        QCOMPARE(std::get<QJsonObject>(pure), expected);
        QCOMPARE(read(path), inputs[i]);
        {
            Preferences migrated(path);
            QVERIFY2(migrated.warning().isEmpty(), qPrintable(migrated.warning()));
            QVERIFY(!migrated.usingLegacyFallback());
            checkValues(migrated);
        }
        const auto result = read(path);
        QVERIFY(result != inputs[i]);
        QVERIFY(!result.contains(oldKey));
        QCOMPARE(QJsonDocument::fromJson(result).object(), expected);
        if (i == 0)
            first = result;
        else
            QCOMPARE(result, first);
        // A current-schema load is not a second migration and needs no writer lock.
        QLockFile lock(path + ".lock");
        QVERIFY(lock.tryLock());
        Preferences reopened(path);
        QVERIFY2(reopened.warning().isEmpty(), qPrintable(reopened.warning()));
        checkValues(reopened);
        QCOMPARE(read(path), result);
        lock.unlock();
    }
    const auto freshPath = dir.filePath("fresh.json");
    Preferences fresh(freshPath);
    QVERIFY(fresh.warning().isEmpty());
    QCOMPARE(fresh.resolve(newKey, a).source, Source::builtin);
    QVERIFY(fresh.resolve(newKey, a).value == Value{std::int64_t{1024}});
    QVERIFY(!QFile::exists(freshPath));
    const auto emptyPath = dir.filePath("empty-v1.json");
    write(emptyPath, R"({"schema":1,"values":{}})");
    Preferences empty(emptyPath);
    QVERIFY(empty.warning().isEmpty());
    QCOMPARE(QJsonDocument::fromJson(read(emptyPath)).object(),
             QJsonObject({{"schema", 2}, {"values", QJsonObject{}}}));
    QVERIFY(!empty.stored(newKey, Scope::project, a));
    QVERIFY(empty.resolve(newKey, a).value == Value{std::int64_t{1024}});
}
void PreferencesMigrationTest::rejection() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto futurePath = dir.filePath("future.json");
    // An unsupported revision may remove the old values object and use new numeric types.
    const QByteArray future =
        R"({"schema":99,"future":{"appearance.theme":"light","SYNTHETIC_FUTURE_PRIVATE":"opaque","new_ratio":1.5e-2}})";
    write(futurePath, future);
    Preferences futurePrefs(futurePath);
    QVERIFY(futurePrefs.warning().contains("Unsupported"));
    QVERIFY(!futurePrefs.warning().contains("SYNTHETIC_FUTURE_PRIVATE"));
    QVERIFY(!futurePrefs.stored("appearance.theme", Scope::user, ""));
    QVERIFY(!futurePrefs.edit(visibleRows, Scope::user, "", std::int64_t{80}).isEmpty());
    QCOMPARE(read(futurePath), future);
    struct Case {
        const char* title;
        QByteArray bytes;
        bool legacy = true;
    };
    const auto layerA = [&](const QByteArray& members) {
        return QByteArray("{\"schema\":1,\"values\":{\"user\":{\"appearance.theme\":\"dark\"},\"") +
               A.toUtf8() + "\":{" + members + "}}}";
    };
    const std::vector<Case> rejected{
        {"wrong-type", layerA(R"("project.default_history_rows":"1000")")},
        {"below-bound", layerA(R"("project.default_history_rows":0)")},
        {"above-bound", layerA(R"("project.default_history_rows":100001)")},
        {"mixed-old-new",
         layerA(R"("project.default_history_rows":1000,"project.history_default_rows":1000)")},
        {"new-only-v1", layerA(R"("project.history_default_rows":1000)")},
        {"raw-duplicate",
         layerA(R"("project.default_history_rows":1000,"project.default_history_rows":2000)")},
        {"escaped-duplicate",
         layerA(R"("project.default_history_rows":1000,"project.default_history_\u0072ows":2000)")},
        {"fraction", layerA(R"("project.default_history_rows":1000.0000000000000001)")},
        {"exponent", layerA(R"("project.default_history_rows":1e3)")},
        {"unknown",
         layerA(R"("project.default_history_rows":1000,"SYNTHETIC_PRIVATE_UNKNOWN":"secret")")},
        {"wrong-scope",
         R"({"schema":1,"values":{"user":{"appearance.theme":"dark","project.default_history_rows":1000}}})"},
        {"wrong-layer",
         R"({"schema":1,"values":{"not-project-id":{"project.default_history_rows":1000}}})"},
        {"bad-json", R"({"schema":1,"values":)"},
        {"duplicate-schema",
         R"({"schema":1,"s\u0063hema":2,"values":{"user":{"appearance.theme":"dark"}}})"},
        {"fraction-schema",
         R"({"schema":1.0000000000000000001,"values":{"user":{"appearance.theme":"dark"}}})"},
        {"embedded-nul", legacy() + QByteArray(1, '\0')},
        {"legacy-key-in-v2",
         QByteArray("{\"schema\":2,\"values\":{\"") + A.toUtf8() +
             R"(":{"project.default_history_rows":1000}}})",
         false}};
    for (const auto& test : rejected) {
        const auto path = dir.filePath(QString::fromLatin1(test.title) + ".json");
        write(path, test.bytes);
        Preferences rejectedPrefs(path);
        QVERIFY2(!rejectedPrefs.warning().isEmpty(), test.title);
        QVERIFY(!rejectedPrefs.usingLegacyFallback());
        QVERIFY(!rejectedPrefs.warning().contains("SYNTHETIC_PRIVATE_UNKNOWN"));
        QVERIFY(!rejectedPrefs.edit(newKey, Scope::project, a, std::int64_t{5000}).isEmpty());
        QVERIFY(!rejectedPrefs.stored(newKey, Scope::project, a));
        if (test.legacy)
            QVERIFY(!rejectedPrefs.stored("appearance.theme", Scope::user, ""));
        QCOMPARE(read(path), test.bytes);
    }
}
void PreferencesMigrationTest::interruptedAndLocked() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("migration.json");
    const auto original = legacy();
    write(path, original);
    // Simulate a cancelled atomic write before commit, not a successful migration.
    {
        QSaveFile interrupted(path);
        interrupted.setDirectWriteFallback(false);
        QVERIFY(interrupted.open(QIODevice::WriteOnly));
        const auto candidate = json(expectedFixture());
        QCOMPARE(interrupted.write(candidate), candidate.size());
        interrupted.cancelWriting();
        QVERIFY(!interrupted.commit());
    }
    QCOMPARE(read(path), original);
    QLockFile lock(path + ".lock");
    QVERIFY(lock.tryLock());
    Preferences blocked(path);
    QVERIFY(blocked.usingLegacyFallback());
    QVERIFY(blocked.warning().contains("read-only"));
    QCOMPARE(read(path), original);
    checkValues(blocked, 1000); // Previous explicit and inherited values remain usable.
    QVERIFY(!blocked.edit(newKey, Scope::project, a, std::int64_t{4000}).isEmpty());
    QVERIFY(std::holds_alternative<QString>(
        exportPortablePreferences(blocked, Scope::project, a, {newKey})));
    QVERIFY(std::holds_alternative<QString>(
        previewPortablePreferences(blocked, oldPortable, Scope::project, a)));
    QCOMPARE(read(path), original);
    lock.unlock();
    Preferences recovered(path);
    QVERIFY2(recovered.warning().isEmpty(), qPrintable(recovered.warning()));
    QVERIFY(!recovered.usingLegacyFallback());
    checkValues(recovered);
    const auto migrated = read(path);
    QCOMPARE(QJsonDocument::fromJson(migrated).object(), expectedFixture());
    // The stale instance is not silently reenabled just because another load succeeded.
    QVERIFY(!blocked.edit(newKey, Scope::project, a, std::int64_t{4000}).isEmpty());
    checkValues(blocked, 1000);
    QCOMPARE(read(path), migrated);
}
void PreferencesMigrationTest::staleAndAtomic() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("stale.json");
    write(path, legacy());
    Preferences prefs(path);
    QVERIFY(prefs.warning().isEmpty());
    const auto stable = read(path);
    QSignalSpy changed(&prefs, &Preferences::changed);
    QLockFile lock(path + ".lock");
    QVERIFY(lock.tryLock());
    QVERIFY(!prefs.edit(newKey, Scope::project, a, std::int64_t{1111}).isEmpty());
    QCOMPARE(read(path), stable);
    QCOMPARE(changed.size(), 0);
    checkValues(prefs);
    lock.unlock();
    Preferences stale(path);
    QVERIFY(stale.warning().isEmpty());
    auto pending = stale.begin(a);
    QVERIFY(stale.stage(pending, newKey, Scope::project, std::int64_t{3333}).isEmpty());
    auto noOp = stale.begin(a);
    QVERIFY(prefs.edit(newKey, Scope::project, b, std::int64_t{4444}).isEmpty());
    QCOMPARE(changed.size(), 1);
    const auto newer = read(path);
    QVERIFY(!stale.apply(std::move(pending)).isEmpty());
    QVERIFY(!stale.apply(std::move(noOp)).isEmpty());
    QCOMPARE(read(path), newer);
    Preferences reopened(path);
    QVERIFY(reopened.warning().isEmpty());
    QVERIFY(reopened.resolve(newKey, a).value == Value{std::int64_t{1000}});
    QVERIFY(reopened.resolve(newKey, b).value == Value{std::int64_t{4444}});
    QVERIFY(reopened.resolve(newKey, c).value == Value{std::int64_t{1024}});
    QVERIFY(reopened.resolve(historyLayout, b).value == Value{projectLayout});
    QVERIFY(reopened.resolve(visibleRows, a).value == Value{std::int64_t{90}});
}
void PreferencesMigrationTest::portableV1() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("portable-migrated.json");
    write(path, legacy());
    Preferences prefs(path);
    QVERIFY(prefs.warning().isEmpty());
    const auto keys = portablePreferenceKeys(prefs, Scope::project);
    QVERIFY(std::find(keys.begin(), keys.end(), newKey) != keys.end());
    QVERIFY(std::find(keys.begin(), keys.end(), oldKey) == keys.end());
    auto stable = read(path);
    auto result = previewPortablePreferences(prefs, oldPortable, Scope::project, b);
    auto* preview = std::get_if<PortableImportPreview>(&result);
    QVERIFY(preview);
    QCOMPARE(preview->changes.size(), size_t{2});
    QCOMPARE(preview->destination, Scope::project);
    QCOMPARE(preview->destinationProject, b);
    auto change = std::find_if(preview->changes.begin(), preview->changes.end(),
                               [](const auto& row) { return row.key == newKey; });
    QVERIFY(change != preview->changes.end());
    QVERIFY(change->conflict);
    QVERIFY(change->beforeStored == Value{std::int64_t{2500}});
    QVERIFY(change->afterStored == Value{std::int64_t{3456}});
    QCOMPARE(read(path), stable);
    QVERIFY(!applyPortablePreferences(prefs, *preview, a).isEmpty());
    QCOMPARE(read(path), stable);
    QSignalSpy changed(&prefs, &Preferences::changed);
    QVERIFY(applyPortablePreferences(prefs, *preview, b).isEmpty());
    QCOMPARE(changed.size(), 1);
    QVERIFY(prefs.stored(newKey, Scope::project, b) == Value{std::int64_t{3456}});
    QVERIFY(prefs.stored(visibleRows, Scope::project, b) == Value{std::int64_t{72}});
    QVERIFY(prefs.stored(newKey, Scope::project, a) == Value{std::int64_t{1000}});
    QVERIFY(!prefs.stored(newKey, Scope::project, c));
    QVERIFY(prefs.stored(visibleRows, Scope::user, "") == Value{std::int64_t{60}});
    QVERIFY(prefs.resolve("appearance.theme", b).value == Value{std::string("dark")});
    QVERIFY(prefs.resolve(historyLayout, b).value == Value{projectLayout});
    QVERIFY(!read(path).contains(oldKey));
    auto exported = exportPortablePreferences(prefs, Scope::project, b, {newKey, visibleRows});
    auto* bytes = std::get_if<QByteArray>(&exported);
    QVERIFY(bytes);
    QCOMPARE(QJsonDocument::fromJson(*bytes).array(), QJsonDocument::fromJson(oldPortable).array());
    QVERIFY(!bytes->contains(newKey));
    QVERIFY(!bytes->contains(b.c_str()));
    stable = read(path);
    // v1 wire grammar remains v1: canonical local name is not a new wire alias.
    for (
        const auto& bad :
        {QByteArray(
             R"(["mapp-preferences",1,[["project.default_history_rows",12],["project.history_default_rows",13]]])"),
         QByteArray(
             R"(["mapp-preferences",1,[["tables.visible_rows",55],["project.history_default_rows",13]]])")}) {
        QVERIFY(std::holds_alternative<QString>(
            previewPortablePreferences(prefs, bad, Scope::project, b)));
        QCOMPARE(read(path), stable);
    }
    QVERIFY(std::holds_alternative<QString>(
        previewPortablePreferences(prefs, oldPortable, Scope::user, b)));
    QCOMPARE(read(path), stable);
    QCOMPARE(changed.size(), 1);
    const auto freshPath = dir.filePath("fresh-target.json");
    Preferences fresh(freshPath);
    auto target = previewPortablePreferences(fresh, *bytes, Scope::project, d);
    QVERIFY(std::holds_alternative<PortableImportPreview>(target));
    QVERIFY(!QFile::exists(freshPath));
    QVERIFY(applyPortablePreferences(fresh, std::get<PortableImportPreview>(target), d).isEmpty());
    Preferences reopened(freshPath);
    QVERIFY(reopened.warning().isEmpty());
    QVERIFY(reopened.resolve(newKey, d).value == Value{std::int64_t{3456}});
    QVERIFY(reopened.resolve(newKey, a).value == Value{std::int64_t{1024}});
    QVERIFY(!reopened.stored(newKey, Scope::user, ""));
    QCOMPARE(QJsonDocument::fromJson(read(freshPath)).object().value("schema").toInt(), 2);
    QVERIFY(!read(freshPath).contains(oldKey));
}
void PreferencesMigrationTest::recoveryUi() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("legacy.json");
    const auto project = dir.filePath("project.db");
    write(path, legacy());
    const auto original = read(path);
    QLockFile lock(path + ".lock");
    QVERIFY(lock.tryLock());
    auto inspect = [&](Workspace& w, bool blocked) {
        w.resize(1050, 700);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&w));
        auto* label = w.findChild<QLabel*>("visibleRows");
        QVERIFY(label);
        QVERIFY(label->text().contains("60"));
        QCOMPARE(label->text().contains("Migration pending (read-only)"), blocked);
        bool opened = false;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &w, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            QTimer::singleShot(2000, dialog, &QDialog::reject);
            opened = true;
            auto* scope = dialog->findChild<QComboBox*>("settingsScope");
            auto* key = dialog->findChild<QComboBox*>("settingsKey");
            auto* value = dialog->findChild<QLineEdit*>("settingsValue");
            auto* apply = dialog->findChild<QPushButton*>("settingsApply");
            auto* warning = dialog->findChild<QLabel*>("warning");
            QVERIFY(scope && key && value && apply && warning);
            scope->setCurrentIndex(1);
            const auto index = key->findData(QString::fromLatin1(newKey));
            QVERIFY(index >= 0);
            QVERIFY(key->findData(QString::fromLatin1(oldKey)) < 0);
            key->setCurrentIndex(index);
            QCOMPARE(value->text(), blocked ? QString("1000") : QString("1024"));
            QCOMPARE(apply->isEnabled(), !blocked);
            QCOMPARE(warning->text().contains("read-only"), blocked);
            dialog->reject();
        });
        auto* history = w.findChild<QTableView*>("history");
        QVERIFY(history);
        timer.start(40);
        QTest::keyClick(history, Qt::Key_Comma, Qt::ControlModifier);
        QVERIFY(opened);
    };
    {
        Preferences blocked(path);
        Workspace w(blocked);
        QVERIFY(w.createProject(project));
        inspect(w, true);
        QCOMPARE(read(path), original);
        w.closeProject();
    }
    lock.unlock();
    {
        Preferences recovered(path);
        QVERIFY(recovered.warning().isEmpty());
        const auto stable = read(path);
        Workspace w(recovered);
        QVERIFY(w.openProject(project));
        inspect(w, false);
        QCOMPARE(read(path), stable);
    }
}
QTEST_MAIN(PreferencesMigrationTest)
#include "preferences_migration_test.moc"
