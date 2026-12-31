#include "mapp/project.hpp"
#include "workspace.hpp"
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSpinBox>
#include <QTableView>
#include <QTableWidget>
#include <QtTest>
#include <functional>
#include <vector>

using namespace desktop;
namespace {
constexpr auto key = "tables.history_layout";
constexpr int ordinal = 0, route = 1, body = 2, method = 3, status = 4, start = 5, duration = 6;
constexpr int inheritedWidth = 160, privateWidth = 150, durationWidth = 230;
desktop::Snapshot fixture() {
    using namespace mapp::har;
    desktop::Snapshot result;
    auto append = [&](const char* routeName, double ms, const char* when, bool partial) {
        const auto n = result.rows.size() + 1;
        mapp::har::Record row{n,
                              "GET",
                              routeName,
                              std::string_view(routeName) == "alpha" ? 200 : 404,
                              ms,
                              MediaType::text_plain,
                              BodyState::present,
                              "fixture-row-" + std::to_string(n)};
        if (when || partial) {
            auto& t = row.timing.emplace();
            if (when) {
                t.start = parse_start_time(when).value();
                t.phases_ms = {0., 0., 0., std::nullopt, 0., ms, 0.};
            } else
                t.phases_ms[static_cast<size_t>(Phase::wait)] = 1.;
        }
        result.route_ordinals[routeName].push_back(n);
        result.rows.push_back(std::move(row));
    };
    append("alpha", 12, "2024-01-01T00:00:10Z", false);
    append("beta", 20, "2024-01-01T00:00:20Z", false);
    append("alpha", 99, nullptr, false);
    append("alpha", 12, "2024-01-01T01:00:10+01:00", false);
    append("beta", 15, nullptr, true);
    append("alpha", 5, "2024-01-01T00:00:05Z", false);
    append("beta", 20, "2024-01-01T00:00:20Z", false);
    return result;
}
QTableView* history(Workspace& w) {
    return w.findChild<QTableView*>("history");
}
QTableView* pinned(Workspace& w) {
    return w.findChild<QTableView*>("pinnedHistory");
}
Rows& rows(Workspace& w) {
    return *static_cast<Rows*>(history(w)->model());
}
QByteArray contents(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
void verifyOrder(Workspace& w, const std::vector<size_t>& expected) {
    auto& model = rows(w);
    QCOMPARE(model.rowCount(), static_cast<int>(expected.size()));
    for (int i = 0; i < model.rowCount(); ++i) {
        const auto actual = model.at(i);
        QVERIFY(actual);
        QCOMPARE(actual->ordinal, expected.at(static_cast<size_t>(i)));
        QVERIFY(actual->revision == model.revision());
        QCOMPARE(model.position(*actual), i);
        const auto* original = model.lookup(*actual);
        QVERIFY(original);
        QCOMPARE(original->ordinal, actual->ordinal);
        QCOMPARE(model.data(model.index(i, ordinal)).toString(),
                 QString::number(qulonglong(actual->ordinal)));
    }
    QVERIFY(model.snapshot().rows == fixture().rows);
}
void configure(Workspace& w, Scope scope, const std::function<void(QDialog&)>& edits,
               bool commit = true) {
    auto* action = w.findChild<QAction*>("historyLayoutAction");
    QVERIFY(action);
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    bool opened = false;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &w, [&] {
        auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        QVERIFY(d);
        QTimer::singleShot(2000, d, &QDialog::reject);
        QCOMPARE(d->objectName(), QString("historyLayoutDialog"));
        opened = true;
        auto* scopeControl = d->findChild<QComboBox*>("historyLayoutScope");
        QVERIFY(scopeControl);
        scopeControl->setCurrentIndex(scope == Scope::user ? 0 : 1);
        edits(*d);
        if (commit) {
            auto* apply = d->findChild<QPushButton*>("historyApply");
            QVERIFY(apply);
            QVERIFY(apply->isEnabled());
            apply->click();
        } else {
            auto* buttons = d->findChild<QDialogButtonBox*>();
            QVERIFY(buttons);
            buttons->button(QDialogButtonBox::Cancel)->click();
        }
        QVERIFY(!d->isVisible());
    });
    timer.start(40);
    action->trigger();
    QTRY_VERIFY(opened);
}
void setCheck(QDialog& d, const char* name, bool enabled) {
    auto* box = d.findChild<QCheckBox*>(name);
    QVERIFY(box);
    if (box->isChecked() != enabled) {
        QVERIFY(box->isEnabled());
        box->click();
    }
    QCOMPARE(box->isChecked(), enabled);
}
void setNumber(QDialog& d, const char* name, int value) {
    auto* spin = d.findChild<QSpinBox*>(name);
    QVERIFY(spin);
    QVERIFY(value >= spin->minimum() && value <= spin->maximum());
    spin->setValue(value);
    QCOMPARE(spin->value(), value);
}
void setDirection(QDialog& d, const char* name, int index) {
    auto* choice = d.findChild<QComboBox*>(name);
    QVERIFY(choice);
    choice->setCurrentIndex(index);
    QCOMPARE(choice->currentIndex(), index);
}
void moveBefore(QDialog& d, const QString& from, const QString& before) {
    auto* grid = d.findChild<QTableWidget*>("historyColumns");
    auto* up = d.findChild<QPushButton*>("historyMoveUp");
    QVERIFY(grid);
    QVERIFY(up);
    auto locate = [&](const QString& id) {
        for (int r = 0; r < grid->rowCount(); ++r)
            if (auto* item = grid->item(r, 0); item && item->data(Qt::UserRole).toString() == id)
                return r;
        return -1;
    };
    QVERIFY(locate(from) >= 0);
    QVERIFY(locate(before) >= 0);
    QVERIFY(locate(from) > locate(before));
    for (int i = 0; locate(from) > locate(before) && i < grid->rowCount(); ++i) {
        const int previous = locate(from);
        grid->selectRow(previous);
        grid->setCurrentCell(previous, 0);
        QVERIFY(up->isEnabled());
        up->click();
        QCOMPARE(locate(from), previous - 1);
    }
    QVERIFY(locate(from) < locate(before));
}
void checkDefault(Workspace& w, int expectedRouteWidth = -1) {
    auto* table = history(w);
    QVERIFY(table);
    for (int i = ordinal; i <= duration; ++i)
        QCOMPARE(table->isColumnHidden(i), i > body);
    if (expectedRouteWidth >= 0)
        QCOMPARE(table->columnWidth(route), expectedRouteWidth);
    if (auto* anchor = pinned(w))
        QVERIFY(!anchor->isVisible());
    verifyOrder(w, {1, 2, 3, 4, 5, 6, 7});
}
void checkCustom(Workspace& w, bool descending) {
    auto* table = history(w);
    auto* anchor = pinned(w);
    QVERIFY(table);
    QVERIFY(anchor);
    QTRY_VERIFY(anchor->isVisible());
    QCOMPARE(table->model(), anchor->model());
    QCOMPARE(table->selectionModel(), anchor->selectionModel());
    QVERIFY(table->isColumnHidden(route));
    QVERIFY(!anchor->isColumnHidden(route));
    QVERIFY(table->isColumnHidden(body));
    QVERIFY(anchor->isColumnHidden(body));
    QVERIFY(!table->isColumnHidden(method));
    QVERIFY(!table->isColumnHidden(status));
    QVERIFY(!table->isColumnHidden(start));
    QVERIFY(!table->isColumnHidden(duration));
    QCOMPARE(anchor->columnWidth(route), privateWidth);
    QCOMPARE(table->columnWidth(duration), durationWidth);
    QVERIFY(table->horizontalHeader()->visualIndex(duration) <
            table->horizontalHeader()->visualIndex(method));
    auto* summary = w.findChild<QLabel*>("historySortSummary");
    QVERIFY(summary);
    QVERIFY(summary->isVisible());
    const auto message = summary->text();
    const int first = message.indexOf("Source", 0, Qt::CaseInsensitive);
    QVERIFY(first >= 0);
    QVERIFY(message.indexOf("Start", first + 1, Qt::CaseInsensitive) > first);
    if (descending)
        verifyOrder(w, {1, 4, 6, 3, 2, 7, 5});
    else
        verifyOrder(w, {6, 1, 4, 3, 2, 7, 5});
    auto* scroll = table->horizontalScrollBar();
    QTRY_VERIFY(scroll->maximum() > scroll->minimum());
    scroll->setValue(scroll->minimum());
    QCoreApplication::processEvents();
    const auto cell = rows(w).index(0, route);
    const auto fixed = anchor->visualRect(cell);
    QVERIFY(fixed.intersects(anchor->viewport()->rect()));
    const int fixedX = anchor->viewport()->mapToGlobal(fixed.topLeft()).x();
    const int movingX = table->columnViewportPosition(duration);
    scroll->setValue(scroll->maximum());
    QTRY_VERIFY(table->columnViewportPosition(duration) != movingX);
    QCOMPARE(anchor->viewport()->mapToGlobal(anchor->visualRect(cell).topLeft()).x(), fixedX);
    QVERIFY(anchor->visualRect(cell).intersects(anchor->viewport()->rect()));
    scroll->setValue(scroll->minimum());
}
} // namespace

class HistoryLayoutTest : public QObject {
    Q_OBJECT
  private slots:
    void roundTrip();
    void pagingAndPins();
    void localTextEvidence();
};
void HistoryLayoutTest::roundTrip() {
    const auto root = qEnvironmentVariable("MAPP_LAYOUT_TEST_DIR");
    if (root.isEmpty()) {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        for (const auto stage : {"configure", "restore", "afterReset"}) {
            QProcess process;
            auto env = QProcessEnvironment::systemEnvironment();
            env.insert("MAPP_LAYOUT_TEST_DIR", dir.path());
            env.insert("MAPP_LAYOUT_TEST_STAGE", stage);
            process.setProcessEnvironment(env);
            process.setProcessChannelMode(QProcess::MergedChannels);
            process.start(QCoreApplication::applicationFilePath(), {"roundTrip"});
            QVERIFY(process.waitForFinished(60000));
            qInfo().noquote() << process.readAll();
            QCOMPARE(process.exitStatus(), QProcess::NormalExit);
            QCOMPARE(process.exitCode(), 0);
        }
        return;
    }
    const auto stage = qEnvironmentVariable("MAPP_LAYOUT_TEST_STAGE");
    const auto pathA = root + "/a.db", pathB = root + "/b.db", prefPath = root + "/prefs.json";
    if (stage == "configure") {
        for (const auto& path : {pathA, pathB}) {
            mapp::Project project(QFile(path).filesystemFileName());
            QVERIFY(project.save(fixture()));
        }
    }
    Preferences preferences(prefPath);
    QVERIFY(preferences.warning().isEmpty());
    if (stage == "configure")
        QVERIFY(preferences.edit(visibleRows, Scope::user, "", std::int64_t{60}).isEmpty());
    Workspace a(preferences), b(preferences);
    if (stage == "configure") {
        QVERIFY(a.openProject(pathA));
        QVERIFY(b.openProject(pathB));
    } else {
        QVERIFY(b.openProject(pathB));
        QVERIFY(a.openProject(pathA));
    }
    const auto idA = rows(a).revision().project, idB = rows(b).revision().project;
    QVERIFY(idA != idB);
    QCOMPARE(rows(a).revision().number, 1);
    QCOMPARE(rows(b).revision().number, 1);
    for (auto* w : {&a, &b}) {
        w->resize(1050, 700);
        w->show();
        QVERIFY(QTest::qWaitForWindowExposed(w));
    }
    if (stage == "configure") {
        checkDefault(a);
        checkDefault(b);
        configure(b, Scope::user,
                  [](QDialog& d) { setNumber(d, "historyWidth_route", inheritedWidth); });
        checkDefault(a, inheritedWidth);
        checkDefault(b, inheritedWidth);
        auto bytes = contents(prefPath);
        configure(
            a, Scope::project,
            [](QDialog& d) {
                setCheck(d, "historyVisible_text", false);
                setNumber(d, "historyWidth_route", 500);
            },
            false);
        QCOMPARE(contents(prefPath), bytes);
        QVERIFY(!preferences.stored(key, Scope::project, idA));
        configure(
            a, Scope::project,
            [&](QDialog& d) {
                // One valid width and two conflicting ranks cannot partially apply.
                setNumber(d, "historyWidth_route", 211);
                setNumber(d, "historyPriority_route", 1);
                setNumber(d, "historyPriority_start", 1);
                d.findChild<QPushButton*>("historyApply")->click();
                QVERIFY(d.isVisible());
                QVERIFY(!d.findChild<QLabel*>("historyLayoutWarning")->text().isEmpty());
                QCOMPARE(contents(prefPath), bytes);
                QVERIFY(!preferences.stored(key, Scope::project, idA));
            },
            false);
        QCOMPARE(contents(prefPath), bytes);
        checkDefault(a, inheritedWidth);
        history(a)->setCurrentIndex(rows(a).index(3, ordinal));
        QCOMPARE(rows(a).at(history(a)->currentIndex().row())->ordinal, size_t{4});
        configure(a, Scope::project, [](QDialog& d) {
            setCheck(d, "historyVisible_text", false);
            for (const auto field : {"historyVisible_method", "historyVisible_status",
                                     "historyVisible_start", "historyVisible_duration"})
                setCheck(d, field, true);
            setCheck(d, "historyPinned_route", true);
            setNumber(d, "historyWidth_route", privateWidth);
            setNumber(d, "historyWidth_method", 300);
            setNumber(d, "historyWidth_start", 280);
            setNumber(d, "historyWidth_duration", durationWidth);
            moveBefore(d, "duration", "method");
            setNumber(d, "historyPriority_route", 1);
            setNumber(d, "historyPriority_start", 2);
            setDirection(d, "historyDirection_start", 1);
        });
        checkCustom(a, true);
        QVERIFY(history(a)->currentIndex().isValid());
        QCOMPARE(rows(a).at(history(a)->currentIndex().row())->ordinal, size_t{4});
        QCOMPARE(a.findChild<QPlainTextEdit*>("sourcePreview")->toPlainText(),
                 QString("fixture-row-4"));
        checkDefault(b, inheritedWidth);
        configure(a, Scope::project,
                  [](QDialog& d) { setDirection(d, "historyDirection_start", 0); });
        checkCustom(a, false);
        configure(a, Scope::project,
                  [](QDialog& d) { setDirection(d, "historyDirection_start", 1); });
        checkCustom(a, true);
        QVERIFY(preferences.stored(key, Scope::user, ""));
        QVERIFY(preferences.stored(key, Scope::project, idA));
        QVERIFY(!preferences.stored(key, Scope::project, idB));
    } else if (stage == "restore") {
        checkCustom(a, true);
        checkDefault(b, inheritedWidth);
        QVERIFY(preferences.stored(key, Scope::project, idA));
        const auto userBefore = preferences.stored(key, Scope::user, "");
        QVERIFY(userBefore);
        configure(a, Scope::project, [](QDialog& d) {
            auto* reset = d.findChild<QPushButton*>("historyReset");
            QVERIFY(reset);
            reset->click();
        });
        QVERIFY(!preferences.stored(key, Scope::project, idA));
        QVERIFY(preferences.stored(key, Scope::user, "") == userBefore);
        checkDefault(a, inheritedWidth);
        checkDefault(b, inheritedWidth);
    } else {
        QCOMPARE(stage, QString("afterReset"));
        QVERIFY(!preferences.stored(key, Scope::project, idA));
        QVERIFY(!preferences.stored(key, Scope::project, idB));
        checkDefault(a, inheritedWidth);
        checkDefault(b, inheritedWidth);
        configure(b, Scope::user, [](QDialog& d) {
            auto* reset = d.findChild<QPushButton*>("historyReset");
            QVERIFY(reset);
            reset->click();
        });
        QVERIFY(!preferences.stored(key, Scope::user, ""));
        checkDefault(a);
        checkDefault(b);
    }
    QCOMPARE(std::get<std::int64_t>(preferences.resolve(visibleRows, idA).value), 60);
    QCOMPARE(std::get<std::int64_t>(preferences.resolve(visibleRows, idB).value), 60);
    QVERIFY(!contents(prefPath).contains("fixture-row-"));
    QVERIFY(!contents(prefPath).contains(pathA.toUtf8()));
    QVERIFY(!contents(prefPath).contains(pathB.toUtf8()));
}

void HistoryLayoutTest::pagingAndPins() {
    using C = mapp::HistoryColumn;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    Preferences prefs(dir.filePath("prefs.json"));
    auto layout = mapp::default_history_layout();
    layout.columns[0].pinned = true;
    layout.columns[1].pinned = true;
    layout.columns[2].width = 400;
    layout.columns[4].visible = true;
    layout.columns[5].visible = true;
    layout.sort = {{C::start, true}, {C::route, false}};
    QVERIFY(prefs.edit(key, Scope::user, "", mapp::encode_history_layout(layout)).isEmpty());

    // Independent expected order: last known time first, equal times by route then
    // source ordinal, unknown observations last. Sparse identities cross page 256.
    desktop::Snapshot data;
    std::vector<size_t> expected[3][2];
    for (int i = 0; i < 600; ++i) {
        const size_t n = size_t(i) * 2 + 1;
        const auto category = i % 3;
        const auto name = i % 2 == 0 ? "alpha" : "beta";
        mapp::har::Record r{n,
                            "GET",
                            name,
                            200,
                            0,
                            mapp::har::MediaType::text_plain,
                            mapp::har::BodyState::present,
                            "row-" + std::to_string(n)};
        if (category != 2)
            r.timing.emplace().start =
                mapp::har::parse_start_time(category == 0 ? "2024-01-01T00:00:00.000000001Z"
                                                          : "2024-01-01T00:00:00.000000002Z")
                    .value();
        expected[category][i % 2].push_back(n);
        data.rows.push_back(std::move(r));
    }
    std::vector<size_t> order;
    for (int cat : {1, 0, 2})
        for (int group : {0, 1})
            order.insert(order.end(), expected[cat][group].begin(), expected[cat][group].end());
    Workspace w(prefs);
    w.showSource(data, {"sparse", 1}, "Sparse synthetic");
    w.resize(1100, 700);
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    auto* table = history(w);
    auto* fixed = pinned(w);
    QVERIFY(fixed->isVisible());
    QVERIFY(table->isColumnHidden(ordinal));
    QVERIFY(table->isColumnHidden(route));
    QVERIFY(!fixed->isColumnHidden(ordinal));
    QVERIFY(!fixed->isColumnHidden(route));
    QCOMPARE(table->selectionModel(), fixed->selectionModel());
    auto& model = rows(w);
    while (model.canFetchMore())
        model.fetchMore();
    QCOMPARE(model.rowCount(), 600);
    for (int i = 0; i < model.rowCount(); ++i)
        QCOMPARE(model.at(i)->ordinal, order[size_t(i)]);
    const auto original = model.snapshot().rows;
    QVERIFY(original == data.rows);
    auto* scroll = table->verticalScrollBar();
    QTRY_VERIFY(scroll->maximum() > 100);
    scroll->setValue(scroll->maximum() / 2);
    QTRY_COMPARE(table->rowAt(2), fixed->rowAt(2));
    fixed->verticalScrollBar()->setValue(fixed->verticalScrollBar()->maximum() / 3);
    QTRY_COMPARE(table->rowAt(2), fixed->rowAt(2));
    const auto index = model.index(table->rowAt(2) + 1, ordinal);
    auto cell = fixed->visualRect(index);
    QVERIFY(cell.intersects(fixed->viewport()->rect()));
    QTest::mouseClick(fixed->viewport(), Qt::LeftButton, Qt::NoModifier, cell.center());
    QTRY_COMPARE(table->currentIndex().row(), index.row());
    QVERIFY(w.findChild<QLabel*>("details")->text().contains(
        QString("#%1 ").arg(model.at(index.row())->ordinal)));
    auto* reverse = [&]() -> QAction* {
        for (auto* action : w.findChildren<QAction*>())
            if (action->text() == "Reverse source order")
                return action;
        return nullptr;
    }();
    QVERIFY(reverse);
    reverse->trigger();
    while (model.canFetchMore())
        model.fetchMore();
    for (int i = 0; i < model.rowCount(); ++i)
        QCOMPARE(model.at(i)->ordinal, data.rows[data.rows.size() - size_t(i) - 1].ordinal);
    reverse->trigger();
    while (model.canFetchMore())
        model.fetchMore();
    for (int i = 0; i < model.rowCount(); ++i)
        QCOMPARE(model.at(i)->ordinal, order[size_t(i)]);
    const auto savedId = model.at(table->currentIndex().row());
    QVERIFY(savedId);
    auto action = [&](const QString& name) -> QAction* {
        for (auto* command : w.findChildren<QAction*>())
            if (command->text() == name)
                return command;
        return nullptr;
    };
    auto* save = action("Save named view");
    auto* recall = action("Recall named view");
    QVERIFY(save && recall);
    bool saved = false;
    QTimer::singleShot(40, &w, [&] {
        auto* d = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
        QVERIFY(d);
        d->setTextValue("Sort checkpoint");
        saved = true;
        d->accept();
    });
    save->trigger();
    QVERIFY(saved);
    layout.sort = {{C::route, false}};
    const auto newSetting = mapp::encode_history_layout(layout);
    QVERIFY(prefs.edit(key, Scope::user, "", newSetting).isEmpty());
    while (model.canFetchMore())
        model.fetchMore();
    QCOMPARE(model.at(0)->ordinal, size_t{1});
    const auto bytes = contents(dir.filePath("prefs.json"));
    bool recalled = false;
    QTimer::singleShot(40, &w, [&] {
        auto* d = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
        QVERIFY(d);
        QCOMPARE(d->textValue(), QString("Sort checkpoint"));
        recalled = true;
        d->accept();
    });
    recall->trigger();
    QVERIFY(recalled);
    while (model.canFetchMore())
        model.fetchMore();
    for (int i = 0; i < model.rowCount(); ++i)
        QCOMPARE(model.at(i)->ordinal, order[size_t(i)]);
    QVERIFY(model.at(table->currentIndex().row()) == savedId);
    QCOMPARE(contents(dir.filePath("prefs.json")), bytes);
    QVERIFY(prefs.stored(key, Scope::user, "") == Value{newSetting});
    auto* filter = w.findChild<QLineEdit*>("filter");
    QVERIFY(filter);
    filter->setText("beta");
    std::vector<size_t> filtered;
    for (int cat : {1, 0, 2})
        filtered.insert(filtered.end(), expected[cat][1].begin(), expected[cat][1].end());
    while (model.canFetchMore())
        model.fetchMore();
    QCOMPARE(model.rowCount(), 300);
    for (int i = 0; i < model.rowCount(); ++i)
        QCOMPARE(model.at(i)->ordinal, filtered[size_t(i)]);
    auto* configured = action("Use configured sorting");
    QVERIFY(configured);
    configured->trigger();
    while (model.canFetchMore())
        model.fetchMore();
    QCOMPARE(model.rowCount(), 300);
    for (int i = 0; i < model.rowCount(); ++i)
        QCOMPARE(model.at(i)->ordinal, size_t(i) * 4 + 3);
    QCOMPARE(contents(dir.filePath("prefs.json")), bytes);
    QVERIFY(model.snapshot().rows == original);
}

void HistoryLayoutTest::localTextEvidence() {
    using C = mapp::HistoryColumn;
    Rows model;
    model.setSort({{C::status, true}, {C::duration, false}});
    auto local = texts("before", "after");
    QVERIFY(local.policy == "desktop-pair-v1");
    model.reset(local, {"local", 1});
    for (int row = 0; row < 2; ++row) {
        QCOMPARE(model.data(model.index(row, method)).toString(), QString("Missing"));
        QCOMPARE(model.data(model.index(row, status)).toString(), QString("Missing"));
        QCOMPARE(model.data(model.index(row, start)).toString(), QString("Missing"));
        QCOMPARE(model.data(model.index(row, duration)).toString(), QString("Missing"));
        QCOMPARE(model.at(row)->ordinal, size_t(row + 1));
    }
    auto approved = fixture();
    approved.rows.front().duration_ms = 0;
    model.setSort({});
    model.reset(approved, {"http", 1});
    QCOMPARE(model.data(model.index(0, method)).toString(), QString("GET"));
    QCOMPARE(model.data(model.index(0, status)).toString(), QString("200"));
    QCOMPARE(model.data(model.index(0, duration)).toString(), QString("0"));
    QVERIFY(model.snapshot().rows == approved.rows);
}

QTEST_MAIN(HistoryLayoutTest)
#include "history_layout_test.moc"
