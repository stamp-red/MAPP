#include "preference_transfer_dialog.hpp"
#include "workspace.hpp"
#include <QAccessible>
#include <QComboBox>
#include <QFutureWatcher>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStatusBar>
#include <QTableWidget>
#include <QThreadPool>
#include <QtTest>
#include <algorithm>
#include <atomic>
#include <latch>
#include <mutex>

using namespace desktop;
namespace {
// Compare multisets of complete runs. Preserve order and repetitions within a run.
using Trace = QList<QByteArray>;
using Sample = QList<Trace>;
bool sameRuns(const Sample& a, const Sample& b) {
    return std::is_permutation(a.begin(), a.end(), b.begin(), b.end());
}

struct Observer {
    Trace& trace;
    bool enabled = true;
    void record(QJsonArray event) {
        if (enabled)
            trace.append(QJsonDocument(event).toJson(QJsonDocument::Compact));
    }

#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    static inline Observer* current = nullptr;
    QAccessible::UpdateHandler previous;
    static void update(QAccessibleEvent* event) {
        if (event->type() == QAccessible::Announcement) {
            auto* announcement = static_cast<QAccessibleAnnouncementEvent*>(event);
            current->record(
                {"announcement", announcement->message(), int(announcement->politeness())});
        }
        if (current->previous)
            current->previous(event);
    }
    explicit Observer(Trace& output) : trace(output) {
        current = this;
        previous = QAccessible::installUpdateHandler(update);
    }
    ~Observer() {
        QAccessible::installUpdateHandler(previous);
        current = nullptr;
    }
#else
    explicit Observer(Trace& output) : trace(output) {}
#endif
};

QJsonArray cells(const QAbstractItemModel& model) {
    QJsonArray rows;
    for (int i = 0; i < model.rowCount(); ++i) {
        QJsonArray row;
        for (int j = 0; j < model.columnCount(); ++j) {
            const auto cell = model.index(i, j);
            row.append(
                QJsonArray{cell.data().toString(), cell.data(Qt::AccessibleTextRole).toString()});
        }
        rows.append(row);
    }
    return rows;
}

struct Pending {
    std::latch started{1}, waiting{1};
    std::once_flag released;
    std::atomic<bool> stopped{false};
    void release() {
        std::call_once(released, [&] { waiting.count_down(); });
    }
    ~Pending() {
        release();
        QThreadPool::globalInstance()->waitForDone();
    }
};

void saveView(Workspace& w, const QString& name) {
    QTimer answer;
    answer.setSingleShot(true);
    QObject::connect(&answer, &QTimer::timeout, &w, [&] {
        auto* dialog = w.findChild<QInputDialog*>();
        if (dialog) {
            dialog->setTextValue(name);
            dialog->accept();
        }
    });
    answer.start(0);
    QTest::keyClick(w.focusWidget(), Qt::Key_S, Qt::ControlModifier);
    QVERIFY(w.statusBar()->currentMessage().startsWith("View saved"));
}

void exportRows(Workspace& w, Preferences& prefs, const Rows& rows, const QString& path,
                Observer& observer) {
    // Exercise the production export dialog and file writer with a fixed local destination.
    QTimer choose;
    choose.setSingleShot(true);
    QObject::connect(&choose, &QTimer::timeout, &w, [&] {
        auto* dialog = w.findChild<QDialog*>("preferenceExportDialog");
        QVERIFY(dialog);
        QTimer::singleShot(2000, dialog, &QDialog::reject);
        auto* scope = dialog->findChild<QComboBox*>("transferScope");
        auto* entries = dialog->findChild<QTableWidget*>("transferEntries");
        auto* save = dialog->findChild<QPushButton*>("transferApply");
        QVERIFY(scope && entries && save);
        scope->setCurrentText("Project");
        QCOMPARE(entries->rowCount(), 1);
        observer.record({"export choices", cells(*entries->model())});
        auto* item = entries->item(0, 0);
        QVERIFY(item);
        QCOMPARE(item->data(Qt::UserRole).toString(), QString::fromLatin1(visibleRows));
        item->setCheckState(Qt::Checked);
        QVERIFY(save->isEnabled());
        save->click();
    });
    auto current = [&] { return rows.revision().project; };
    choose.start(0);
    QVERIFY(showPreferenceExport(&w, prefs, path, current(), current));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto bytes = file.readAll();
    observer.record({"export bytes", QString::fromLatin1(bytes.toHex())});
    QCOMPARE(bytes, QByteArray(R"(["mapp-preferences",1,[["tables.visible_rows",60]]])"));
}

void exercise(const QTemporaryDir& root, bool alternate, Trace& trace) {
    const auto a = root.filePath("A.db"), b = root.filePath("B.db");
    const auto destination = root.filePath("export.json");
    QVERIFY(QFile::copy(root.filePath("B-empty.db"), b));
    const auto idA = mapp::Project::read_existing_id(QFile(a).filesystemFileName());
    Preferences prefs(root.filePath("preferences.json"));
    const std::string marker = alternate ? "OTHER_ORANGE" : "OTHER_BLUE";
    {
        mapp::Project other(QFile(b).filesystemFileName(), mapp::Project::Open::existing);
        auto data = texts(marker, marker + "-second");
        if (!alternate)
            data.rows.pop_back();
        data.rows.front().route = marker;
        QVERIFY(other.save(data));
        QVERIFY(
            prefs.edit(visibleRows, Scope::project, other.id(), std::int64_t(alternate ? 90 : 80))
                .isEmpty());
    }
    QVERIFY(prefs.edit(visibleRows, Scope::project, idA, std::int64_t{60}).isEmpty());

    Pending job;
    Workspace w(prefs, [&](const QString& name, std::stop_token token) -> std::optional<Snapshot> {
        if (name == "A-invalid")
            return {};
        job.started.count_down();
        job.waiting.wait();
        job.stopped.store(token.stop_requested());
        return texts(marker + "-late", marker + "-late");
    });
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto* history = w.findChild<QTableView*>("history");
    auto* filter = w.findChild<QLineEdit*>("filter");
    auto* preview = w.findChild<QPlainTextEdit*>("sourcePreview");
    QVERIFY(history && filter && preview);
    const auto& rows = *static_cast<Rows*>(history->model());
    Observer observer(trace);
    QObject connections;
    QObject::connect(w.statusBar(), &QStatusBar::messageChanged, &connections,
                     [&](const QString& message) { observer.record({"status", message}); });
    QObject::connect(&w, &QWidget::windowTitleChanged, &connections,
                     [&](const QString& title) { observer.record({"title", title}); });
    QObject::connect(filter, &QLineEdit::textChanged, &connections,
                     [&](const QString& text) { observer.record({"query", text}); });
    QObject::connect(preview, &QPlainTextEdit::textChanged, &connections,
                     [&] { observer.record({"preview", preview->toPlainText()}); });
    QObject::connect(&rows, &QAbstractItemModel::modelReset, &connections,
                     [&] { observer.record({"reset", qint64(rows.total()), cells(rows)}); });
    QObject::connect(history->selectionModel(), &QItemSelectionModel::currentRowChanged,
                     &connections,
                     [&](const QModelIndex& index) { observer.record({"row", index.row()}); });

    auto checkpoint = [&](const QString& action) {
        QCoreApplication::processEvents();
        QCOMPARE(rows.revision().project, idA);
        QJsonArray menu;
        for (auto* section : w.menuBar()->findChildren<QMenu*>())
            for (auto* entry : section->actions())
                menu.append(entry->text());
        QVERIFY(!menu.isEmpty());
        const auto revision = static_cast<qint64>(rows.revision().number);
        observer.record({action, w.windowTitle(), revision, rows.total(), cells(rows),
                         history->currentIndex().row(), filter->text(), preview->toPlainText(),
                         w.statusBar()->currentMessage(), menu});
        observer.record({"autocomplete", filter->completer() != nullptr});
        QVERIFY(!filter->completer());
        for (auto name : {"title", "visibleRows", "details", "slots", "summary"}) {
            auto* label = w.findChild<QLabel*>(name);
            QVERIFY(label);
            observer.record({name, label->text(), label->toolTip()});
        }
        for (auto* widget : QList<QWidget*>{history, filter, preview, w.statusBar()}) {
            auto* api = QAccessible::queryAccessibleInterface(widget);
            QVERIFY(api);
            observer.record({"accessible", widget->objectName(), api->text(QAccessible::Name),
                             api->text(QAccessible::Description), api->text(QAccessible::Value)});
        }
    };

    QVERIFY(w.openProject(a));
    checkpoint("opened");
    QCOMPARE(rows.rowCount(), 2);
    filter->setFocus();
    QTest::keyClicks(filter, "bef");
    QCOMPARE(rows.rowCount(), 1);
    checkpoint("filtered");
    saveView(w, "first view");
    checkpoint("saved");

    observer.enabled = false;
    QVERIFY(w.openProject(b));
    QCOMPARE(rows.rowCount(), alternate ? 2 : 1);
    QCOMPARE(preview->toPlainText(), QString::fromStdString(marker));
    filter->setText("OTHER_");
    history->setFocus();
    saveView(w, "other view");
    w.openLarge("B-pending");
    QTRY_VERIFY_WITH_TIMEOUT(job.started.try_wait(), 5000);
    auto* watcher = w.findChild<QFutureWatcherBase*>();
    QVERIFY(watcher);
    QSignalSpy finished(watcher, &QFutureWatcherBase::finished);
    w.closeProject();

    observer.enabled = true;
    QVERIFY(w.openProject(a));
    checkpoint("returned");
    QCOMPARE(rows.rowCount(), 2);
    QVERIFY(filter->text().isEmpty());
    QSignalSpy resets(&rows, &QAbstractItemModel::modelReset);
    QSignalSpy status(w.statusBar(), &QStatusBar::messageChanged);
    QSignalSpy previews(preview, &QPlainTextEdit::textChanged);
    job.release();
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 5000);
    QVERIFY(job.stopped.load());
    checkpoint("late completion");
    QCOMPARE(resets.size(), 0);
    QCOMPARE(status.size(), 0);
    QCOMPARE(previews.size(), 0);
    QCOMPARE(preview->toPlainText(), "A-first");

    // A named view belongs only to its original source session.
    QTimer dismiss;
    dismiss.setSingleShot(true);
    QObject::connect(&dismiss, &QTimer::timeout, &w, [&] {
        if (auto* dialog = w.findChild<QInputDialog*>())
            dialog->reject();
    });
    dismiss.start(0);
    QTest::keyClick(history, Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
    dismiss.stop();
    QVERIFY(w.statusBar()->currentMessage().startsWith("Use Ctrl+S"));
    checkpoint("recall");
    w.openLarge("A-invalid");
    QCOMPARE(w.statusBar()->currentMessage(), "Checking and reading Large v1…");
    QTRY_VERIFY(w.statusBar()->currentMessage().startsWith("Use the original"));
    checkpoint("task error");
    QVERIFY(!w.openProject(root.filePath("missing")));
    QVERIFY(w.statusBar()->currentMessage().startsWith("Project file missing"));
    checkpoint("validation error");
    w.closeProject();
    QVERIFY(w.openProject(a));
    checkpoint("reopened");
    exportRows(w, prefs, rows, destination, observer);
    checkpoint("exported");
    for (const auto& event : trace)
        QVERIFY(!event.contains("OTHER_"));
    QVERIFY(QFile::remove(destination));
    QVERIFY(QFile::remove(b));
}
} // namespace

class IsolationTest final : public QObject {
    Q_OBJECT
  private slots:
    void iso01() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        {
            mapp::Project a(QFile(root.filePath("A.db")).filesystemFileName());
            QVERIFY(a.save(texts("A-first", "A-second")));
            mapp::Project b(QFile(root.filePath("B-empty.db")).filesystemFileName());
        }
        Sample blue(2), orange(2);
        for (int i = 0; i < 2; ++i) {
            exercise(root, false, blue[i]);
            exercise(root, true, orange[i]);
            QVERIFY(!blue[i].empty());
            QCOMPARE(blue[i], orange[i]);
        }
        QCOMPARE(blue.front(), blue.back());
        QVERIFY(sameRuns(blue, orange));
        // A transient extra event must fail comparison even when the final state matches.
        auto changed = orange;
        changed.front().insert(1, R"(["status","OTHER_BLUE"])");
        QVERIFY(!sameRuns(blue, changed));
        qInfo() << "ISO-01 events per run" << blue.front().size() << "Qt accessibility active"
                << QAccessible::isActive();
    }
    void iso02() {
        const Sample linked{{"0", "0"}, {"1", "1"}}, crossed{{"0", "1"}, {"1", "0"}};
        for (int position = 0; position < 2; ++position) {
            auto column = [&](const Sample& sample) {
                Sample values;
                for (const auto& run : sample)
                    values.append(Trace{run.at(position)});
                return values;
            };
            QVERIFY(sameRuns(column(linked), column(crossed)));
        }
        QVERIFY(!sameRuns(linked, crossed));
        QVERIFY(sameRuns(linked, Sample{linked.back(), linked.front()}));
    }
};
QTEST_MAIN(IsolationTest)
#include "isolation_test.moc"
