#include "bundle_reader.hpp"
#include "mapp/accounting.hpp"
#include "mapp/bundle.hpp"
#include "mapp/detail/classify.hpp"
#include "mapp/import_revision.hpp"
#include "mapp/report.hpp"
#include "workspace.hpp"
#include <QAbstractTextDocumentLayout>
#include <QAccessible>
#include <QScopeGuard>
#include <QStyleHints>
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
#include <QAccessibilityHints>
#endif
#include <QCryptographicHash>
#include <QProcess>
#include <QTableWidget>
#include <QtTest>
#include <limits>
#include <sstream>
#include <utility>
class DesktopTest : public QObject {
    Q_OBJECT
  private slots:
    void welcome();
    void keyboard();
    void regions();
    void displayMatrix_data();
    void displayMatrix();
    void linkStates();
    void emptyViews();
    void receivedBundle();
    void bundleCompatibility();
    void readingView();
    void offlineReport();
    void printReport();
    void navigation();
    void savedFields();
    void document();
    void localDocuments();
    void documentFallback_data();
    void documentFallback();
    void textRepresentations();
    void textRepresentationLimits_data();
    void textRepresentationLimits();
    void fieldComparison();
    void timeline();
    void savedTimeline();
    void phaseTimeline();
    void filteredTimeline();
    void hexNavigation();
    void hexBoundaries();
    void fieldRepresentations();
    void scrolledNavigation_data();
    void scrolledNavigation();
    void profiles();
    void recompute();
    void jsonDifferences();
    void paging();
    void large();
    void otherInputs();
};
QTEST_MAIN(DesktopTest)
#include "test.moc"
#include <QAbstractItemModelTester>
#include <QCheckBox>
#include <QComboBox>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSplitter>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTextBlock>
#include <QTextBrowser>
#include <QToolButton>
#include <QTreeWidget>

using namespace desktop;
namespace {
void key(Qt::Key code, Qt::KeyboardModifiers mods = Qt::NoModifier) {
    QVERIFY(QApplication::focusWidget());
    QTest::keyClick(QApplication::focusWidget(), code, mods);
    QCoreApplication::processEvents();
}
void type(QString text) {
    QVERIFY(QApplication::focusWidget());
    QTest::keyClicks(QApplication::focusWidget(), text);
}
QString label(QWidget& w, QString name) {
    return w.findChild<QLabel*>(name)->text();
}
void modal(QString text, Qt::Key exit = Qt::Key_Return) {
    QTimer::singleShot(50, qApp, [=] {
        auto* dialog = QApplication::activeModalWidget();
        QVERIFY(dialog);
        dialog->activateWindow();
        QTest::qWait(25);
        QTimer::singleShot(800, dialog, [dialog] {
            dialog->close();
            QFAIL("Key did not close dialog");
        });
        if (!text.isEmpty())
            type(text);
        QTest::keyClick(dialog->focusWidget(), exit);
    });
}
void capture(QWidget& w, QString name) {
    auto folder = qEnvironmentVariable("MAPP_SHOTS");
    if (folder.isEmpty())
        return;
    QTest::qWait(60);
    QVERIFY(w.grab().save(folder + "/" + name + ".png"));
}
Snapshot synthetic(int count) {
    Snapshot s;
    for (int i = 1; i <= count; ++i) {
        s.rows.push_back({size_t(i), "GET", "same", 200, 1, mapp::har::MediaType::text_plain,
                          mapp::har::BodyState::present, "duplicate"});
    }
    return s;
}
} // namespace
void DesktopTest::timeline() {
    applyTheme();
    Workspace w;
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto sample = synthetic(2);
    // The History projection treats a non-finite value as unavailable.
    sample.rows[0].duration_ms = std::numeric_limits<double>::quiet_NaN();
    sample.rows[1].duration_ms = 0;
    w.showSource(std::move(sample), {"timing", 7}, "Two observations");
    key(Qt::Key_T, Qt::ControlModifier);
    auto* dialog = w.findChild<QDialog*>("durationTimeline");
    QVERIFY(dialog && dialog->isVisible());
    auto* chart = dialog->findChild<QTableView*>("durationRows");
    auto* groups = dialog->findChild<QTableView*>("durationGroups")->model();
    QTRY_VERIFY(chart->hasFocus());
    QCOMPARE(chart->model()->rowCount(), 2);
    QCOMPARE(chart->model()->index(0, 3).data().toString(), "Missing");
    QCOMPARE(chart->model()->index(1, 3).data(Qt::AccessibleTextRole).toString(), "0");
    QCOMPARE(groups->rowCount(), 1);
    QCOMPARE(groups->index(0, 0).data().toString(), "same");
    QCOMPARE(groups->index(0, 1).data().toInt(), 2);
    QCOMPARE(groups->index(0, 2).data().toInt(), 1);
    QCOMPARE(groups->index(0, 3).data().toInt(), 1);
    QCOMPARE(groups->index(0, 4).data().toString(), "0");
    QCOMPARE(groups->index(0, 5).data().toString(), "0");
    key(Qt::Key_Down);
    QCOMPARE(chart->currentIndex().row(), 1);
    key(Qt::Key_Tab);
    QTRY_VERIFY(w.findChild<QTableView*>("durationGroups")->hasFocus());
    key(Qt::Key_Escape);
    QTRY_VERIFY(w.findChild<QTableView*>("history")->hasFocus());
    key(Qt::Key_D, Qt::ControlModifier);
    key(Qt::Key_T, Qt::ControlModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    groups = QApplication::activeModalWidget()->findChild<QTableView*>("durationGroups")->model();
    QCOMPARE(groups->index(0, 0).data().toString(), "(Unlabelled)");
    QCOMPARE(groups->index(0, 2).data().toInt(), 0);
    QCOMPARE(groups->index(0, 3).data().toInt(), 2);
    QCOMPARE(groups->index(0, 4).data().toString(), "Missing");
    w.showSource(synthetic(1), {"replacement", 1}, "Replacement");
    QTRY_VERIFY(!QApplication::activeModalWidget());
}

void DesktopTest::savedTimeline() {
    applyTheme();
    QTemporaryDir root;
    const auto path = root.filePath("timing.db");
    {
        std::istringstream input(R"({"log":{"version":"1.2","entries":[
          {"request":{"method":"GET"},"response":{"status":200},"time":12.5,
           "startedDateTime":"2024-03-01T01:00:00.123000001+01:00","timings":{"dns":-1}},
          {"request":{"method":"GET"},"response":{"status":200},"time":0,
           "startedDateTime":"2024-03-01T00:00:00.123Z","timings":{"dns":0}},
          {"request":{"method":"GET"},"response":{"status":200},"time":6.25},
          {"request":{"method":"GET"},"response":{"status":200},"time":4,
           "startedDateTime":"2024-02-29T19:00:00.123-05:00"}
        ]}})");
        mapp::har::DetailReview details;
        for (size_t i = 1; i <= 4; ++i)
            details[i].timing = true;
        const auto approve = [](size_t i) {
            return mapp::har::Approval{"GET", i <= 2 ? "basket" : "delivery"};
        };
        auto data = mapp::har::import_archive(input, approve, {}, details);
        mapp::Project file(QFile(path).filesystemFileName());
        QVERIFY(file.save(std::get<Snapshot>(data)));
    }
    Preferences prefs(root.filePath("preferences.json"));
    Workspace w(prefs);
    QVERIFY(w.openProject(path));
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    key(Qt::Key_T, Qt::ControlModifier);
    auto* dialog = w.findChild<QDialog*>("durationTimeline");
    QVERIFY(dialog);
    auto* points = dialog->findChild<QTableView*>("durationRows")->model();
    auto* groups = dialog->findChild<QTableView*>("durationGroups")->model();
    QCOMPARE(points->rowCount(), 4);
    const int expected[] = {2, 4, 1, 3};
    for (int i = 0; i < 4; ++i)
        QCOMPARE(points->index(i, 0).data().toInt(), expected[i]);
    QCOMPARE(points->index(2, 2).data().toString(), "2024-03-01T01:00:00.123000001+01:00");
    QCOMPARE(points->index(3, 2).data().toString(), "Missing");
    QCOMPARE(points->index(3, 4).data(Qt::UserRole).toDouble(), 0.5);
    QCOMPARE(groups->rowCount(), 2);
    QCOMPARE(groups->index(0, 2).data().toInt(), 2);
    QCOMPARE(groups->index(0, 5).data().toString(), "12.5");
    QCOMPARE(groups->index(1, 0).data().toString(), "delivery");
    QCOMPARE(groups->index(1, 4).data().toString(), "4");
    capture(*dialog, "timeline");
    auto* metric = dialog->findChild<QComboBox*>("durationMetric");
    metric->setCurrentText("Phase · dns");
    QCOMPARE(points->rowCount(), 4);
    QCOMPARE(points->index(0, 3).data().toString(), "0");
    QCOMPARE(points->index(2, 3).data().toString(), "Missing");
    QCOMPARE(groups->index(0, 2).data().toInt(), 1);
    QCOMPARE(groups->index(0, 3).data().toInt(), 1);
    QCOMPARE(groups->index(1, 2).data().toInt(), 0);
    QVERIFY(label(w, "durationCounts").endsWith("Missing  3"));
    w.closeProject();
    QTRY_VERIFY(!QApplication::activeModalWidget());
}

void DesktopTest::phaseTimeline() {
    applyTheme();
    QTemporaryDir root;
    const auto path = root.filePath("phases.db");
    {
        std::istringstream input(R"({"log":{"version":"1.2","entries":[
          {"request":{"method":"GET"},"response":{"status":200},"time":30,
           "startedDateTime":"2024-03-01T01:00:00.004999999+01:00",
           "timings":{"blocked":0,"dns":1,"connect":3,"ssl":-1,"send":2,"wait":10,"receive":2}},
          {"request":{"method":"GET"},"response":{"status":200},"time":22.25,
           "startedDateTime":"2024-02-29T23:59:59.999999999Z",
           "timings":{"blocked":2,"dns":3,"connect":6,"ssl":4,"send":1,"wait":5,"receive":3}},
          {"request":{"method":"GET"},"response":{"status":200},"time":4,
           "startedDateTime":"2024-03-01T00:00:00.009999999Z",
           "timings":{"blocked":1,"dns":-1,"connect":2,"ssl":0,"send":0,"wait":1,"receive":0}},
          {"request":{"method":"GET"},"response":{"status":200},"time":4,
           "timings":{"blocked":0,"dns":1,"connect":1,"send":0,"wait":2,"receive":0}},
          {"request":{"method":"GET"},"response":{"status":200},"time":0,
           "startedDateTime":"2024-03-01T00:00:00Z"}
        ]}})");
        mapp::har::DetailReview details;
        for (size_t i = 1; i <= 5; ++i)
            details[i].timing = true;
        auto approved = [](size_t) { return mapp::har::Approval{"GET", "delivery"}; };
        auto data = mapp::har::import_archive(input, approved, {}, details);
        mapp::Project file(QFile(path).filesystemFileName());
        QVERIFY(file.save(std::get<Snapshot>(data)));
    }
    Preferences prefs(root.filePath("phases.json"));
    Workspace w(prefs);
    QVERIFY(w.openProject(path));
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    key(Qt::Key_T, Qt::ControlModifier);
    auto* dialog = w.findChild<QDialog*>("durationTimeline");
    QVERIFY(dialog);
    auto* chart = dialog->findChild<QTableView*>("phaseRows");
    auto* details = dialog->findChild<QTableWidget*>("phaseDetails");
    auto* order = dialog->findChild<QComboBox*>("phaseOrder");
    QVERIFY(chart && details && order);
    key(Qt::Key_Tab, Qt::ControlModifier);
    QTRY_VERIFY(chart->hasFocus());
    auto* model = chart->model();
    QCOMPARE(model->rowCount(), 5);
    auto value = [&](int row, int col) { return model->index(row, col).data().toString(); };
    auto cell = [&](int row, int col) { return details->item(row, col)->text(); };
    QCOMPARE(value(0, 0), "2");
    QCOMPARE(value(1, 5).toDouble(), 0.000001);
    QCOMPARE(value(2, 0), "1");
    QCOMPARE(value(2, 5), "5");
    QCOMPARE(value(0, 5), "0");
    QCOMPARE(value(0, 6), "22.25");
    QCOMPARE(value(0, 7), "20");
    QCOMPARE(cell(0, 2), value(0, 6));
    QCOMPARE(cell(8, 2), value(0, 7));
    QCOMPARE(cell(3, 0), "connect");
    QCOMPARE(cell(3, 1), "5");
    QCOMPARE(cell(3, 2), "6");
    QCOMPARE(cell(4, 0), "ssl");
    QCOMPARE(cell(4, 1), "Unknown");
    QCOMPARE(cell(4, 2), "4");
    QCOMPARE(cell(5, 1), "11");
    const int axis = model->columnCount() - 1;
    QVERIFY(model->headerData(axis, Qt::Horizontal).toString().contains("0 to 35 ms"));
    QCOMPARE(model->index(0, axis).data(Qt::AccessibleTextRole).toString(),
             "blocked 2, dns 3, connect 6, ssl 4, send 1, wait 5, receive 3");
    // Measure both overlapping recorded bars on the shared 35 ms axis before and after sorting.
    auto checkStart = [&](int row, int offset) {
        const auto rect = chart->visualRect(model->index(row, axis));
        auto image = chart->viewport()->grab(rect).toImage();
        const auto scale = image.devicePixelRatio();
        const auto role =
            row == chart->currentIndex().row() ? QPalette::HighlightedText : QPalette::Text;
        int first = 0;
        while (first < image.width() &&
               image.pixelColor(first, qRound(5 * scale)) != chart->palette().color(role))
            ++first;
        const auto expected = 6 + qRound((rect.width() - 13) * offset / 35.);
        QVERIFY(qAbs(first / scale - expected) <= 1);
    };
    checkStart(0, 0);
    checkStart(2, 5);
    capture(*dialog, "phases");
    key(Qt::Key_Backtab, Qt::ShiftModifier);
    QTRY_VERIFY(order->hasFocus());
    key(Qt::Key_Down);
    key(Qt::Key_Tab);
    QTRY_VERIFY(chart->hasFocus());
    QCOMPARE(chart->currentIndex().row(), 1);
    QCOMPARE(value(0, 0), "1");
    QCOMPARE(value(0, 5), "5");
    QCOMPARE(value(1, 0), "2");
    QCOMPARE(value(1, 5), "0");
    checkStart(1, 0);
    checkStart(0, 5);
    key(Qt::Key_Up);
    QCOMPARE(cell(0, 1), value(0, 5));
    QCOMPARE(cell(1, 2), "0");
    QCOMPARE(cell(4, 2), "Unknown");
    QVERIFY(model->index(0, axis).data(Qt::AccessibleTextRole).toString().contains("ssl Unknown"));
    QCOMPARE(cell(8, 2), "18");
    key(Qt::Key_Down);
    key(Qt::Key_Down);
    QVERIFY(label(*dialog, "phaseRecord").contains("#3"));
    QCOMPARE(cell(2, 2), "Unknown");
    QCOMPARE(cell(3, 1), "Unknown");
    QCOMPARE(cell(3, 2), "2");
    QCOMPARE(cell(8, 2), value(2, 7));
    QCOMPARE(cell(8, 2), "Unknown");
    key(Qt::Key_Tab);
    QTRY_VERIFY(details->hasFocus());
    key(Qt::Key_Down);
    key(Qt::Key_Down);
    key(Qt::Key_Right);
    key(Qt::Key_Right);
    QCOMPARE(details->currentItem()->text(), "Unknown");
    auto* api = QAccessible::queryAccessibleInterface(details);
    QVERIFY(api && api->tableInterface());
    auto* accessible = api->tableInterface()->cellAt(2, 2);
    QVERIFY(accessible);
    QCOMPARE(accessible->text(QAccessible::Name), "Unknown");
    key(Qt::Key_Backtab, Qt::ShiftModifier);
    key(Qt::Key_Down);
    QCOMPARE(value(3, axis), "Start unknown");
    QCOMPARE(cell(0, 1), "Unknown");
    QCOMPARE(cell(8, 2), "4");
    key(Qt::Key_Tab, Qt::ControlModifier);
    auto* durations = dialog->findChild<QTableView*>("durationRows");
    QTRY_VERIFY(durations->hasFocus());
    QCOMPARE(durations->currentIndex().data().toInt(), 4);
    key(Qt::Key_Escape);
    QTRY_VERIFY(!QApplication::activeModalWidget());
}

void DesktopTest::filteredTimeline() {
    Workspace w;
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto sample = synthetic(Rows::page + 3);
    sample.rows.front().route = "different";
    sample.rows.back().route = "same/unapproved";
    w.showSource(std::move(sample), {"large", 1}, "Filtered");
    auto* filter = w.findChild<QLineEdit*>("filter");
    filter->setText("absent");
    key(Qt::Key_T, Qt::ControlModifier);
    QVERIFY(w.statusBar()->currentMessage().contains("Clear"));
    filter->setText("same");
    key(Qt::Key_R, Qt::ControlModifier);
    key(Qt::Key_T, Qt::ControlModifier);
    auto* dialog = w.findChild<QDialog*>("durationTimeline");
    QVERIFY(dialog);
    auto* chart = dialog->findChild<QTableView*>("durationRows")->model();
    auto* groups = dialog->findChild<QTableView*>("durationGroups")->model();
    QCOMPARE(chart->rowCount(), Rows::page + 2);
    QCOMPARE(chart->index(0, 0).data().toInt(), 2);
    QCOMPARE(chart->index(Rows::page + 1, 1).data().toString(), "(Unlabelled)");
    QCOMPARE(groups->rowCount(), 2);
    QCOMPARE(groups->index(1, 2).data().toInt(), Rows::page + 1);
    QCOMPARE(w.findChild<QTableView*>("history")->model()->rowCount(), Rows::page);
}

void DesktopTest::readingView() {
    applyTheme();
    QTemporaryDir root;
    Preferences prefs(root.filePath("appearance.json"));
    Workspace w(prefs);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    w.showSource(texts("first\nrepeat\nrepeat\nfine\n", "repeat\nrepeat\ndone\n"), {"synthetic", 4},
                 "Repeated text");
    const auto ctrl = Qt::ControlModifier;
    key(Qt::Key_A, Qt::AltModifier);
    key(Qt::Key_Down);
    key(Qt::Key_B, Qt::AltModifier);
    key(Qt::Key_Return, ctrl);
    auto* original = w.findChild<QTableView*>("comparison");
    original->setCurrentIndex(original->model()->index(2, 1));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    QVERIFY(prefs.edit("appearance.high_contrast", Scope::user, "", true).isEmpty());
    const auto start = original->fontMetrics().height();
    for (int i = 0; i < 4; ++i)
        key(Qt::Key_Equal, ctrl);
    QVERIFY(original->fontMetrics().height() >= 1.8 * start);
    auto gap = original->model()->index(0, 1);
    QCOMPARE(gap.data(Qt::BackgroundRole).value<QBrush>(), original->palette().alternateBase());
    const auto omitted = gap.data(Qt::FontRole).value<QFont>();
    QVERIFY(omitted.strikeOut());
    QCOMPARE(omitted.pointSizeF(), original->font().pointSizeF());
    key(Qt::Key_L, ctrl | Qt::ShiftModifier);
    auto* dialog = QApplication::activeModalWidget();
    QVERIFY(dialog && dialog->objectName() == "readingView");
    dialog->resize(360, 560);
    auto* table = dialog->findChild<QTableView*>("readingRows");
    auto* detail = dialog->findChild<QPlainTextEdit*>("readingDetail");
    auto* fold = dialog->findChild<QCheckBox*>("foldLines");
    QTRY_VERIFY(table->hasFocus());
    QCOMPARE(dialog->width(), 360);
    QCOMPARE(table->palette().base().color(), w.palette().base().color());
    QVERIFY(table->fontMetrics().height() >= 1.8 * dialog->fontMetrics().height());
    QCOMPARE(dialog->findChild<QComboBox*>("readingZoom")->currentText(), "200%");
    QCOMPARE(table->model()->columnCount(), 1);
    QCOMPARE(table->model()->rowCount(), 5);
    QCOMPARE(table->currentIndex().row(), 2);
    auto announced = [&] {
        auto* api = QAccessible::queryAccessibleInterface(table);
        auto* grid = api ? api->tableInterface() : nullptr;
        auto* cell = grid ? grid->cellAt(table->currentIndex().row(), 0) : nullptr;
        return cell ? cell->text(QAccessible::Name) : QString();
    };
    QCOMPARE(announced(), "A line 3. B line 2. ● Required");
    fold->setFocus();
    key(Qt::Key_Space);
    QCOMPARE(table->model()->rowCount(), 4);
    QCOMPARE(announced(), "A lines 2 to 3. B lines 1 to 2. Folded 2 unchanged lines");
    capture(*dialog, "folded");
    key(Qt::Key_Minus, ctrl);
    QCOMPARE(dialog->findChild<QComboBox*>("readingZoom")->currentText(), "175%");
    key(Qt::Key_Equal, ctrl);
    QCOMPARE(dialog->findChild<QComboBox*>("readingZoom")->currentText(), "200%");
    key(Qt::Key_Space);
    QCOMPARE(announced(), "A line 3. B line 2. ● Required");
    key(Qt::Key_Space);
    table->setFocus();
    key(Qt::Key_Down);
    QVERIFY(announced().startsWith("A line 4. B gap."));
    QVERIFY(detail->toPlainText().contains("A line 4\nfine"));
    key(Qt::Key_Down);
    QVERIFY(announced().startsWith("A gap. B line 3."));
    QVERIFY(detail->toPlainText().contains("B line 3\ndone"));
    key(Qt::Key_Escape);
    QTRY_VERIFY(original->hasFocus());
    QCOMPARE(original->currentIndex().row(), 2);
    key(Qt::Key_0, ctrl);
    QCOMPARE(original->fontMetrics().height(), start);
    key(Qt::Key_X, ctrl | Qt::ShiftModifier);
    key(Qt::Key_L, ctrl | Qt::ShiftModifier);
    dialog = QApplication::activeModalWidget();
    QVERIFY(dialog);
    table = dialog->findChild<QTableView*>("readingRows");
    QVERIFY(announced().startsWith("A line 2. B line 3."));
    key(Qt::Key_Escape);
    QTRY_VERIFY(original->hasFocus());
    auto* tabs = w.findChild<QTabBar*>("profiles");
    tabs->setCurrentIndex(1);
    tabs->setFocus();
    key(Qt::Key_L, ctrl | Qt::ShiftModifier);
    dialog = QApplication::activeModalWidget();
    QVERIFY(dialog);
    detail = dialog->findChild<QPlainTextEdit*>("readingDetail");
    QVERIFY(detail->toPlainText().startsWith("A · Before"));
    QVERIFY(detail->toPlainText().contains("B · After"));
    QVERIFY(!dialog->findChild<QCheckBox*>("foldLines")->isVisible());
    w.showSource(texts("new", "source"), {"new", 1}, "Replacement");
    QTRY_VERIFY(!QApplication::activeModalWidget());
}

void DesktopTest::regions() {
    applyTheme();
    QTemporaryDir root;
    Preferences prefs(root.filePath("regions.json"));
    Workspace w(prefs);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto* list = w.findChild<QTableView*>("comparison");
    auto* left = w.findChild<QPlainTextEdit*>("profileA");
    auto* right = w.findChild<QPlainTextEdit*>("profileB");
    auto* explanation = w.findChild<QLabel*>("certainty");
    auto* summary = w.findChild<QLabel*>("summary");
    const auto ctrl = Qt::ControlModifier;
    key(Qt::Key_D, ctrl);
    key(Qt::Key_A, Qt::AltModifier);
    key(Qt::Key_Down);
    key(Qt::Key_B, Qt::AltModifier);
    key(Qt::Key_Return, ctrl);
    key(Qt::Key_J, ctrl);
    QTRY_VERIFY(list->hasFocus());
    QCOMPARE(list->currentIndex().row(), 1);
    QCOMPARE(left->toPlainText(), "standard");
    QCOMPARE(right->toPlainText(), "standard");
    QVERIFY(left->accessibleName().contains("Line 2"));
    QVERIFY(right->accessibleName().contains("Line 1"));
    auto cycle = [&](QWidget* start) {
        for (auto* region : QList<QWidget*>{left, right, explanation, start}) {
            key(Qt::Key_F6);
            QTRY_VERIFY(region->hasFocus());
        }
        for (auto* region : QList<QWidget*>{explanation, right, left, start}) {
            key(Qt::Key_F6, Qt::ShiftModifier);
            QTRY_VERIFY(region->hasFocus());
        }
    };
    cycle(list);
    const auto cell = list->currentIndex();
    auto closeDialog = [&](QWidget* prior, Qt::Key command) {
        key(command, ctrl);
        QTRY_VERIFY(QApplication::activeModalWidget());
        key(Qt::Key_Escape);
        QTRY_VERIFY(prior->hasFocus());
        QCOMPARE(list->currentIndex(), cell);
        QCOMPARE(w.findChild<QComboBox*>("pairing")->currentIndex(), 1);
    };
    key(Qt::Key_F6);
    key(Qt::Key_A, ctrl);
    const auto selected = left->textCursor().selectedText();
    QCOMPARE(selected, "standard");
    closeDialog(left, Qt::Key_1);
    QCOMPARE(left->textCursor().selectedText(), selected);
    key(Qt::Key_Tab);
    QTRY_VERIFY(right->hasFocus());
    closeDialog(right, Qt::Key_2);
    key(Qt::Key_F6);
    QTRY_VERIFY(explanation->hasFocus());
    capture(w, "keyboard-regions");
    closeDialog(explanation, Qt::Key_T);
    modal("", Qt::Key_Escape);
    key(Qt::Key_Comma, ctrl);
    QTRY_VERIFY(explanation->hasFocus());
    QCOMPARE(list->currentIndex(), cell);
    key(Qt::Key_F6);
    key(Qt::Key_Up);
    QVERIFY(right->accessibleName().contains("Gap"));
    QVERIFY(right->toPlainText().isEmpty());
    key(Qt::Key_X, ctrl | Qt::ShiftModifier);
    QVERIFY(left->accessibleName().contains("Gap"));
    QCOMPARE(right->toPlainText(), "standard");
    modal("Focus history");
    key(Qt::Key_K, ctrl);
    QTRY_VERIFY(w.findChild<QTableView*>("history")->hasFocus());
    key(Qt::Key_F6);
    QTRY_VERIFY(list->hasFocus());
    // Reach the tab strip by keyboard and change the profile.
    for (int i = 0; i < 10 && !w.findChild<QTabBar*>("profiles")->hasFocus(); ++i)
        key(Qt::Key_Backtab, Qt::ShiftModifier);
    QVERIFY(w.findChild<QTabBar*>("profiles")->hasFocus());
    key(Qt::Key_Right);
    key(Qt::Key_F6);
    QTRY_VERIFY(summary->hasFocus());
    cycle(summary);
    QVERIFY(!right->accessibleName().contains("Line"));
    QVERIFY(!left->accessibleName().contains("Gap"));
}

void DesktopTest::displayMatrix_data() {
    QTest::addColumn<bool>("scrolled");
    QTest::newRow("delivery") << false;
    QTest::newRow("scrolled") << true;
}

void DesktopTest::displayMatrix() {
    QFETCH(bool, scrolled);
    applyTheme();
    const auto original = qApp->palette();
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    // Deliver the signal to the production handler without changing the OS setting.
    QAccessibilityHints simulated;
    const auto* hints = qApp->styleHints()->accessibility();
    connect(&simulated, &QAccessibilityHints::contrastPreferenceChanged, hints,
            &QAccessibilityHints::contrastPreferenceChanged);
#endif
    const auto restore = qScopeGuard([&] {
        QApplication::setPalette(original);
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        emit simulated.contrastPreferenceChanged(hints->contrastPreference());
#endif
    });
    QTemporaryDir root;
    Preferences prefs(root.filePath("matrix.json"));
    Workspace w(prefs);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto* history = w.findChild<QTableView*>("history");
    auto* table = w.findChild<QTableView*>("comparison");
    const auto ctrl = Qt::ControlModifier;
    if (scrolled) {
        auto data = synthetic(125);
        std::string prefix, suffix;
        for (int i = 0; i < 40; ++i) {
            prefix += "line " + std::to_string(i) + "\n";
            suffix += "tail " + std::to_string(i) + "\n";
        }
        data.rows[60].text = prefix + "standard\nstandard\nexpress\n" + suffix;
        data.rows[61].text = prefix + "standard\nexpress\n" + suffix;
        w.showSource(std::move(data), {"matrix", 7}, "Scrolled delivery");
        history->setCurrentIndex(history->model()->index(60, 0));
    } else {
        key(Qt::Key_D, ctrl);
    }
    key(Qt::Key_A, Qt::AltModifier);
    key(Qt::Key_Down);
    key(Qt::Key_B, Qt::AltModifier);
    key(Qt::Key_Return, ctrl);
    key(Qt::Key_J, ctrl);
    key(Qt::Key_Right);
    if (scrolled) {
        history->verticalScrollBar()->setValue(55);
        table->verticalScrollBar()->setValue(39);
    }
    const auto pins = label(w, "slots");
    // Read ordinal identities rather than relying on scrollbar or model row numbers alone.
    auto ids = [](QTableView* view, int column) {
        const auto current = view->currentIndex();
        return QList<int>{current.siblingAtColumn(column).data().toInt(),
                          view->model()->index(view->rowAt(0), column).data().toInt()};
    };
    const auto historyIds = ids(history, 0);
    const auto aIds = ids(table, 0);
    const auto bIds = ids(table, 3);
    QCOMPARE(historyIds, scrolled ? QList<int>({62, 56}) : QList<int>({2, 1}));
    QCOMPARE(aIds, scrolled ? QList<int>({42, 40}) : QList<int>({2, 1}));
    QCOMPARE(bIds, scrolled ? QList<int>({41, 40}) : QList<int>({1, 0}));
    auto verify = [&](QTableView* focused) {
        QCoreApplication::processEvents();
        QVERIFY(focused->hasFocus());
        QCOMPARE(label(w, "slots"), pins);
        QCOMPARE(ids(history, 0), historyIds);
        QCOMPARE(ids(table, 0), aIds);
        QCOMPARE(ids(table, 3), bIds);
        for (auto* view : {history, table}) {
            QVERIFY(view->selectionModel()->isSelected(view->currentIndex()));
            QVERIFY(view->viewport()->rect().intersects(view->visualRect(view->currentIndex())));
        }
        QCOMPARE(table->currentIndex().data().toString(), "○ Optional");
        QCOMPARE(
            table->currentIndex().siblingAtRow(table->currentIndex().row() + 1).data().toString(),
            "● Required");
    };
    QPalette high = original;
    for (auto role : {QPalette::Base, QPalette::AlternateBase, QPalette::Window, QPalette::Button,
                      QPalette::HighlightedText})
        high.setColor(role, Qt::black);
    for (auto role : {QPalette::Text, QPalette::WindowText, QPalette::ButtonText,
                      QPalette::Highlight, QPalette::PlaceholderText})
        high.setColor(role, Qt::white);
    for (auto* focused : {history, table}) {
        if (focused == history)
            key(Qt::Key_H, ctrl);
        else
            key(Qt::Key_F6);
        for (const QString mode : {"grayscale", "light", "dark", "system-contrast"}) {
            const bool contrast = mode == "system-contrast";
            verify(focused);
            QApplication::setPalette(contrast ? high : original);
            std::string theme = mode == "dark" ? "dark" : "light";
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
            emit simulated.contrastPreferenceChanged(contrast
                                                         ? Qt::ContrastPreference::HighContrast
                                                         : Qt::ContrastPreference::NoPreference);
#else
            if (contrast)
                theme = "system";
#endif
            QVERIFY(prefs.edit("appearance.theme", Scope::user, "", theme).isEmpty());
            verify(focused);
            for (auto* view : {history, table}) {
                const auto p = view->palette();
                QCOMPARE(p.base().color(), contrast          ? QColor(Qt::black)
                                           : theme == "dark" ? QColor("#101010")
                                                             : QColor(Qt::white));
                if (contrast) {
                    QCOMPARE(p.text().color(), QColor(Qt::white));
                    QCOMPARE(p.highlight().color(), QColor(Qt::white));
                    QCOMPARE(p.highlightedText().color(), QColor(Qt::black));
                }
                // Sample the top edge of the current cell away from its text.
                // Only the focused cell should have a contrasting inset outline.
                const auto cell = view->visualRect(view->currentIndex());
                const auto pixels = view->viewport()->grab(cell).toImage();
                const auto scale = pixels.devicePixelRatio();
                auto gray = [&](int y) {
                    return qGray(pixels.pixel(pixels.width() / 2, qRound(y * scale)));
                };
                const bool outlined = qAbs(gray(2) - gray(5)) > 100;
                QCOMPARE(outlined, view == focused);
            }
            qInfo() << mode << w.devicePixelRatioF() << focused->objectName() << "selected/top"
                    << historyIds << aIds << bIds;
            const auto folder = qEnvironmentVariable("MAPP_SHOTS");
            if (!scrolled && !folder.isEmpty()) {
                auto image = w.grab().toImage();
                if (mode == "grayscale")
                    image = image.convertToFormat(QImage::Format_Grayscale8);
                QVERIFY(image.save(folder + "/" + mode + "-" + focused->objectName() + ".png"));
            }
            const auto start = table->fontMetrics().height();
            for (int step = 0; step < 4; ++step) {
                key(Qt::Key_Equal, ctrl);
                verify(focused);
            }
            QVERIFY(table->fontMetrics().height() >= 1.8 * start);
            key(Qt::Key_0, ctrl);
            verify(focused);
            QCOMPARE(table->fontMetrics().height(), start);
        }
    }
}

void DesktopTest::linkStates() {
    applyTheme();
    QTemporaryDir root;
    Preferences prefs(root.filePath("links.json"));
    Workspace w(prefs);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    key(Qt::Key_D, Qt::ControlModifier);
    key(Qt::Key_A, Qt::AltModifier);
    key(Qt::Key_Down);
    key(Qt::Key_B, Qt::AltModifier);
    key(Qt::Key_Return, Qt::ControlModifier);
    auto* table = w.findChild<QTableView*>("comparison");
    auto* note = w.findChild<QLabel*>("linkExamples");
    auto checkLinks = [&](QString first, QString second, QString required) {
        auto* api = QAccessible::queryAccessibleInterface(note);
        QVERIFY(api && !api->state().invisible);
        for (const auto& link : {first, second, required}) {
            QVERIFY(note->text().contains(link));
            QVERIFY(api->text(QAccessible::Name).contains(link));
        }
    };
    auto match = [&](int row) {
        auto* api = QAccessible::queryAccessibleInterface(table);
        auto* cell = api && api->tableInterface() ? api->tableInterface()->cellAt(row, 2) : nullptr;
        return cell ? cell->text(QAccessible::Name) : QString();
    };
    checkLinks("○ Optional A1→B1", "○ Optional A2→B1", "● Required A3→B2");
    QCOMPARE(match(0), "○ Optional. A line 1. B line 1");
    QCOMPARE(match(1), "− Omitted. A line 2");
    QCOMPARE(match(2), "● Required. A line 3. B line 2");
    const auto folder = qEnvironmentVariable("MAPP_SHOTS");
    if (!folder.isEmpty()) {
        QTest::qWait(60);
        const auto gray = w.grab().toImage().convertToFormat(QImage::Format_Grayscale8);
        QVERIFY(gray.save(folder + "/delivery-links.png"));
    }
    key(Qt::Key_J, Qt::ControlModifier);
    checkLinks("○ Optional A1→B1", "○ Optional A2→B1", "● Required A3→B2");
    QCOMPARE(match(1), "○ Optional. A line 2. B line 1");
    key(Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
    checkLinks("○ Optional A1→B1", "○ Optional A1→B2", "● Required A2→B3");
    QCOMPARE(match(0), "+ Added. B line 1");
    QCOMPARE(match(1), "○ Optional. A line 1. B line 2");
    QCOMPARE(match(2), "● Required. A line 2. B line 3");
}

void DesktopTest::welcome() {
    applyTheme();
    QTemporaryDir root;
    Preferences prefs(root.filePath("welcome.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    Workspace w(prefs);
    w.showWelcome();
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto* create = w.findChild<QPushButton*>("welcomeNew");
    auto* example = w.findChild<QPushButton*>("welcomeExample");
    auto* history = w.findChild<QTableView*>("history");
    auto* comparison = w.findChild<QTableView*>("comparison");
    auto* historyTab = w.findChild<QToolButton*>("navHistory");
    auto* compareTab = w.findChild<QToolButton*>("navCompare");
    QVERIFY(create && example && historyTab && compareTab);
    QCOMPARE(create->accessibleName(), "New project");
    QCOMPARE(w.findChild<QToolButton*>("welcomeSettings")->accessibleName(), "Preferences");
    QCOMPARE(historyTab->accessibleName(), "History");
    QCOMPARE(compareTab->accessibleName(), "Compare");
    QCOMPARE(compareTab->accessibleDescription(), "Next comparison region");
    QStringList pins;
    for (auto* button : w.findChildren<QToolButton*>()) {
        if (button->text() == "Pin A" || button->text() == "Pin B") {
            QCOMPARE(button->accessibleName(), button->text());
            QCOMPARE(button->accessibleDescription(), button->defaultAction()->text());
            pins.append(button->text());
        }
    }
    QCOMPARE(pins.size(), 2);
    QVERIFY(create->hasFocus());
    QVERIFY(!history->isVisible());
    capture(w, "welcome");
    w.resize(800, 500);
    QCoreApplication::processEvents();
    capture(w, "welcome-small");
    for (auto* control : {create, example})
        QVERIFY(control->visibleRegion().contains(control->rect().center()));
    key(Qt::Key_Escape);
    QVERIFY(history->hasFocus());
    w.resize(1200, 750);
    w.showWelcome();
    for (const auto* name : {"welcomeOpen", "welcomeCompare", "welcomeExample"}) {
        key(Qt::Key_Tab);
        QCOMPARE(w.focusWidget()->objectName(), name);
    }
    key(Qt::Key_Return);
    QVERIFY(!example->isVisible());
    QCOMPARE(history->model()->rowCount(), 2);
    QVERIFY(label(w, "slots").contains("#1  Before"));
    QVERIFY(label(w, "slots").contains("#2  After"));
    QCOMPARE(label(w, "summary"), "Different  ·  1 deletion");
    QVERIFY(comparison->hasFocus());
    QVERIFY(compareTab->property("activePane").toBool());
    capture(w, "workspace");
    w.resize(620, 740);
    QCoreApplication::processEvents();
    QCOMPARE(historyTab->toolButtonStyle(), Qt::ToolButtonIconOnly);
    QVERIFY(w.rect().contains(historyTab->mapTo(&w, historyTab->rect().center())));
    capture(w, "workspace-small");
    w.resize(1200, 750);
    QCOMPARE(historyTab->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
    historyTab->click();
    QVERIFY(history->hasFocus());
    QVERIFY(historyTab->property("activePane").toBool());
    QVERIFY(!compareTab->property("activePane").toBool());
    compareTab->click();
    QVERIFY(comparison->hasFocus());
    w.showWelcome();
    QVERIFY(history->isVisible());
    // The existing menu and keyboard path still lets a user choose their own pair.
    Workspace other(prefs);
    other.showWelcome();
    other.show();
    other.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&other));
    key(Qt::Key_D, Qt::ControlModifier);
    QVERIFY(other.findChild<QTableView*>("history")->hasFocus());
    QCOMPARE(other.findChild<QTableView*>("comparison")->model()->rowCount(), 0);
    QVERIFY(label(other, "slots").contains("Unassigned"));
}

void DesktopTest::keyboard() {
    applyTheme();
    Workspace w;
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto* history = w.findChild<QTableView*>("history");
    auto* result = w.findChild<QTableView*>("comparison")->model();
    auto* filter = w.findChild<QLineEdit*>("filter");
    QTRY_VERIFY_WITH_TIMEOUT(history->hasFocus(), 1000);
    modal("", Qt::Key_Escape);
    key(Qt::Key_K, Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(history->hasFocus(), 1000);
    modal("delivery");
    key(Qt::Key_K, Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(history->hasFocus(), 1000);
    QCOMPARE(history->model()->rowCount(), 2);
    QVERIFY(label(w, "details").contains("#1  Before"));
    key(Qt::Key_A, Qt::AltModifier);
    key(Qt::Key_Down);
    QVERIFY(label(w, "details").contains("#2  After"));
    key(Qt::Key_B, Qt::AltModifier);
    key(Qt::Key_R, Qt::ControlModifier);
    key(Qt::Key_F, Qt::ControlModifier);
    type("e");
    key(Qt::Key_Return);
    QCOMPARE(history->currentIndex().row(), 0);
    modal("Delivery pair");
    key(Qt::Key_S, Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(history->hasFocus(), 1000);
    key(Qt::Key_Down);
    key(Qt::Key_R, Qt::ControlModifier);
    key(Qt::Key_F, Qt::ControlModifier);
    type("before");
    QVERIFY(label(w, "slots").contains("hidden"));
    modal("");
    key(Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
    QTRY_VERIFY_WITH_TIMEOUT(history->hasFocus(), 1000);
    QCOMPARE(filter->text(), "e");
    QCOMPARE(history->currentIndex().row(), 0);
    QVERIFY(label(w, "title").contains("r1"));
    QVERIFY(label(w, "details").contains("#2  After"));
    key(Qt::Key_Return, Qt::ControlModifier);
    QCOMPARE(label(w, "summary"), "Different  ·  1 deletion");
    auto cell = [&](int i, int j) { return result->index(i, j).data().toString(); };
    QCOMPARE(cell(0, 1), "standard");
    QCOMPARE(cell(0, 2), "○ Optional");
    QCOMPARE(cell(0, 3), "1");
    QCOMPARE(cell(1, 2), "− Omitted");
    QCOMPARE(cell(2, 2), "● Required");
    QCOMPARE(cell(2, 0), "3");
    QCOMPARE(cell(2, 3), "2");
    QCOMPARE(cell(2, 4), "express");
    const auto note = label(w, "certainty");
    capture(w, "first");
    key(Qt::Key_J, Qt::ControlModifier);
    QCOMPARE(cell(0, 2), "− Omitted");
    QCOMPARE(cell(1, 2), "○ Optional");
    QCOMPARE(cell(1, 3), "1");
    QCOMPARE(cell(2, 2), "● Required");
    QCOMPARE(label(w, "certainty"), note);
    capture(w, "alternative");
    w.resize(620, 800);
    capture(w, "narrow");
    key(Qt::Key_D, Qt::ControlModifier);
    QVERIFY(label(w, "slots").contains("Unassigned"));
    QCOMPARE(result->rowCount(), 0);
}
void DesktopTest::navigation() {
    Workspace w;
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto* history = w.findChild<QTableView*>("history");
    auto* table = w.findChild<QTableView*>("comparison");
    auto* filter = w.findChild<QLineEdit*>("filter");
    auto* pairing = w.findChild<QComboBox*>("pairing");
    auto* tabs = w.findChild<QTabBar*>("profiles");
    QVERIFY(history && table && filter && pairing && tabs);
    auto compare = [&] {
        key(Qt::Key_A, Qt::AltModifier);
        key(Qt::Key_Down);
        key(Qt::Key_B, Qt::AltModifier);
        key(Qt::Key_Return, Qt::ControlModifier);
    };
    auto swap = [&] { key(Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier); };
    auto jump = [&](bool a) { key(a ? Qt::Key_1 : Qt::Key_2, Qt::ControlModifier); };
    auto checkSource = [&](bool a, int record, int line, int start, int end, QString expected,
                           QString shot = {}) {
        auto selected = table->currentIndex();
        const auto scroll = table->verticalScrollBar()->value();
        jump(a);
        QTRY_VERIFY(QApplication::activeModalWidget());
        auto* dialog = QApplication::activeModalWidget();
        auto* source = dialog->findChild<QPlainTextEdit*>("sourceText");
        QVERIFY(source && source->isReadOnly());
        const auto description = label(*dialog, "sourceLocation");
        QVERIFY(description.contains(QString("%1  ·  #%2").arg(a ? "A" : "B").arg(record)));
        QVERIFY(description.contains(QString("Line %1").arg(line)));
        QVERIFY(description.contains(QString("[%1, %2)").arg(start).arg(end)));
        QCOMPARE(source->textCursor().selectedText(), expected);
        QCOMPARE(source->textCursor().blockNumber(), line - 1);
        if (!shot.isEmpty())
            capture(*dialog, shot);
        QTRY_VERIFY(source->hasFocus());
        key(Qt::Key_End, Qt::ControlModifier);
        key(Qt::Key_Escape);
        QTRY_VERIFY(table->hasFocus());
        QCOMPARE(table->currentIndex(), selected);
        QCOMPARE(table->verticalScrollBar()->value(), scroll);
    };
    key(Qt::Key_D, Qt::ControlModifier);
    key(Qt::Key_A, Qt::AltModifier);
    key(Qt::Key_Down);
    key(Qt::Key_B, Qt::AltModifier);
    swap();
    QVERIFY(label(w, "slots").startsWith("A   #2"));
    swap();
    QCOMPARE(table->model()->rowCount(), 0);
    QVERIFY(!tabs->isEnabled());
    key(Qt::Key_Return, Qt::ControlModifier);
    const auto pins = label(w, "slots");
    const auto revision = label(w, "title");
    key(Qt::Key_R, Qt::ControlModifier);
    key(Qt::Key_F, Qt::ControlModifier);
    type("after");
    key(Qt::Key_Return);
    const auto filtered = label(w, "slots");
    QVERIFY(filtered.contains("hidden"));
    for (int choice : {1, 0}) {
        key(Qt::Key_J, Qt::ControlModifier);
        QCOMPARE(pairing->currentIndex(), choice);
        table->setFocus();
        key(Qt::Key_Home, Qt::ControlModifier);
        if (choice)
            key(Qt::Key_Down);
        key(Qt::Key_Right);
        QCOMPARE(table->currentIndex(), table->model()->index(choice, 1));
        checkSource(true, 1, choice + 1, choice * 9, choice * 9 + 8, "standard",
                    choice ? "second-source" : "first-source");
        checkSource(false, 2, 1, 0, 8, "standard");
        QCOMPARE(history->currentIndex().data().toString(), "2");
        QCOMPARE(filter->text(), "after");
        QCOMPARE(label(w, "title"), revision);
        QCOMPARE(label(w, "slots"), filtered);
        swap();
        QVERIFY(label(w, "slots").startsWith("A   #2"));
        QVERIFY(label(w, "summary").contains("1 addition"));
        QCOMPARE(table->currentIndex(), table->model()->index(choice, 4));
        QCOMPARE(table->model()->index(choice, 3).data().toInt(), choice + 1);
        QCOMPARE(table->model()->index(1 - choice, 2).data().toString(), "+ Added");
        checkSource(false, 1, choice + 1, choice * 9, choice * 9 + 8, "standard");
        if (choice)
            capture(w, "swapped");
        swap();
        QCOMPARE(table->currentIndex(), table->model()->index(choice, 1));
        QCOMPARE(pairing->currentIndex(), choice);
        QCOMPARE(table->model()->index(choice, 2).data().toString(), "○ Optional");
        QCOMPARE(table->model()->index(2, 2).data().toString(), "● Required");
        QCOMPARE(label(w, "slots"), filtered);
        QCOMPARE(filter->text(), "after");
        QCOMPARE(label(w, "title"), revision);
        if (choice)
            capture(w, "returned");
        table->selectRow(1 - choice);
        jump(false);
        QVERIFY(!QApplication::activeModalWidget());
    }
    filter->clear();
    QCOMPARE(label(w, "slots"), pins);
    tabs->setCurrentIndex(2);
    swap();
    QCOMPARE(tabs->currentIndex(), 2);
    QVERIFY(w.findChild<QPlainTextEdit*>("profileB")->toPlainText().contains("standard × 2"));
    jump(true);
    QVERIFY(!QApplication::activeModalWidget());
    swap();
    QCOMPARE(label(w, "slots"), pins);
    // With crossing candidates, simply applying the original tie rule to the
    // reversed pair would silently choose the other value.
    w.showSource(texts("a\nb", "b\na"), {"crossing", 2}, "Crossing");
    compare();
    const auto link = table->model()->index(1, 1);
    table->setCurrentIndex(link);
    QCOMPARE(link.data().toString(), "a");
    swap();
    QCOMPARE(table->currentIndex().column(), 4);
    QCOMPARE(table->currentIndex().data().toString(), "a");
    QCOMPARE(table->model()->index(1, 0).data().toInt(), 2);
    QCOMPARE(table->model()->index(1, 3).data().toInt(), 1);
    swap();
    QCOMPARE(table->currentIndex(), link);
    w.showSource(texts("x", std::nullopt), {"missing", 1}, "Unavailable");
    compare();
    swap();
    QVERIFY(label(w, "certainty").contains("A Missing"));
    jump(true);
    QVERIFY(!QApplication::activeModalWidget());
}

void DesktopTest::scrolledNavigation_data() {
    QTest::addColumn<bool>("displace");
    QTest::newRow("keyboard") << false;
    QTest::newRow("displaced") << true;
}

void DesktopTest::scrolledNavigation() {
    QFETCH(bool, displace);
    Workspace w;
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto* history = w.findChild<QTableView*>("history");
    auto* table = w.findChild<QTableView*>("comparison");
    auto* filter = w.findChild<QLineEdit*>("filter");
    auto* pairing = w.findChild<QComboBox*>("pairing");
    auto* preview = w.findChild<QPlainTextEdit*>("sourcePreview");
    QVERIFY(history && table && filter && pairing && preview);

    auto data = synthetic(600);
    std::string prefix, suffix;
    for (int n = 0; n < 75; ++n) {
        prefix += "\U0001F680 " + std::to_string(n) + "\r\n";
        suffix += "tail " + std::to_string(n) + "\n";
    }
    data.rows[300].route = "hidden";
    data.rows[300].text = prefix + "standard\nstandard\nexpress\n" + suffix;
    data.rows[301].text = prefix + "standard\nexpress\n" + suffix;
    w.showSource(std::move(data), {"navigation", 7}, "Repeated lines");
    key(Qt::Key_PageDown, Qt::ControlModifier);
    history->setCurrentIndex(history->model()->index(300, 0));
    key(Qt::Key_A, Qt::AltModifier);
    key(Qt::Key_Down);
    key(Qt::Key_B, Qt::AltModifier);
    key(Qt::Key_R, Qt::ControlModifier);
    filter->setText("same");
    key(Qt::Key_Return, Qt::ControlModifier);
    QVERIFY(table->hasFocus());
    QCOMPARE(history->currentIndex().data().toInt(), 302);
    QVERIFY(label(w, "slots").contains("#301  hidden"));
    const auto pins = label(w, "slots");
    const auto details = label(w, "details");
    const auto revision = label(w, "title");
    QVERIFY(revision.contains("r7"));
    const auto page = history->model()->rowCount();
    QVERIFY(page > Rows::page);
    history->verticalScrollBar()->setValue(290);
    preview->verticalScrollBar()->setValue(25);
    const auto historyY = history->verticalScrollBar()->value();
    const auto previewY = preview->verticalScrollBar()->value();
    QVERIFY(historyY > 0 && previewY > 0);
    for (int choice : {1, 0}) {
        key(Qt::Key_J, Qt::ControlModifier);
        const auto cell = table->model()->index(75 + choice, 1);
        table->setCurrentIndex(cell);
        auto* selection = table->selectionModel();
        if (displace)
            selection->select(cell.siblingAtRow(cell.row() + 1),
                              QItemSelectionModel::Select | QItemSelectionModel::Rows);
        const auto selected = selection->selection();
        QVERIFY(selection->isSelected(cell));
        table->scrollTo(cell, QAbstractItemView::PositionAtCenter);
        const auto y = table->verticalScrollBar()->value();
        QVERIFY(y > 0);
        const auto anchor = prefix.size() + 9 * choice;
        auto trace = [&](const char* phase, bool swapped = false) {
            const auto current = table->currentIndex();
            qInfo() << "Navigation" << phase << "navigation r7 #301 line"
                    << current.siblingAtColumn(swapped ? 3 : 0).data().toInt() << "bytes" << anchor
                    << anchor + 8 << "#302 line"
                    << current.siblingAtColumn(swapped ? 0 : 3).data().toInt() << "cell"
                    << current.row() << current.column() << "filter" << filter->text() << "scroll"
                    << history->verticalScrollBar()->value()
                    << preview->verticalScrollBar()->value() << table->verticalScrollBar()->value();
        };
        trace("before");
        auto restored = [&] {
            QCOMPARE(table->verticalScrollBar()->value(), y);
            QCOMPARE(history->verticalScrollBar()->value(), historyY);
            QCOMPARE(preview->verticalScrollBar()->value(), previewY);
            QCOMPARE(history->model()->rowCount(), page);
            QCOMPARE(history->currentIndex().data().toInt(), 302);
            QCOMPARE(filter->text(), "same");
            QCOMPARE(label(w, "title"), revision);
            QCOMPARE(label(w, "details"), details);
            QCOMPARE(label(w, "slots"), pins);
            QCOMPARE(pairing->currentIndex(), choice);
        };
        key(Qt::Key_1, Qt::ControlModifier);
        QTRY_VERIFY(QApplication::activeModalWidget());
        auto* dialog = QApplication::activeModalWidget();
        auto* source = dialog->findChild<QPlainTextEdit*>("sourceText");
        QVERIFY(source);
        const auto where = label(*dialog, "sourceLocation");
        QVERIFY(where.contains("A  ·  #301"));
        QVERIFY(where.contains(QString("Line %1  ·  UTF-8 bytes [%2, %3)  ·  r7  ·  navigation")
                                   .arg(76 + choice)
                                   .arg(anchor)
                                   .arg(anchor + 8)));
        QCOMPARE(source->textCursor().blockNumber(), 75 + choice);
        QCOMPARE(source->textCursor().selectedText(), "standard");
        QTRY_VERIFY(source->hasFocus());
        if (choice && !displace)
            capture(*dialog, "scrolled-source");
        key(Qt::Key_Home, Qt::ControlModifier);
        QVERIFY(source->hasFocus());
        if (displace) {
            // Reproduce the lost cell without relying on window activation timing.
            const auto first = table->model()->index(0, 0);
            selection->setCurrentIndex(first, QItemSelectionModel::ClearAndSelect |
                                                  QItemSelectionModel::Rows);
            QCOMPARE(table->currentIndex(), first);
            QVERIFY(!selection->isSelected(cell));
        }
        key(Qt::Key_Escape);
        QTRY_VERIFY(table->hasFocus());
        trace("back");
        QCOMPARE(table->currentIndex(), cell);
        QCOMPARE(selection->selection(), selected);
        restored();
        key(Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
        trace("swapped", true);
        QCOMPARE(table->currentIndex(), cell.siblingAtColumn(4));
        QCOMPARE(table->currentIndex().siblingAtColumn(3).data().toInt(), 76 + choice);
        QCOMPARE(table->currentIndex().data().toString(), "standard");
        QCOMPARE(selection->selection(), selected);
        QCOMPARE(table->verticalScrollBar()->value(), y);
        key(Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
        trace("twice");
        QCOMPARE(table->currentIndex(), cell);
        QCOMPARE(table->currentIndex().siblingAtColumn(0).data().toInt(), 76 + choice);
        QCOMPARE(selection->selection(), selected);
        restored();
        if (choice && !displace)
            capture(w, "scrolled-return");
    }
    // A direction-specific explanation can rewrap and clamp a scrollbar
    // that was already at its maximum. Let layout settle between swaps.
    w.resize(1050, 700);
    w.findChild<QSplitter*>()->setSizes({365, 660});
    table->setCurrentIndex(table->model()->index(table->model()->rowCount() - 1, 1));
    table->scrollToBottom();
    QCoreApplication::processEvents();
    const int bottom = table->verticalScrollBar()->value();
    QVERIFY(bottom > 0);
    const auto explanation = label(w, "certainty");
    key(Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(label(w, "certainty"), explanation);
    key(Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(table->verticalScrollBar()->value(), bottom);
    // A new snapshot must close any open source and must not restore its cell.
    key(Qt::Key_1, Qt::ControlModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    w.showSource(texts("new", "replacement"), {"navigation", 8}, "Replacement");
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QVERIFY(label(w, "title").contains("r8"));
    QVERIFY(label(w, "slots").contains("Unassigned"));
    QVERIFY(!table->currentIndex().isValid());
    QCOMPARE(table->model()->rowCount(), 0);
    QCOMPARE(preview->toPlainText(), "new");
}

void DesktopTest::document() {
    using namespace mapp::har;
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    Preferences prefs(root.filePath("preferences.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    Workspace w(prefs);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto data = synthetic(3);
    auto& json = data.rows[0];
    json.media_type = MediaType::application_json;
    json.text =
        R"({ "order":9007199254740993, "delivery":{"zone":"Central","options":["standard","express"],"available":true},"currency":"EUR" })";
    json.evidence = PreservedBytes{"OMIT_BYTES"};
    data.rows[1].text =
        R"(<order xmlns:x="urn:demo"><x:item>One</x:item><x:item id="A&amp;B"><![CDATA[<img src="local"/>]]></x:item></order>)";
    data.rows[2].text = "a\r\nb\nc\rd";
    w.showSource(data, {"demo", 7}, "Delivery");
    auto* history = w.findChild<QTableView*>("history");
    auto* rows = static_cast<Rows*>(history->model());
    QPointer<QWidget> dialog;
    QTreeWidget* outline;
    QLineEdit* path;
    QPlainTextEdit *source, *value;
    QComboBox* format;
    auto open = [&](int row) {
        QTRY_VERIFY(history->hasFocus());
        if (row)
            key(Qt::Key_Down);
        QCOMPARE(history->currentIndex().row(), row);
        key(Qt::Key_I, Qt::ControlModifier | Qt::AltModifier);
        QTRY_VERIFY(QApplication::activeModalWidget());
        dialog = QApplication::activeModalWidget();
        QCOMPARE(dialog->objectName(), "document");
        outline = dialog->findChild<QTreeWidget*>("documentOutline");
        path = dialog->findChild<QLineEdit*>("documentPath");
        source = dialog->findChild<QPlainTextEdit*>("documentSource");
        value = dialog->findChild<QPlainTextEdit*>("documentValue");
        format = dialog->findChild<QComboBox*>("documentFormat");
        QVERIFY(outline && path && source && value && format);
        QTRY_VERIFY(outline->hasFocus());
        QVERIFY(source->isReadOnly() && value->isReadOnly());
        QCOMPARE(outline->editTriggers(), QAbstractItemView::NoEditTriggers);
        QCOMPARE(
            source->toPlainText(),
            QString::fromStdString(data.rows[row].text).replace("\r\n", "\n").replace('\r', '\n'));
    };
    auto jump = [&](const QString& where, const QString& expected) {
        key(Qt::Key_L, Qt::ControlModifier);
        QTRY_VERIFY(path->hasFocus());
        path->setText(where);
        key(Qt::Key_Return);
        QTRY_VERIFY(outline->hasFocus());
        QCOMPARE(path->text(), where);
        QCOMPARE(value->toPlainText(), expected);
    };
    auto switchViews = [&](int row) {
        const auto selected = path->text();
        key(Qt::Key_1, Qt::ControlModifier);
        QTRY_VERIFY(source->hasFocus());
        QVERIFY(!outline->isVisible());
        key(Qt::Key_2, Qt::ControlModifier);
        QTRY_VERIFY(outline->hasFocus());
        QCOMPARE(path->text(), selected);
        QCOMPARE(rows->snapshot().rows.at(row), data.rows.at(row));
    };
    open(0);
    QCOMPARE(format->currentText(), "JSON");
    QCOMPARE(path->text(), "$");
    key(Qt::Key_Left);
    QVERIFY(!outline->topLevelItem(0)->isExpanded());
    jump(R"($["order"])", "9007199254740993");
    jump(R"($["delivery"]["options"][1])", "\"express\"");
    QVERIFY(outline->currentItem()->parent()->isExpanded());
    capture(*dialog, "document");
    switchViews(0);
    key(Qt::Key_L, Qt::ControlModifier);
    path->setText("$[9]");
    key(Qt::Key_Return);
    QVERIFY(label(*dialog, "documentStatus").contains("Path not found"));
    QCOMPARE(value->toPlainText(), "\"express\"");
    key(Qt::Key_Escape);
    QTRY_VERIFY(!dialog);
    open(1);
    QCOMPARE(format->currentText(), "Plain text");
    QCOMPARE(value->toPlainText(), source->toPlainText());
    format->setCurrentText("XML");
    jump("/order[1]/x:item[2]/@id", "A&B");
    jump("/order[1]/x:item[2]/text()[1]", "<img src=\"local\"/>");
    switchViews(1);
    key(Qt::Key_Escape);
    QTRY_VERIFY(!dialog);
    open(2);
    jump("line[1]", "a");
    QCOMPARE(outline->currentItem()->text(2), "CRLF");
    jump("line[4]", "d");
    QCOMPARE(outline->currentItem()->text(2), "No ending");
    switchViews(2);
    w.showSource(texts("new", "source"), {"new", 1}, "Replacement");
    QTRY_VERIFY(!dialog);
}

void DesktopTest::localDocuments() {
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const QByteArray first = "  9007199254740993\r\n";
    const QByteArray second =
        R"(<?xml-stylesheet href="urn:fixture"?><items xmlns:xi="http://www.w3.org/2001/XInclude"><xi:include href="urn:example"/></items>)";
    QFile a(root.filePath("first.json")), b(root.filePath("second.xml"));
    QVERIFY(a.open(QIODevice::WriteOnly) && b.open(QIODevice::WriteOnly));
    QCOMPARE(a.write(first), first.size());
    QCOMPARE(b.write(second), second.size());
    a.close();
    b.close();
    Preferences prefs(root.filePath("preferences.json"));
    Workspace w(prefs);
    w.openPair(a.fileName(), b.fileName());
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    for (const QString format : {"JSON", "XML"}) {
        QTRY_VERIFY(w.findChild<QTableView*>("history")->hasFocus());
        if (format == "XML")
            key(Qt::Key_Down);
        key(Qt::Key_I, Qt::ControlModifier | Qt::AltModifier);
        QTRY_VERIFY(QApplication::activeModalWidget());
        QPointer<QWidget> dialog = QApplication::activeModalWidget();
        auto* as = dialog->findChild<QComboBox*>("documentFormat");
        QCOMPARE(as->currentText(), "Plain text");
        as->setCurrentText(format);
        auto* outline = dialog->findChild<QTreeWidget*>("documentOutline");
        if (format == "JSON") {
            QCOMPARE(outline->topLevelItemCount(), 1);
            QCOMPARE(outline->topLevelItem(0)->text(1), "9007199254740993");
        } else {
            QCOMPARE(outline->topLevelItemCount(), 2);
            QCOMPARE(outline->topLevelItem(0)->text(2), "Instruction");
            auto* include = outline->topLevelItem(1)->child(1);
            QVERIFY(include);
            QCOMPARE(include->text(0), "xi:include");
            QCOMPARE(include->childCount(), 1);
            QCOMPARE(include->child(0)->text(1), "urn:example");
        }
        dialog->close();
        QTRY_VERIFY(!dialog);
    }
    QVERIFY(a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly));
    QCOMPARE(a.readAll(), first);
    QCOMPARE(b.readAll(), second);
}

void DesktopTest::documentFallback_data() {
    QTest::addColumn<QString>("format");
    QTest::addColumn<QByteArray>("bytes");
    QTest::addColumn<QString>("reason");
    auto test = [](const char* name, QString format, QByteArray bytes, QString reason) {
        QTest::newRow(name) << format << bytes << reason;
    };
    test("media", "unknown", "<active/>", "Unknown or unsupported");
    test("removed", "removed", "inaccessible", "Removed");
    test("utf8", "blocked", "\xff", "Invalid UTF-8");
    test("size", "blocked", QByteArray(65537, 'x'), "64 KiB");
    test("rows", "Plain text", QByteArray(2049, '\n'), "2048 display rows");
    test("key", "JSON", R"({"a":1,"\u0061":2})", "Duplicate JSON");
    test("decimal", "JSON", "[2.5]", "64-bit integers");
    test("malformed", "JSON", "[1,]", "complete JSON");
    test("depth", "JSON", QByteArray(33, '[') + '1' + QByteArray(33, ']'), "depth 32");
    test("path", "JSON", "{\"" + QByteArray(4096, 'a') + "\":1}", "4096");
    test("dtd", "XML", R"(<!DOCTYPE sample SYSTEM "urn:fixture"><sample/>)",
         "declarations are disabled");
    test("external", "XML",
         R"(<!DOCTYPE sample [<!ENTITY example SYSTEM "urn:demo">]><sample>&example;</sample>)",
         "No references resolved");
    test("unresolved", "XML", "<sample>&external;</sample>", "Invalid XML");
    test("broken", "XML", "<a><b></a>", "Invalid XML");
    test("deep", "XML", QByteArray("<a>").repeated(34) + QByteArray("</a>").repeated(34),
         "depth 32");
}

void DesktopTest::documentFallback() {
    using namespace mapp::har;
    QFETCH(QString, format);
    QFETCH(QByteArray, bytes);
    QFETCH(QString, reason);
    QTemporaryDir dir;
    Preferences prefs(dir.filePath("preferences.json"));
    Workspace w(prefs);
    auto data = synthetic(1);
    auto& row = data.rows.front();
    row.text = bytes.toStdString();
    if (format == "unknown")
        row.media_type = MediaType::unsupported;
    if (format == "removed")
        row.body = BodyState::removed;
    if (format == "JSON")
        row.media_type = MediaType::application_json;
    w.showSource(data, {"fixture", 1}, "Example");
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    QTRY_VERIFY(w.findChild<QTableView*>("history")->hasFocus());
    key(Qt::Key_I, Qt::ControlModifier | Qt::AltModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    auto* dialog = QApplication::activeModalWidget();
    auto* as = dialog->findChild<QComboBox*>("documentFormat");
    auto* tabs = dialog->findChild<QTabBar*>("documentTabs");
    auto* source = dialog->findChild<QPlainTextEdit*>("documentSource");
    if (format == "XML")
        as->setCurrentText("XML");
    const auto status = label(*dialog, "documentStatus");
    QVERIFY2(status.contains(reason), qPrintable(status));
    QVERIFY(!tabs->isTabEnabled(1));
    QCOMPARE(tabs->currentIndex(), 0);
    QCOMPARE(dialog->findChild<QTreeWidget*>("documentOutline")->topLevelItemCount(), 0);
    const bool withheld = format == "unknown" || format == "removed" || format == "blocked";
    QCOMPARE(as->isEnabled(), !withheld);
    QCOMPARE(source->toPlainText(), withheld ? QString{} : QString::fromUtf8(bytes));
    if (format == "XML" || format == "JSON") {
        as->setCurrentText("Plain text");
        QCOMPARE(tabs->currentIndex(), 1);
    }
    dialog->close();
}

void DesktopTest::textRepresentations() {
    using namespace mapp::har;
    applyTheme();
    QTemporaryDir root;
    QVERIFY(root.isValid());
    Preferences prefs(root.filePath("preferences.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    Workspace w(prefs);
    auto data = synthetic(2);
    auto& row = data.rows[0];
    row.text = "Separate saved text";
    row.evidence = PreservedBytes{"Café\r\n€🙂�\xff\n"};
    data.rows[1].evidence = DerivedDisplay{};
    data.rows[1].text = "e\xcc\x81";
    w.showSource(data, {"demo", 7}, "Delivery");
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto* history = w.findChild<QTableView*>("history");
    auto* rows = static_cast<Rows*>(history->model());
    QTRY_VERIFY(history->hasFocus());
    key(Qt::Key_U, Qt::ControlModifier | Qt::AltModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    QPointer<QWidget> dialog = QApplication::activeModalWidget();
    auto* table = dialog->findChild<QTreeWidget*>("textOffsets");
    auto* text = dialog->findChild<QPlainTextEdit*>("textPreview");
    auto* escaped = dialog->findChild<QPlainTextEdit*>("textEscapes");
    auto* encoding = dialog->findChild<QComboBox*>("textEncoding");
    auto* endings = dialog->findChild<QComboBox*>("textEndings");
    QVERIFY(table && text && escaped && encoding && endings);
    QTRY_VERIFY(table->hasFocus());
    QCOMPARE(table->editTriggers(), QAbstractItemView::NoEditTriggers);
    QVERIFY(text->isReadOnly() && escaped->isReadOnly());
    QVERIFY(label(*dialog, "textOrigin").contains("Preserved bytes"));
    QCOMPARE(encoding->currentText(), "UTF-8");
    QCOMPARE(endings->currentText(), "Preserve");
    QCOMPARE(table->topLevelItemCount(), 10);
    QCOMPARE(text->toPlainText(), "Café\n€🙂��\n");
    QCOMPARE(escaped->toPlainText(), R"(Caf\u00E9\r\n\u20AC\U0001F642\uFFFD\xFF\n)");
    QCOMPARE(table->topLevelItem(3)->text(0), "3");
    QCOMPARE(table->topLevelItem(3)->text(1), "C3 A9");
    QCOMPARE(table->topLevelItem(4)->text(1), "0D 0A");
    QCOMPARE(table->topLevelItem(5)->text(0), "7");
    key(Qt::Key_F3);
    QCOMPARE(table->currentItem()->text(0), "17");
    QCOMPARE(table->currentItem()->text(1), "FF");
    QCOMPARE(table->currentItem()->text(4), "—");
    QVERIFY(table->currentItem()->text(5).contains("replacement"));
    QVERIFY(label(*dialog, "textStatus").contains("Invalid UTF-8 at byte 17"));
    QCOMPARE(text->textCursor().selectedText(), "�");
    QCOMPARE(escaped->textCursor().selectedText(), "\\xFF");
    capture(*dialog, "text-representations");
    key(Qt::Key_Up);
    QCOMPARE(table->currentItem()->text(0), "14");
    QCOMPARE(table->currentItem()->text(1), "EF BF BD");
    QCOMPARE(table->currentItem()->text(5), "Literal U+FFFD");
    QCOMPARE(escaped->textCursor().selectedText(), "\\uFFFD");
    key(Qt::Key_Up);
    QCOMPARE(text->textCursor().selectedText(), "🙂");
    QCOMPARE(escaped->textCursor().selectedText(), "\\U0001F642");
    key(Qt::Key_2, Qt::ControlModifier);
    QTRY_VERIFY(text->hasFocus());
    key(Qt::Key_3, Qt::ControlModifier);
    QTRY_VERIFY(escaped->hasFocus());
    key(Qt::Key_1, Qt::ControlModifier);
    QTRY_VERIFY(table->hasFocus());
    endings->setCurrentText("LF");
    QCOMPARE(table->currentItem()->text(0), "10");
    QCOMPARE(table->topLevelItem(4)->text(1), "0D 0A");
    QCOMPARE(table->topLevelItem(4)->text(5), "CRLF → LF");
    QCOMPARE(escaped->toPlainText(), R"(Caf\u00E9\n\u20AC\U0001F642\uFFFD\xFF\n)");
    endings->setCurrentText("CRLF");
    QCOMPARE(escaped->toPlainText(), R"(Caf\u00E9\r\n\u20AC\U0001F642\uFFFD\xFF\r\n)");
    endings->setCurrentText("CR");
    QCOMPARE(escaped->toPlainText(), R"(Caf\u00E9\r\u20AC\U0001F642\uFFFD\xFF\r)");
    key(Qt::Key_F3);
    encoding->setCurrentText("ISO-8859-1");
    QCOMPARE(table->currentItem()->text(0), "17");
    QCOMPARE(table->currentItem()->text(2), "ÿ");
    QCOMPARE(escaped->textCursor().selectedText(), "\\u00FF");
    QVERIFY(!label(*dialog, "textStatus").contains("Invalid"));
    encoding->setCurrentText("UTF-8");
    endings->setCurrentText("Preserve");
    QCOMPARE(table->currentItem()->text(0), "17");
    QCOMPARE(escaped->toPlainText(), R"(Caf\u00E9\r\n\u20AC\U0001F642\uFFFD\xFF\n)");
    QCOMPARE(rows->snapshot().rows.at(0), row);
    key(Qt::Key_Escape);
    QTRY_VERIFY(!dialog);
    QTRY_VERIFY(history->hasFocus());
    key(Qt::Key_Down);
    key(Qt::Key_U, Qt::ControlModifier | Qt::AltModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    dialog = QApplication::activeModalWidget();
    QVERIFY(label(*dialog, "textOrigin").contains("Derived display only"));
    QCOMPARE(dialog->findChild<QPlainTextEdit*>("textEscapes")->toPlainText(), "e\\u0301");
    QCOMPARE(dialog->findChild<QTreeWidget*>("textOffsets")->topLevelItemCount(), 2);
    w.showSource(synthetic(1), {"replacement", 1}, "Next");
    QTRY_VERIFY(!dialog);
}

void DesktopTest::textRepresentationLimits_data() {
    QTest::addColumn<QString>("state");
    QTest::addColumn<QByteArray>("bytes");
    QTest::addColumn<QString>("expected");
    auto add = [](const char* name, QString state, QByteArray bytes, QString expected) {
        QTest::newRow(name) << state << bytes << expected;
    };
    add("controls", "text", QByteArray::fromHex("efbbbf005c7409e280a8e280ae0d"),
        R"(\uFEFF\u0000\\t\t\u2028\u202E\r)");
    add("invalid", "text", QByteArray::fromHex("c08041eda080e282"),
        R"(\xC0\x80A\xED\xA0\x80\xE2\x82)");
    add("leading BOM and noncharacters", "text", QByteArray::fromHex("efbbbfefbfbeefbfbff48fbfbf"),
        R"(\uFEFF\uFFFE\uFFFF\U0010FFFF)");
    add("empty", "text", {}, "");
    add("exact", "text", QByteArray(4096, 'a'), QString(4096, 'a'));
    add("oversize", "preserved", QByteArray(4097, 'a'), "4 KiB");
    add("removed", "removed", "unapproved", "Removed");
    add("truncated", "truncated", "unapproved", "Truncated");
    add("unsupported", "unknown", "unapproved", "unsupported media type");
}

void DesktopTest::textRepresentationLimits() {
    using namespace mapp::har;
    QFETCH(QString, state);
    QFETCH(QByteArray, bytes);
    QFETCH(QString, expected);
    QTemporaryDir root;
    Preferences prefs(root.filePath("preferences.json"));
    Workspace w(prefs);
    auto data = synthetic(1);
    auto& row = data.rows[0];
    row.text = bytes.toStdString();
    if (state != "text") {
        row.evidence = PreservedBytes{row.text};
        row.text = "No fallback";
    }
    if (state == "removed")
        row.body = BodyState::removed;
    if (state == "truncated")
        row.body = BodyState::truncated;
    if (state == "unknown")
        row.media_type = MediaType::unsupported;
    w.showSource(data, {"limits", 1}, "Fixture");
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    QTRY_VERIFY(w.findChild<QTableView*>("history")->hasFocus());
    key(Qt::Key_U, Qt::ControlModifier | Qt::AltModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    auto* dialog = QApplication::activeModalWidget();
    auto* table = dialog->findChild<QTreeWidget*>("textOffsets");
    auto* text = dialog->findChild<QPlainTextEdit*>("textPreview");
    auto* escaped = dialog->findChild<QPlainTextEdit*>("textEscapes");
    const auto status = label(*dialog, "textStatus");
    QCOMPARE(dialog->findChild<QComboBox*>("textEncoding")->isEnabled(), state == "text");
    QCOMPARE(dialog->findChild<QComboBox*>("textEndings")->isEnabled(), state == "text");
    if (state == "text") {
        QVERIFY(label(*dialog, "textOrigin").contains("Saved text only"));
        QCOMPARE(escaped->toPlainText(), expected);
        if (bytes.isEmpty())
            QVERIFY(status.contains("Empty input"));
        if (expected.startsWith("\\x")) {
            key(Qt::Key_F3);
            QCOMPARE(table->currentItem()->text(0), "1");
            key(Qt::Key_F3);
            QCOMPARE(table->currentItem()->text(0), "3");
        }
    } else {
        QVERIFY(status.contains(expected));
        QCOMPARE(table->topLevelItemCount(), 0);
        QVERIFY(text->toPlainText().isEmpty() && escaped->toPlainText().isEmpty());
    }
    dialog->close();
}

void DesktopTest::savedFields() {
    using namespace mapp::har;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath("review.db");
    mapp::Revision revision;
    {
        mapp::Project project(QFileInfo(path).filesystemAbsoluteFilePath());
        std::istringstream input(R"({"log":{"version":"1.2","entries":[
          {"request":{"method":"GET"},"response":{"status":200},"time":1},
          {"request":{"method":"GET","url":"OMIT_URL","headers":[
            {"name":"X-Option","value":"first"},
            {"name":"X-Ignore","value":"OMIT_SKIPPED"},
            {"name":"x-OPTION","value":"second\n<local>"},
            {"name":"X-Option","value":"OMIT_REDACTED"},
            {"name":"Set-COOKIE","value":"OMIT_PRIVATE"},
            {"name":"OMIT_MISMATCH","value":"OMIT_WRONG"}]},
           "response":{"status":200,"headers":[{"name":"X-Option","value":""}],
                       "content":{"mimeType":"text/plain","text":"example"}},"time":2}
        ]}})");
        const FieldChoice keep{"X-Option", FieldPermission::keep};
        DetailReview details;
        details[2].request = {{1, keep},         {3, {"x-OPTION", FieldPermission::keep}},
                              {4, {"X-Option"}}, {5, {"Set-COOKIE", FieldPermission::keep}},
                              {6, keep},         {8, keep}};
        details[2].response = {{1, keep}};
        details[2].evidence = DerivedDisplay{};
        auto report = mapp::import_revision(
            project, input,
            [](size_t n) {
                return Approval{"GET", n == 1 ? "other" : "delivery", Permission::approve};
            },
            {}, details);
        QVERIFY(std::holds_alternative<mapp::ImportedRevision>(report));
        revision = std::get<mapp::ImportedRevision>(report).revision;
    }
    applyTheme();
    Preferences prefs(dir.filePath("preferences.json"));
    Workspace w(prefs);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    QVERIFY(w.openProject(path));
    auto* history = w.findChild<QTableView*>("history");
    QTRY_VERIFY(history->hasFocus());
    key(Qt::Key_Down);
    key(Qt::Key_A, Qt::AltModifier);
    key(Qt::Key_R, Qt::ControlModifier);
    QVERIFY(label(w, "details").startsWith("#2 "));
    auto current = history->currentIndex();
    key(Qt::Key_I, Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(QApplication::activeModalWidget(), 1000);
    QPointer<QWidget> dialog = QApplication::activeModalWidget();
    auto* table = dialog->findChild<QTableWidget*>("fieldTable");
    auto* value = dialog->findChild<QPlainTextEdit*>("fieldValue");
    QVERIFY(table && value && value->isReadOnly());
    QCOMPARE(table->editTriggers(), QAbstractItemView::NoEditTriggers);
    QTRY_VERIFY(table->hasFocus());
    QCOMPARE(table->rowCount(), 7);
    auto* accessible = QAccessible::queryAccessibleInterface(table);
    QVERIFY(accessible && accessible->tableInterface());
    auto* cell = accessible->tableInterface()->cellAt(1, 2);
    QVERIFY(cell);
    QCOMPARE(cell->text(QAccessible::Name), QString("x-OPTION"));
    QVERIFY(label(*dialog, "fieldRecord").contains("#2"));
    QVERIFY(label(*dialog, "fieldRecord").contains("r1"));
    QVERIFY(label(*dialog, "fieldRecord").contains("Slot A"));
    QVERIFY(label(*dialog, "fieldPolicy").contains(QString::fromStdString(revision.project)));
    QVERIFY(label(*dialog, "fieldPolicy").contains("review-details-v1"));
    QVERIFY(label(*dialog, "fieldBody").contains("Derived display"));
    auto safe = [&] {
        for (auto* widget : dialog->findChildren<QWidget*>()) {
            for (auto text :
                 {widget->accessibleName(), widget->accessibleDescription(), widget->toolTip()})
                if (text.contains("OMIT_"))
                    return false;
        }
        for (auto* text : dialog->findChildren<QLabel*>())
            if (text->text().contains("OMIT_"))
                return false;
        for (int row = 0; row < table->rowCount(); ++row)
            for (int col = 0; col < table->columnCount(); ++col)
                for (const auto& v : table->model()->itemData(table->model()->index(row, col)))
                    if (v.toString().contains("OMIT_"))
                        return false;
        return !value->toPlainText().contains("OMIT_");
    };
    auto row = [&](QString side, QString position, QString name, QString occurrence,
                   QString decision) {
        int col = 0;
        for (auto& expected : {side, position, name, occurrence, decision}) {
            auto* item = table->item(table->currentRow(), col++);
            QVERIFY(item);
            QCOMPARE(item->text(), expected);
        }
        QVERIFY(label(*dialog, "fieldName").endsWith(name));
        QVERIFY(safe());
    };
    key(Qt::Key_Down);
    row("Request", "3", "x-OPTION", "2", "Kept");
    QCOMPARE(value->toPlainText(), QString("\"second\\n<local>\""));
    QVERIFY(label(*dialog, "fieldEvidence").contains("UTF-8"));
    capture(*dialog, "field-kept");
    key(Qt::Key_Down);
    row("Request", "4", "X-Option", "3", "Removed");
    QVERIFY(label(*dialog, "fieldEvidence").contains("withheld"));
    QVERIFY(value->toPlainText().isEmpty());
    key(Qt::Key_Tab);
    QTRY_VERIFY(value->hasFocus());
    QVERIFY(!value->isUndoRedoEnabled());
    key(Qt::Key_Z, Qt::ControlModifier);
    QVERIFY(value->toPlainText().isEmpty());
    key(Qt::Key_Backtab, Qt::ShiftModifier);
    QTRY_VERIFY(table->hasFocus());
    capture(*dialog, "field-removed");
    key(Qt::Key_Down);
    row("Request", "5", "Set-COOKIE", "1", "Removed");
    QVERIFY(label(*dialog, "fieldEvidence").contains("policy"));
    QVERIFY(value->toPlainText().isEmpty());
    key(Qt::Key_Down);
    row("Request", "6", "X-Option", "4", "Missing");
    QVERIFY(value->toPlainText().isEmpty());
    key(Qt::Key_Down);
    row("Request", "8", "X-Option", "5", "Missing");
    key(Qt::Key_Down);
    row("Response", "1", "X-Option", "1", "Kept");
    QCOMPARE(value->toPlainText(), QString("\"\""));
    key(Qt::Key_Escape);
    QTRY_VERIFY(!dialog);
    QTRY_VERIFY(history->hasFocus());
    QCOMPARE(history->currentIndex(), current);
    key(Qt::Key_Down);
    key(Qt::Key_I, Qt::ControlModifier);
    QVERIFY(!QApplication::activeModalWidget());
    QVERIFY(w.statusBar()->currentMessage().contains("No reviewed"));
    key(Qt::Key_Up);
    key(Qt::Key_I, Qt::ControlModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    dialog = QApplication::activeModalWidget();
    w.closeProject();
    QTRY_VERIFY(!dialog);
    mapp::Project reopened(QFileInfo(path).filesystemAbsoluteFilePath(),
                           mapp::Project::Open::existing);
    QVERIFY(reopened.latest() == revision);
    auto saved = reopened.load(revision);
    QCOMPARE(saved.rows.at(1).request_fields.at(1).value, std::string("second\n<local>"));
    QVERIFY(saved.rows.at(1).request_fields.at(2).value.empty());
}

void DesktopTest::fieldComparison() {
    using namespace mapp::har;
    applyTheme();
    QTemporaryDir root;
    const auto path = root.filePath("fields.db");
    mapp::Revision revision;
    {
        mapp::Project file(QFileInfo(path).filesystemAbsoluteFilePath());
        std::istringstream input(R"({"log":{"version":"1.2","entries":[
          {"time":1,"request":{"method":"GET","headers":[
            {"name":"Skipped","value":"OMIT_UNSELECTED"},
            {"name":"X-Option","value":"first"},
            {"name":"X-Ignore","value":"before"},
            {"name":"x-OPTION","value":"second"},
            {"name":"Cookie","value":"OMIT_A"}]},
           "response":{"status":200,"headers":[{"name":"X-Option","value":""}]}},
          {"time":1,"request":{"method":"GET","headers":[
            {"name":"cookie","value":"OMIT_B"},
            {"name":"x-option","value":"first"},
            {"name":"X-Option","value":"second "},
            {"name":"X-Ignore","value":"after"}]},
           "response":{"status":200,"headers":[{"name":"X-Option","value":""}]}}
        ]}})");
        const auto keep = FieldPermission::keep;
        DetailReview review;
        review[1].request = {{2, {"X-Option", keep}},
                             {3, {"X-Ignore", keep}},
                             {4, {"x-OPTION", keep}},
                             {5, {"Cookie", keep}}};
        review[2].request = {{1, {"cookie", keep}},
                             {2, {"x-option", keep}},
                             {3, {"X-Option", keep}},
                             {4, {"X-Ignore", keep}}};
        review[1].response = {{1, {"X-Option", keep}}, {8, {"X-Only", keep}}};
        review[2].response = {{1, {"X-Option", keep}}};
        const auto report = mapp::import_revision(
            file, input,
            [](size_t i) {
                return Approval{"GET", i == 1 ? "before" : "after", Permission::approve};
            },
            {}, review);
        QVERIFY(std::holds_alternative<mapp::ImportedRevision>(report));
        revision = std::get<mapp::ImportedRevision>(report).revision;
    }
    Preferences prefs(root.filePath("prefs.json"));
    Workspace w(prefs);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    QVERIFY(w.openProject(path));
    auto* history = w.findChild<QTableView*>("history");
    auto* filter = w.findChild<QLineEdit*>("filter");
    auto compare = [] { key(Qt::Key_I, Qt::ControlModifier | Qt::ShiftModifier); };
    compare();
    QVERIFY(!QApplication::activeModalWidget());
    key(Qt::Key_A, Qt::AltModifier);
    key(Qt::Key_Down);
    key(Qt::Key_B, Qt::AltModifier);
    filter->setText("after");
    const auto pinned = label(w, "slots");
    QVERIFY(pinned.contains("hidden"));
    const auto current = history->currentIndex();
    compare();
    QTRY_VERIFY(QApplication::activeModalWidget());
    QPointer<QWidget> dialog = QApplication::activeModalWidget();
    QPointer<QTableWidget> table = dialog->findChild<QTableWidget*>("fieldResults");
    auto* ignored = dialog->findChild<QListWidget*>("ignoredFields");
    auto* toggle = dialog->findChild<QPushButton*>("toggleFieldRule");
    QVERIFY(table && ignored && toggle);
    QTRY_VERIFY(table->hasFocus());
    QCOMPARE(table->rowCount(), 6);
    QCOMPARE(table->editTriggers(), QAbstractItemView::NoEditTriggers);
    QVERIFY(label(*dialog, "fieldRules").contains("r1  ·  A #1  /  B #2"));
    QVERIFY(label(*dialog, "fieldRules").contains("ASCII"));
    auto summary = [&] { return label(*dialog, "fieldSummary"); };
    auto cell = [&](int row, int column) { return table->item(row, column)->text(); };
    QVERIFY(summary().startsWith("Incomplete"));
    QVERIFY(summary().contains("Known differences 2"));
    QCOMPARE(cell(0, 3), "5  ·  Removed by policy");
    QCOMPARE(cell(0, 4), "1  ·  Removed by policy");
    QCOMPARE(cell(0, 5), "Required");
    QCOMPARE(cell(0, 6), "Incomplete");
    QCOMPARE(cell(2, 6), "Agree");
    QCOMPARE(cell(3, 1), "x-option");
    QCOMPARE(cell(3, 2), "2");
    QCOMPARE(cell(3, 3), "4  ·  Kept");
    QCOMPARE(cell(3, 4), "3  ·  Kept");
    QCOMPARE(cell(3, 6), "Different");
    QCOMPARE(cell(4, 3), "8  ·  Missing");
    QCOMPARE(cell(4, 4), "Not selected");
    QCOMPARE(cell(5, 6), "Agree");
    auto inspect = [&](Qt::Key source, int record, QString side, int position, QString value) {
        const auto previous = table->currentRow();
        key(source, Qt::ControlModifier);
        QTRY_VERIFY(QApplication::activeModalWidget() &&
                    QApplication::activeModalWidget() != dialog);
        auto* inspector = QApplication::activeModalWidget();
        auto* fields = inspector->findChild<QTableWidget*>("fieldTable");
        QVERIFY(fields);
        QTRY_VERIFY(fields->hasFocus());
        QVERIFY(label(*inspector, "fieldRecord").contains(QString("#%1").arg(record)));
        QCOMPARE(fields->item(fields->currentRow(), 0)->text(), side);
        QCOMPARE(fields->item(fields->currentRow(), 1)->text().toInt(), position);
        QCOMPARE(fields->item(fields->currentRow(), 3)->text(), cell(previous, 2));
        QCOMPARE(inspector->findChild<QPlainTextEdit*>("fieldValue")->toPlainText(), value);
        key(Qt::Key_Escape);
        QTRY_VERIFY(table && table->hasFocus());
        QCOMPARE(table->currentRow(), previous);
    };
    inspect(Qt::Key_1, 1, "Request", 5, "");
    key(Qt::Key_Down);
    auto changeRule = [&] {
        toggle->setFocus();
        key(Qt::Key_Space);
        QTRY_VERIFY(table->hasFocus());
    };
    changeRule();
    QCOMPARE(cell(1, 5), "Ignored");
    QCOMPARE(cell(1, 6), "—");
    QCOMPARE(ignored->count(), 1);
    QVERIFY(ignored->item(0)->text().contains("Request  ·  x-ignore"));
    QVERIFY(summary().startsWith("Incomplete"));
    QVERIFY(summary().contains("Known differences 1"));
    QCOMPARE(cell(0, 5), "Required");
    key(Qt::Key_Down);
    key(Qt::Key_Down);
    capture(*dialog, "field-comparison");
    inspect(Qt::Key_1, 1, "Request", 4, "\"second\"");
    inspect(Qt::Key_2, 2, "Request", 3, "\"second \"");
    changeRule();
    QCOMPARE(cell(2, 5), "Ignored");
    QCOMPARE(cell(3, 5), "Ignored");
    QCOMPARE(cell(5, 5), "Required");
    QVERIFY(summary().contains("Known differences 0"));
    changeRule();
    key(Qt::Key_Down);
    inspect(Qt::Key_1, 1, "Response", 8, "");
    key(Qt::Key_2, Qt::ControlModifier);
    QCOMPARE(QApplication::activeModalWidget(), dialog.data());
    changeRule();
    key(Qt::Key_Down);
    inspect(Qt::Key_1, 1, "Response", 1, "\"\"");
    key(Qt::Key_Home, Qt::ControlModifier);
    QCOMPARE(table->currentRow(), 0);
    changeRule();
    QVERIFY(summary().startsWith("Different"));
    table->setCurrentCell(5, 1);
    changeRule();
    table->setCurrentCell(2, 1);
    changeRule();
    QVERIFY(summary().startsWith("Incomplete"));
    QVERIFY(summary().contains("Required occurrences 0"));
    QCOMPARE(ignored->count(), 5);
    ignored->setCurrentRow(2);
    ignored->setFocus();
    key(Qt::Key_Return);
    QVERIFY(dialog && table);
    QTRY_VERIFY(table && table->hasFocus());
    QCOMPARE(table->currentRow(), 2);
    changeRule();
    QVERIFY(summary().startsWith("Different"));
    key(Qt::Key_Escape);
    QTRY_VERIFY(!dialog);
    QTRY_VERIFY(history->hasFocus());
    QCOMPARE(history->currentIndex(), current);
    QCOMPARE(filter->text(), "after");
    QCOMPARE(label(w, "slots"), pinned);
    key(Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
    compare();
    QTRY_VERIFY(QApplication::activeModalWidget());
    dialog = QApplication::activeModalWidget();
    table = dialog->findChild<QTableWidget*>("fieldResults");
    QCOMPARE(cell(1, 5), "Required");
    QCOMPARE(cell(3, 3), "3  ·  Kept");
    QCOMPARE(cell(3, 4), "4  ·  Kept");
    key(Qt::Key_2, Qt::ControlModifier);
    QTRY_VERIFY(QApplication::activeModalWidget() && QApplication::activeModalWidget() != dialog);
    w.closeProject();
    QTRY_VERIFY(!dialog);
    QTRY_VERIFY(!QApplication::activeModalWidget());
    mapp::Project reopened(QFileInfo(path).filesystemAbsoluteFilePath(),
                           mapp::Project::Open::existing);
    QVERIFY(reopened.latest() == revision);
    const auto saved = reopened.load(revision);
    QCOMPARE(saved.rows.at(1).request_fields.at(2).value, std::string("second "));
    QVERIFY(saved.rows.at(0).request_fields.at(3).value.empty());
}

void DesktopTest::fieldRepresentations() {
    using namespace mapp::har;
    applyTheme();
    Workspace w;
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto data = synthetic(3);
    data.policy = "review-details-v1";
    for (auto& record : data.rows)
        record.response_fields = {{17, "X-Case", FieldState::present, "\xef\xbb\xbf\t\\n"}};
    data.rows[0].evidence = PreservedBytes{"OMIT_BYTES"};
    data.rows[1].response_fields[0].value = "\xc3";
    data.rows[2].body = BodyState::removed;
    data.rows[2].text.clear();
    w.showSource(std::move(data), {"synthetic", 8}, "Reviewed");
    auto* history = w.findChild<QTableView*>("history");
    int index = 0;
    for (auto body : {"Preserved bytes (10)", "Exported text", "Removed"}) {
        QTRY_VERIFY(history->hasFocus());
        QCOMPARE(history->currentIndex().row(), index ? index - 1 : 0);
        if (index)
            key(Qt::Key_Down);
        QCOMPARE(history->currentIndex().row(), index);
        key(Qt::Key_B, Qt::AltModifier);
        QCOMPARE(history->currentIndex().row(), index);
        key(Qt::Key_I, Qt::ControlModifier);
        QTRY_VERIFY(QApplication::activeModalWidget());
        QPointer<QWidget> dialog = QApplication::activeModalWidget();
        auto* table = dialog->findChild<QTableWidget*>("fieldTable");
        QVERIFY(table);
        // A modal widget can exist before the window system moves focus to it.
        QTRY_VERIFY(table->hasFocus());
        QVERIFY(label(*dialog, "fieldRecord").contains("Slot B"));
        QCOMPARE(label(*dialog, "fieldRecord"),
                 QString("Record #%1   ·   r8   ·   Slot B").arg(index + 1));
        QVERIFY(label(*dialog, "fieldBody").contains(body));
        QVERIFY(!label(*dialog, "fieldBody").contains("OMIT_BYTES"));
        auto* value = dialog->findChild<QPlainTextEdit*>("fieldValue");
        QVERIFY(value);
        if (index == 1) {
            QVERIFY(label(*dialog, "fieldEvidence").contains("invalid UTF-8"));
            QVERIFY(value->toPlainText().isEmpty());
        } else {
            QCOMPARE(value->toPlainText(), QString("\"\\ufeff\\t\\\\n\""));
        }
        key(Qt::Key_Escape);
        QTRY_VERIFY(!dialog);
        // Compare the same B occurrence as the inspector, keeping the first record in A.
        QGuiApplication::sync();
        QTRY_VERIFY(w.isActiveWindow() && history->hasFocus());
        QCOMPARE(history->currentIndex().row(), index);
        if (!index)
            key(Qt::Key_A, Qt::AltModifier);
        key(Qt::Key_B, Qt::ControlModifier);
        QTRY_VERIFY(QApplication::activeModalWidget());
        dialog = QApplication::activeModalWidget();
        QTRY_VERIFY(dialog->isActiveWindow());
        const QString source = index == 0   ? "10 preserved bytes"
                               : index == 1 ? "text only"
                                            : "Removed";
        QCOMPARE(label(*dialog, "byteSources"),
                 QString("r8    ·    A #1   10 preserved bytes    /    B #%1   %2")
                     .arg(index + 1)
                     .arg(source));
        if (!index) {
            QVERIFY(label(*dialog, "byteSummary").startsWith("Agree"));
            auto* pane = dialog->findChild<QTableWidget*>("byteB");
            QVERIFY(pane);
            QCOMPARE(pane->item(0, 1)->text(), "4F");
        } else {
            QVERIFY(label(*dialog, "byteSummary").startsWith("Incomplete"));
            QVERIFY(!dialog->findChild<QTableWidget*>());
            QVERIFY(label(*dialog, "byteReason").contains("approved original bytes"));
        }
        key(Qt::Key_Escape);
        QTRY_VERIFY(!dialog);
        QGuiApplication::sync();
        QTRY_VERIFY(w.isActiveWindow() && history->hasFocus());
        QCOMPARE(history->currentIndex().row(), index);
        ++index;
    }
    key(Qt::Key_F, Qt::ControlModifier);
    QTRY_VERIFY(w.findChild<QLineEdit*>("filter")->hasFocus());
    type("hidden");
    key(Qt::Key_I, Qt::ControlModifier);
    QVERIFY(!QApplication::activeModalWidget());
    QVERIFY(w.statusBar()->currentMessage().contains("visible"));
}

void DesktopTest::hexNavigation() {
    using namespace mapp::har;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath("bytes.db");
    constexpr size_t size = 1'048'576;
    {
        std::string a(size, 'A');
        a[7] = '\0';
        auto b = a;
        b[7] = '\xff';
        b[size - 3] = 'Z';
        b[size - 2] = 'Y';
        mapp::Project project(QFileInfo(path).filesystemAbsoluteFilePath());
        std::istringstream source(R"({"log":{"version":"1.2","entries":[
         {"request":{"method":"GET"},"response":{"status":200,"content":{
          "mimeType":"text/plain","text":"same saved display"}},"time":1},
         {"request":{"method":"GET"},"response":{"status":200,"content":{
          "mimeType":"text/plain","text":"same saved display"}},"time":2}
        ]}})");
        DetailReview review;
        review[1].evidence = PreservedBytes{a};
        review[2].evidence = PreservedBytes{b};
        auto result = mapp::import_revision(
            project, source,
            [](size_t) { return Approval{"GET", "delivery", Permission::approve}; }, {}, review);
        QVERIFY(std::holds_alternative<mapp::ImportedRevision>(result));
    }
    applyTheme();
    Preferences prefs(dir.filePath("preferences.json"));
    Workspace w(prefs);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    QVERIFY(w.openProject(path));
    auto* history = w.findChild<QTableView*>("history");
    QTRY_VERIFY(history->hasFocus());
    key(Qt::Key_A, Qt::AltModifier);
    key(Qt::Key_Down);
    key(Qt::Key_B, Qt::AltModifier);
    key(Qt::Key_Return, Qt::ControlModifier);
    QVERIFY(label(w, "summary").startsWith("Agree"));
    auto* lines = w.findChild<QTableView*>("comparison");
    QTRY_VERIFY(lines->hasFocus());
    auto previous = lines->currentIndex();
    key(Qt::Key_B, Qt::ControlModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    QPointer<QWidget> dialog = QApplication::activeModalWidget();
    auto* left = dialog->findChild<QTableWidget*>("byteA");
    auto* right = dialog->findChild<QTableWidget*>("byteB");
    auto* detail = dialog->findChild<QLineEdit*>("byteDetail");
    QVERIFY(left && right && detail && detail->isReadOnly());
    QTRY_VERIFY(left->hasFocus());
    QVERIFY(label(*dialog, "byteSummary").contains("2 changed ranges"));
    auto check = [&](int offset, QString a, QString b, QString state) {
        const auto address = "0x" + QString::number(offset, 16).rightJustified(8, '0').toUpper();
        for (auto* table : {left, right}) {
            const int row = table->currentRow();
            QVERIFY(row >= 0 && row < table->rowCount());
            QVERIFY(table->rowCount() <= 257);
            QVERIFY(!(table->item(row, 1)->flags() & Qt::ItemIsEditable));
            QCOMPARE(table->editTriggers(), QAbstractItemView::NoEditTriggers);
            auto* api = QAccessible::queryAccessibleInterface(table);
            QVERIFY(api && api->tableInterface());
            for (int col : {0, 1, 3}) {
                auto* cell = api->tableInterface()->cellAt(row, col);
                QVERIFY(cell && cell->state().selected);
                QString expected = col == 0 ? address : col == 3 ? state : table == left ? a : b;
                QCOMPARE(cell->text(QAccessible::Name), expected);
                QCOMPARE(table->item(row, col)->text(), expected);
            }
        }
        auto* api = QAccessible::queryAccessibleInterface(detail);
        QVERIFY(api && api->state().readOnly);
        const auto text = api->text(QAccessible::Value);
        QCOMPARE(text, detail->text());
        QVERIFY(text.contains(address) && text.contains(QString::number(offset)));
        QVERIFY(text.contains("A " + a) && text.contains("B " + b) && text.contains(state));
        QCOMPARE(left->currentRow(), right->currentRow());
        QCOMPARE(left->verticalScrollBar()->value(), right->verticalScrollBar()->value());
        qInfo().noquote() << "Bytes" << text;
    };
    check(0, "41", "41", "Equal");
    QCOMPARE(label(*dialog, "bytePage"), "Page 1 of 4096");
    key(Qt::Key_F7);
    check(7, "00", "FF", "Changed");
    capture(*dialog, "hex-first");
    key(Qt::Key_Tab);
    QTRY_VERIFY(right->hasFocus());
    key(Qt::Key_PageDown);
    check(263, "41", "41", "Equal");
    key(Qt::Key_PageUp);
    check(7, "00", "FF", "Changed");
    key(Qt::Key_F7);
    check(size - 3, "41", "5A", "Changed");
    QCOMPARE(label(*dialog, "bytePage"), "Page 4096 of 4096");
    QCOMPARE(right->item(right->currentRow(), 2)->text(), QString("Z"));
    key(Qt::Key_Tab);
    QTRY_VERIFY(detail->hasFocus());
    key(Qt::Key_Backtab, Qt::ShiftModifier);
    QTRY_VERIFY(right->hasFocus());
    capture(*dialog, "hex-distant");
    key(Qt::Key_Down);
    check(size - 2, "41", "59", "Changed");
    key(Qt::Key_End);
    check(size, "END", "END", "End");
    key(Qt::Key_PageUp);
    check(size - 257, "41", "41", "Equal");
    key(Qt::Key_End);
    check(size, "END", "END", "End");
    key(Qt::Key_F7, Qt::ShiftModifier);
    check(size - 3, "41", "5A", "Changed");
    key(Qt::Key_F7, Qt::ShiftModifier);
    check(7, "00", "FF", "Changed");
    key(Qt::Key_Home);
    check(0, "41", "41", "Equal");
    right->verticalScrollBar()->setValue(32);
    QCOMPARE(left->verticalScrollBar()->value(), 32);
    const auto target = right->visualItemRect(right->item(36, 1)).center();
    QTest::mouseClick(right->viewport(), Qt::LeftButton, Qt::NoModifier, target);
    check(36, "41", "41", "Equal");
    QTest::mouseClick(right->viewport(), Qt::LeftButton, Qt::ControlModifier, target);
    check(36, "41", "41", "Equal");
    right->setCurrentCell(255, 1);
    check(255, "41", "41", "Equal");
    key(Qt::Key_Down);
    check(256, "41", "41", "Equal");
    key(Qt::Key_Up);
    check(255, "41", "41", "Equal");
    key(Qt::Key_Escape);
    QTRY_VERIFY(!dialog);
    QTRY_VERIFY(lines->hasFocus());
    QCOMPARE(lines->currentIndex(), previous);
    key(Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
    key(Qt::Key_B, Qt::ControlModifier);
    QTRY_VERIFY(QApplication::activeModalWidget());
    dialog = QApplication::activeModalWidget();
    left = dialog->findChild<QTableWidget*>("byteA");
    right = dialog->findChild<QTableWidget*>("byteB");
    detail = dialog->findChild<QLineEdit*>("byteDetail");
    QVERIFY(left && right && detail);
    QTRY_VERIFY(left->hasFocus());
    key(Qt::Key_F7);
    check(7, "FF", "00", "Changed");
    w.closeProject();
    QTRY_VERIFY(!dialog);
}

void DesktopTest::hexBoundaries() {
    using namespace mapp::har;
    applyTheme();
    Workspace w;
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto* history = w.findChild<QTableView*>("history");
    auto open = [&](Snapshot records) {
        w.showSource(std::move(records), {"local", 9}, "Saved records");
        QTRY_VERIFY(history->hasFocus());
        key(Qt::Key_A, Qt::AltModifier);
        key(Qt::Key_B, Qt::ControlModifier);
        QVERIFY(!QApplication::activeModalWidget());
        QVERIFY(w.statusBar()->currentMessage().contains("Assign both"));
        key(Qt::Key_Down);
        key(Qt::Key_B, Qt::AltModifier);
        key(Qt::Key_B, Qt::ControlModifier);
        QTRY_VERIFY(QApplication::activeModalWidget());
    };
    auto records = [](std::string a, std::string b) {
        auto data = synthetic(2);
        data.policy = "review-details-v1";
        data.rows[0].evidence = PreservedBytes{std::move(a)};
        data.rows[1].evidence = PreservedBytes{std::move(b)};
        return data;
    };
    for (bool swap : {false, true}) {
        std::string shortSide(256, 'B');
        std::string longSide = shortSide + " !";
        if (swap)
            std::swap(shortSide, longSide);
        open(records(shortSide, longSide));
        QPointer<QWidget> dialog = QApplication::activeModalWidget();
        QVERIFY(dialog);
        auto* a = dialog->findChild<QTableWidget*>("byteA");
        auto* b = dialog->findChild<QTableWidget*>("byteB");
        auto* text = dialog->findChild<QLineEdit*>("byteDetail");
        QVERIFY(a && b && text);
        QTRY_VERIFY(a->hasFocus());
        key(Qt::Key_F7);
        auto* shorter = swap ? b : a;
        auto* longer = swap ? a : b;
        QCOMPARE(shorter->rowCount(), 3);
        QCOMPARE(shorter->currentRow(), 0);
        QCOMPARE(longer->currentRow(), 0);
        QCOMPARE(shorter->item(0, 1)->text(), "END");
        QCOMPARE(shorter->item(0, 2)->text(), "End of input");
        QCOMPARE(longer->item(0, 2)->text(), "Space");
        QVERIFY(text->text().contains(swap ? "A only" : "B only"));
        QVERIFY(text->text().contains("0x00000100"));
        key(Qt::Key_Down);
        QCOMPARE(shorter->item(1, 2)->text(), "Past end");
        QCOMPARE(longer->item(1, 2)->text(), "!");
        QVERIFY(text->text().contains("257"));
        key(Qt::Key_Down);
        QCOMPARE(shorter->item(2, 2)->text(), "Past end");
        QCOMPARE(longer->item(2, 1)->text(), "END");
        key(Qt::Key_PageUp);
        QCOMPARE(longer->rowCount(), 256);
        QCOMPARE(longer->currentRow(), 2);
        key(Qt::Key_PageDown);
        QCOMPARE(longer->rowCount(), 3);
        QCOMPARE(longer->currentRow(), 2);
        QCOMPARE(shorter->currentRow(), 2);
        if (!swap)
            capture(*dialog, "hex-tail");
        key(Qt::Key_Escape);
        QTRY_VERIFY(!dialog);
        QTRY_VERIFY(history->hasFocus());
    }
    open(records("", ""));
    QPointer<QWidget> dialog = QApplication::activeModalWidget();
    QVERIFY(dialog);
    auto* left = dialog->findChild<QTableWidget*>("byteA");
    QVERIFY(left);
    QTRY_VERIFY(left->hasFocus());
    QVERIFY(label(*dialog, "byteSummary").startsWith("Agree"));
    QCOMPARE(left->rowCount(), 1);
    QCOMPARE(left->item(0, 1)->text(), "END");
    key(Qt::Key_F7);
    QCOMPARE(left->currentRow(), 0);
    w.showSource(texts("replacement", "replacement"), {"other", 1}, "Replacement");
    QTRY_VERIFY(!dialog);
    w.activateWindow();

    auto incomplete = [&](Snapshot data, const QString& source, const QString& reason) {
        open(std::move(data));
        QPointer<QWidget> blocked = QApplication::activeModalWidget();
        QVERIFY(blocked);
        QTRY_VERIFY(blocked->isActiveWindow());
        QVERIFY(label(*blocked, "byteSummary").startsWith("Incomplete"));
        QVERIFY(label(*blocked, "byteSources").contains(source));
        QVERIFY(label(*blocked, "byteReason").contains(reason));
        QVERIFY(!blocked->findChild<QTableWidget*>() && !blocked->findChild<QLineEdit*>());
        if (source == "text only")
            capture(*blocked, "hex-text-only");
        key(Qt::Key_Escape);
        QTRY_VERIFY(!blocked);
        QTRY_VERIFY(history->hasFocus());
    };
    incomplete(texts("same", "same"), "text only", "approved original bytes");
    auto data = records("same", "same");
    data.rows[1].evidence = DerivedDisplay{};
    incomplete(data, "derived display", "approved original bytes");
    data.rows[0].body = BodyState::removed;
    data.rows[0].text.clear();
    incomplete(data, "Removed", "approved original bytes");
    incomplete(records(std::string(1'048'577, 'a'), ""), "1048577", "limit");
}

void DesktopTest::profiles() {
    applyTheme();
    Workspace w;
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    key(Qt::Key_D, Qt::ControlModifier);
    auto compare = [&] {
        key(Qt::Key_A, Qt::AltModifier);
        key(Qt::Key_Down);
        key(Qt::Key_B, Qt::AltModifier);
        key(Qt::Key_Return, Qt::ControlModifier);
    };
    compare();
    auto* tabs = w.findChild<QTabBar*>("profiles");
    QVERIFY(tabs);
    QCOMPARE(tabs->count(), 4);
    QCOMPARE(tabs->tabText(tabs->currentIndex()), "Ordered lines");
    auto select = [&](QString name) {
        for (int i = 0; i < tabs->count(); ++i) {
            if (tabs->tabText(i) == name) {
                tabs->setCurrentIndex(i);
                return;
            }
        }
        QFAIL("Missing comparison profile");
    };
    auto* table = w.findChild<QTableView*>("comparison");
    auto* pairing = w.findChild<QComboBox*>("pairing");
    auto* left = w.findChild<QPlainTextEdit*>("profileA");
    auto* right = w.findChild<QPlainTextEdit*>("profileB");
    QVERIFY(table && pairing && left && right);
    const auto revision = label(w, "title");
    const auto assigned = label(w, "slots");
    QCOMPARE(label(w, "summary"), "Different  ·  1 deletion");
    auto cell = [&](int row, int col) { return table->model()->index(row, col).data().toString(); };
    QCOMPARE(cell(0, 2), "○ Optional");
    key(Qt::Key_J, Qt::ControlModifier);
    QCOMPARE(cell(1, 2), "○ Optional");
    QCOMPARE(cell(2, 2), "● Required");
    table->selectRow(1);
    QVERIFY(table->selectionModel()->hasSelection());
    tabs->setFocus();
    key(Qt::Key_Right);
    key(Qt::Key_Right);
    QCOMPARE(tabs->tabText(tabs->currentIndex()), "Distinct values");
    QVERIFY(!pairing->isVisible() && !table->isVisible());
    QCOMPARE(label(w, "summary"), "Agree  ·  2 distinct values");
    QVERIFY(label(w, "certainty").contains("order and multiplicity"));
    QVERIFY(left->toPlainText().contains("standard × 2"));
    QVERIFY(right->toPlainText().contains("standard × 1"));
    capture(w, "distinct");
    key(Qt::Key_J, Qt::ControlModifier);
    QCOMPARE(table->model()->rowCount(), 0);
    QVERIFY(!table->selectionModel()->hasSelection());
    QCOMPARE(pairing->count(), 0);
    QVERIFY(!label(w, "certainty").contains("Optional"));
    QTest::mouseClick(tabs, Qt::LeftButton, Qt::NoModifier, tabs->tabRect(0).center());
    QCOMPARE(label(w, "summary"), "Different  ·  1 deletion");
    QCOMPARE(pairing->currentIndex(), 1);
    QVERIFY(!table->selectionModel()->hasSelection());
    QCOMPARE(table->currentIndex().row(), 1);
    QCOMPARE(label(w, "title"), revision);
    QCOMPARE(label(w, "slots"), assigned);
    QCOMPARE(cell(1, 0), "2");
    QCOMPARE(cell(1, 2), "○ Optional");
    QCOMPARE(cell(1, 3), "1");
    QCOMPARE(cell(2, 0), "3");
    QCOMPARE(cell(2, 2), "● Required");
    QCOMPARE(cell(2, 3), "2");
    QVERIFY(!w.statusBar()->currentMessage().contains("No alternative pairing"));
    capture(w, "restored");
    key(Qt::Key_J, Qt::ControlModifier);
    QCOMPARE(cell(0, 2), "○ Optional");
    select("Preserved text");
    QCOMPARE(left->toPlainText(), "standard\\n\nstandard\\n\nexpress\\n\n");
    QCOMPARE(right->toPlainText(), "standard\\n\nexpress\\n\n");
    QVERIFY(label(w, "certainty").contains("assigned"));
    capture(w, "preserved");
    w.showSource(texts("a\r\n", "a\n"), {"endings", 2}, "Terminators");
    QVERIFY(left->toPlainText().isEmpty() && right->toPlainText().isEmpty());
    compare();
    QCOMPARE(label(w, "summary"), "Agree  ·  0 changes");
    QCOMPARE(cell(0, 2), "● Required");
    key(Qt::Key_J, Qt::ControlModifier);
    QVERIFY(w.statusBar()->currentMessage().contains("Ctrl+J"));
    select("Preserved text");
    QVERIFY(!w.statusBar()->currentMessage().contains("No alternative pairing"));
    QCOMPARE(table->model()->rowCount(), 0);
    QVERIFY(label(w, "summary").startsWith("Different"));
    QCOMPARE(left->toPlainText(), "a\\r\\n\n");
    select("Ordered lines");
    QCOMPARE(cell(0, 2), "● Required");
    const std::string object = R"({"x":"ice","y":2})";
    w.showSource(texts(object, R"({ "y": 2, "x":"ice" })"), {"json", 3}, "JSON");
    compare();
    select("JSON values");
    QVERIFY(label(w, "summary").startsWith("Agree"));
    QCOMPARE(left->toPlainText(), right->toPlainText());
    capture(w, "json");
    for (const std::string bad : {R"({"x":1,"x":2})", R"({"obj":{"a":1,"\u0061":2}})"}) {
        w.showSource(texts(bad, bad), {"json", 4}, "Repeated key");
        compare();
        select("JSON values");
        QVERIFY(label(w, "summary").startsWith("Unsupported"));
        QVERIFY(label(w, "certainty").contains("duplicate", Qt::CaseInsensitive));
        QVERIFY(left->toPlainText().isEmpty() && right->toPlainText().isEmpty());
        QVERIFY(!table->isVisible());
        capture(w, bad.find("obj") == std::string::npos ? "duplicate" : "nested");
    }
    w.showSource(texts("<b>ice</b>", "<b>ice</b>"), {"literal", 5}, "Markup");
    compare();
    select("Preserved text");
    QCOMPARE(left->toPlainText(), "<b>ice</b>");
    key(Qt::Key_A, Qt::AltModifier);
    QVERIFY(!tabs->isEnabled());
    QVERIFY(left->toPlainText().isEmpty() && right->toPlainText().isEmpty());
    w.showSource(texts("", std::nullopt), {"missing", 6}, "Missing");
    compare();
    QVERIFY(!tabs->isEnabled());
    QVERIFY(label(w, "certainty").contains("Missing"));
}
void DesktopTest::jsonDifferences() {
    Workspace w;
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto* tabs = w.findChild<QTabBar*>("profiles");
    auto* path = w.findChild<QLineEdit*>("jsonDifference");
    auto* left = w.findChild<QPlainTextEdit*>("profileA");
    auto* right = w.findChild<QPlainTextEdit*>("profileB");
    QVERIFY(tabs && path && path->isReadOnly() && left && right);
    auto compare = [&](const std::string& a, const std::string& b) {
        w.showSource(texts(a, b), {"json", 1}, "JSON example");
        QVERIFY(!path->isVisible() && path->text().isEmpty());
        key(Qt::Key_A, Qt::AltModifier);
        key(Qt::Key_Down);
        key(Qt::Key_B, Qt::AltModifier);
        key(Qt::Key_Return, Qt::ControlModifier);
        tabs->setCurrentIndex(3);
    };
    const std::string small = "9007199254740992", large = "9007199254740993";
    compare(small, large);
    QVERIFY(label(w, "summary").startsWith("Different"));
    QVERIFY(path->isVisible());
    QCOMPARE(path->text(), "$");
    QCOMPARE(left->toPlainText(), QString::fromStdString(small));
    QCOMPARE(right->toPlainText(), QString::fromStdString(large));
    capture(w, "integers");
    compare(large, small);
    QCOMPARE(path->text(), "$");
    QVERIFY(label(w, "summary").startsWith("Different"));
    const std::string a = R"({ "items": [{"n":[1,2]}], "z":0 })";
    compare(a, R"({"z":0,"items":[{"n":[2,1]}]})");
    QCOMPARE(path->text(), R"($["items"][0]["n"][0])");
    capture(w, "array");
    tabs->setCurrentIndex(1);
    QVERIFY(!path->isVisible() && path->text().isEmpty());
    QVERIFY(left->toPlainText().contains(R"({ \"items\": [{\"n\":[1,2]}], \"z\":0 })"));
    compare(a, R"({"z":0,"items":[{"n":[1,2]}]})");
    QVERIFY(label(w, "summary").startsWith("Agree"));
    QVERIFY(!path->isVisible() && path->text().isEmpty());
    compare("[0,1]", "[1,9223372036854775808]");
    QCOMPARE(label(w, "summary"), "Unsupported comparison  ·  B");
    QVERIFY(label(w, "certainty").contains("9223372036854775807"));
    QVERIFY(!path->isVisible() && path->text().isEmpty());
    QVERIFY(left->toPlainText().isEmpty() && right->toPlainText().isEmpty());
    capture(w, "precision");
    const std::string name(33000, 'x');
    compare("{\"" + name + "\":0}", "{}");
    QCOMPARE(path->text(), QString::fromStdString("$[\"" + name + "\"]"));
    key(Qt::Key_A, Qt::AltModifier);
    QVERIFY(!path->isVisible() && path->text().isEmpty());
}
void DesktopTest::recompute() {
    bool folded = false;
    int calls = 0;
    std::function<void()> beforeReturn;
    Comparison view(nullptr, [&](const mapp::Source& a, const mapp::Source& b) {
        ++calls;
        mapp::detail::Equality* sameLetter = [](std::string_view x, std::string_view y) {
            return x == y || (x == "a" && y == "A") || (x == "A" && y == "a");
        };
        auto result =
            folded ? mapp::detail::classify(a, b, *sameLetter) : mapp::compare_lines(a, b);
        if (auto finishLater = std::exchange(beforeReturn, {}))
            finishLater();
        return result;
    });
    const auto pair = texts("a", "a\nA");
    auto* tabs = view.findChild<QTabBar*>("profiles");
    auto* pairing = view.findChild<QComboBox*>("pairing");
    auto* note = view.findChild<QLabel*>("certainty");
    auto* examples = view.findChild<QLabel*>("linkExamples");
    auto* summary = view.findChild<QLabel*>("summary");
    auto* model = view.table->model();
    QVERIFY(tabs && pairing && note && examples && summary && model);
    auto cell = [&](int row, int column) { return model->index(row, column).data().toString(); };
    auto exact = [&] {
        return examples->isHidden() && examples->text().isEmpty() && pairing->count() == 0 &&
               model->rowCount() == 2 && cell(0, 2) == "● Required" && cell(0, 3) == "1" &&
               !note->text().contains("Optional") && summary->text().contains("1 addition");
    };
    auto restart = [&] {
        tabs->setCurrentIndex(1);
        tabs->setCurrentIndex(0);
    };
    view.compare(pair.rows[0], pair.rows[1]);
    QVERIFY(exact());
    folded = true;
    restart();
    QCOMPARE(calls, 2);
    QVERIFY(examples->text().contains("○ Optional A1→B2"));
    QVERIFY(!examples->text().contains("Required"));
    QCOMPARE(cell(0, 2), "○ Optional");
    QVERIFY(view.flip());
    QCOMPARE(cell(1, 2), "○ Optional");
    QCOMPARE(cell(1, 3), "2");
    QCOMPARE(cell(1, 4), "A");
    QVERIFY(note->text().contains("Optional"));
    folded = false;
    restart();
    QVERIFY(exact());
    QCOMPARE(calls, 3);

    // Hold a folded result until a newer exact request on the same tab finishes.
    folded = true;
    beforeReturn = [&] {
        folded = false;
        restart();
        QVERIFY(exact());
    };
    restart();
    QCOMPARE(calls, 5);
    QVERIFY(exact());

    // An obsolete result cannot repopulate a cleared assignment either.
    beforeReturn = [&] { view.clear(); };
    restart();
    QCOMPARE(model->rowCount(), 0);
    QVERIFY(!tabs->isEnabled() && !view.flip());

    const std::string many(1024, '\n');
    const auto large = texts(many, many);
    view.compare(large.rows[0], large.rows[1]);
    QVERIFY(note->text().contains("Incomplete"));
    QVERIFY(tabs->isEnabled());
    tabs->setCurrentIndex(2);
    QVERIFY(summary->text().contains("Agree"));
    tabs->setCurrentIndex(0);
    QVERIFY(note->text().contains("Incomplete"));
    QCOMPARE(model->rowCount(), 0);
    // A late failure must not erase a newer successful comparison.
    beforeReturn = [&] { view.compare(pair.rows[0], pair.rows[1]); };
    restart();
    QVERIFY(exact());
}
void DesktopTest::paging() {
    for (int count : {0, Rows::page, Rows::page + 1, Rows::page * 2 + 37}) {
        Rows model;
        model.reset(synthetic(count), {"fixture", 1});
        QCOMPARE(model.rowCount(), std::min(Rows::page, count));
        QAbstractItemModelTester tester(&model,
                                        QAbstractItemModelTester::FailureReportingMode::QtTest);
        tester.setUseFetchMore(false);
        model.reset(synthetic(count), {"fixture", 2});
        QSignalSpy spy(&model, &Rows::rowsInserted);
        while (model.canFetchMore()) {
            int before = model.rowCount();
            model.fetchMore();
            QCOMPARE(model.rowCount() - before, std::min(Rows::page, count - before));
            QCOMPARE(spy.last()[1].toInt(), before);
            QCOMPARE(spy.last()[2].toInt(), model.rowCount() - 1);
        }
        for (int i = 0; i < count; ++i)
            QCOMPARE(model.at(i)->ordinal, size_t(i + 1));
        auto calls = spy.count();
        model.fetchMore();
        QCOMPARE(spy.count(), calls);
        QCOMPARE(model.rowCount(), count);
        QVERIFY(!model.lookup({{"fixture", 1}, 1}));
        QVERIFY(!model.lookup({{"other", 2}, 1}));
    }
    Workspace w;
    w.showSource(synthetic(600), {"duplicates", 4}, "Duplicates");
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    for (int i = 1; i < Rows::page; ++i)
        key(Qt::Key_Down);
    key(Qt::Key_A, Qt::AltModifier);
    auto detail = label(w, "details");
    QVERIFY(detail.contains("#256 "));
    key(Qt::Key_PageDown, Qt::ControlModifier);
    QCOMPARE(label(w, "details"), detail);
    QVERIFY(label(w, "slots").contains("#256 "));
    key(Qt::Key_Down);
    QVERIFY(label(w, "details").contains("#257 "));
    QVERIFY(label(w, "slots").contains("#256 "));
    qInfo() << "Boundary" << detail << label(w, "details") << label(w, "slots");
}
void DesktopTest::large() {
    const auto path = qEnvironmentVariable("MAPP_LARGE");
    if (path.isEmpty())
        QSKIP("Provide the pinned Large v1 archive in MAPP_LARGE");
    QElapsedTimer timer;
    timer.start();
    Workspace w;
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    auto window = timer.elapsed();
    auto* model = w.findChild<QTableView*>("history")->model();
    w.openLarge(path);
    QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), Rows::page, 90000);
    QCoreApplication::processEvents();
    auto first = timer.elapsed();
    QCOMPARE(model->index(0, 2).data().toString(), "Missing");
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    key(Qt::Key_T, Qt::ControlModifier);
    auto* timeline = w.findChild<QDialog*>("durationTimeline");
    QVERIFY(timeline);
    QCOMPARE(timeline->findChild<QTableView*>("durationRows")->model()->rowCount(), 100000);
    auto* summary = timeline->findChild<QTableView*>("durationGroups")->model();
    QCOMPARE(summary->rowCount(), 1);
    QCOMPARE(summary->index(0, 2).data().toInt(), 100000);
    key(Qt::Key_Escape);
    QTRY_VERIFY(!QApplication::activeModalWidget());
    QCOMPARE(model->rowCount(), Rows::page);
    int calls = 0;
    while (model->canFetchMore({})) {
        int old = model->rowCount();
        model->fetchMore({});
        ++calls;
        QCOMPARE(model->rowCount() - old, std::min(Rows::page, 100000 - old));
    }
    QCOMPARE(calls, 390);
    QCOMPARE(model->rowCount(), 100000);
    for (int i = 0; i < 100000; ++i) {
        QCOMPARE(model->index(i, 0).data().toInt(), i + 1);
        QCOMPARE(model->index(i, 2).data().toString(), "Missing");
    }
    model->fetchMore({});
    QCOMPARE(model->rowCount(), 100000);
    QVERIFY(label(w, "details").contains("#1 "));
    qInfo() << "Window ms" << window << "first page ms" << first << "additional fetches" << calls
            << "last ordinal" << model->index(99999, 0).data().toString();
    w.openLarge("nonexistent");
    w.showSource(texts("x", "y"), {"new", 3}, "Replacement");
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::processEvents();
    QCOMPARE(model->rowCount(), 2);
    QVERIFY(label(w, "title").contains("Replacement"));
    QVERIFY(!w.statusBar()->currentMessage().contains("archive"));
}
void DesktopTest::emptyViews() {
    applyTheme();
    QTemporaryDir root;
    Preferences prefs(root.filePath("empty.json"));
    Workspace w(prefs);
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto* history = w.findChild<QTableView*>("history");
    auto* filter = w.findChild<QLineEdit*>("filter");
    auto* hint = w.findChild<QLabel*>("emptyHistory");
    auto* recover = w.findChild<QPushButton*>("recoverHistory");
    auto* action = w.findChild<QPushButton*>("recoverComparison");
    auto* tabs = w.findChild<QTabBar*>("profiles");
    auto press = [&](QPushButton* button) {
        QVERIFY(button->isVisible());
        button->setFocus();
        key(Qt::Key_Space);
    };
    filter->setText("no source yet");
    QVERIFY(!recover->isVisible());
    const auto path = root.filePath("excluded.db");
    mapp::Revision revision;
    {
        mapp::Project file(QFileInfo(path).filesystemAbsoluteFilePath());
        std::istringstream input(R"({"log":{"version":"1.2","entries":[
          {"request":{"method":"GET","url":"OMIT_ME"},"response":{"status":200},"time":1}
        ]}})");
        const auto report = mapp::import_revision(file, input);
        QVERIFY(std::holds_alternative<mapp::ImportedRevision>(report));
        revision = std::get<mapp::ImportedRevision>(report).revision;
    }
    QVERIFY(w.openProject(path));
    QCOMPARE(history->model()->rowCount(), 0);
    filter->setText("still excluded");
    QVERIFY(hint->text().contains("skipped entries"));
    QCOMPARE(recover->text(), "Review import exclusions");
    press(recover);
    QTRY_VERIFY(QApplication::activeModalWidget());
    auto* report = QApplication::activeModalWidget()->findChild<QPlainTextEdit*>("exclusionReport");
    QVERIFY(report && report->isReadOnly());
    QCOMPARE(report->toPlainText(),
             "revision 1 | admitted 0 | skipped 1\nordinal 1 | entry.excluded\n");
    capture(*QApplication::activeModalWidget(), "exclusions");
    key(Qt::Key_Escape);
    QTRY_VERIFY(recover->hasFocus());
    QCOMPARE(filter->text(), "still excluded");
    w.closeProject();
    {
        mapp::Project file(QFileInfo(path).filesystemAbsoluteFilePath(),
                           mapp::Project::Open::existing);
        QVERIFY(file.latest() == revision);
        const auto saved = file.load(revision);
        QVERIFY(saved.rows.empty());
        QCOMPARE(saved.skipped.size(), 1U);
        QVERIFY(saved.skipped.front().reason == mapp::har::Reason::excluded);
        const auto first = mapp::freeze_bounded(texts("one", "two"), 1);
        QVERIFY(file.save(mapp::freeze_bounded(first, 0)));
    }
    QVERIFY(w.openProject(path));
    press(recover);
    QTRY_VERIFY(QApplication::activeModalWidget());
    report = QApplication::activeModalWidget()->findChild<QPlainTextEdit*>("exclusionReport");
    QVERIFY(report && report->isReadOnly());
    QVERIFY(report->toPlainText().contains("revision 2 | admitted 1 | skipped 1"));
    QVERIFY(report->toPlainText().contains("evicted 1 | retained 0"));
    QVERIFY(report->toPlainText().contains("ordinal 2 | entry.oversize"));
    key(Qt::Key_Escape);
    QTRY_VERIFY(recover->hasFocus());
    w.closeProject();

    auto data = texts("available", std::nullopt);
    data.skipped = {{3, mapp::har::Reason::excluded}};
    w.showSource(std::move(data), {"example", 2}, "Mixed");
    const auto title = label(w, "title");
    key(Qt::Key_A, Qt::AltModifier);
    QVERIFY(label(w, "certainty").contains("Alt+B"));
    key(Qt::Key_Down);
    key(Qt::Key_B, Qt::AltModifier);
    const auto pins = label(w, "slots");
    filter->setText("nothing");
    QCOMPARE(history->model()->rowCount(), 0);
    QVERIFY(hint->isVisible() && hint->text().contains("filter hides all"));
    QCOMPARE(recover->text(), "Clear filter");
    capture(w, "filtered");
    press(recover);
    QTRY_VERIFY(filter->hasFocus());
    QCOMPARE(history->model()->rowCount(), 2);
    QVERIFY(hint->isHidden() && recover->isHidden());
    QCOMPARE(label(w, "slots"), pins);
    filter->setText("before");
    key(Qt::Key_Return, Qt::ControlModifier);
    QVERIFY(label(w, "certainty").contains("B Missing"));
    QCOMPARE(action->text(), "Show B in History");
    capture(w, "missing");
    press(action);
    QTRY_VERIFY(history->hasFocus());
    QCOMPARE(history->currentIndex().row(), 1);
    QCOMPARE(label(w, "slots"), pins);
    QCOMPARE(label(w, "title"), title);
    key(Qt::Key_X, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(action->text(), "Show A in History");
    key(Qt::Key_Up);
    key(Qt::Key_A, Qt::AltModifier);
    QVERIFY(action->isHidden());
    key(Qt::Key_Return, Qt::ControlModifier);
    QCOMPARE(label(w, "summary"), "Agree  ·  0 changes");
    tabs->setCurrentIndex(3);
    QVERIFY(label(w, "certainty").contains("valid JSON"));
    press(action);
    QTRY_VERIFY(tabs->hasFocus());
    key(Qt::Key_Left);
    QVERIFY(action->isHidden());
    QVERIFY(label(w, "summary").startsWith("Agree"));
    QCOMPARE(label(w, "title"), title);
}

void DesktopTest::otherInputs() {
    Workspace w;
    w.show();
    w.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&w));
    auto compare = [&] {
        key(Qt::Key_A, Qt::AltModifier);
        key(Qt::Key_Down);
        key(Qt::Key_B, Qt::AltModifier);
        key(Qt::Key_Return, Qt::ControlModifier);
    };
    w.showSource(texts("ice\n", "ice\nsnow\n"), {"weather", 1}, "Weather");
    compare();
    QCOMPARE(label(w, "summary"), "Different  ·  1 addition");
    QTemporaryDir dir;
    QFile empty(dir.filePath("empty"));
    QVERIFY(empty.open(QIODevice::WriteOnly));
    empty.close();
    w.openPair(empty.fileName(), dir.filePath("absent"));
    compare();
    QVERIFY(label(w, "certainty").contains("A Empty  /  B Missing"));
    w.openPair(empty.fileName(), empty.fileName());
    compare();
    QCOMPARE(label(w, "summary"), "Agree  ·  0 changes");
}

void DesktopTest::printReport() {
    using namespace mapp::evidence;
    using enum Disclosure;
    QStringList expected;
    auto sequence = [&](std::string prefix, std::string_view ending) {
        std::string text;
        for (int i = 1; i <= 256; ++i) {
            auto row = prefix + std::to_string(i);
            auto displayed = row;
            // Keep real separators and literal escape-shaped text in one screen/print row.
            if (i == 1) {
                row += "café\u0085\u2028\u2029東京 \\u2028";
                displayed += "café\\u0085\\u2028\\u2029東京 \\\\u2028";
            }
            text += row;
            text += ending;
            expected << QString::fromStdString(displayed);
        }
        return text;
    };
    const auto left = sequence("Before-", "\r\n");
    const auto right = sequence("After-", "\n");
    FrozenSelection selected{{left, include}, {right, include}, {"PRIVATE_NOTE"}};
    for (auto mode : {ExportMode::reproducible, ExportMode::summary}) {
        if (mode == ExportMode::summary)
            selected.right.decision = omit;
        ExportReview review;
        QVERIFY(review.approve(review.prepare(selected, mode)));
        const auto report = render_report(review, selected, mode);
        QVERIFY(report);
        for (auto media : {QStringLiteral("screen"), QStringLiteral("print")}) {
            QTextDocument doc;
            doc.setMetaInformation(QTextDocument::CssMedia, media);
            doc.setHtml(QString::fromStdString(*report));
            if (media == "print")
                doc.setPageSize({560, 700});
            else
                doc.setTextWidth(560);
            const auto text = doc.toPlainText();
            QVERIFY(!text.contains("PRIVATE_NOTE"));
            QVERIFY(text.contains("No commentary is included."));
            if (mode == ExportMode::summary) {
                QVERIFY(text.contains("Unknown. The comparison is incomplete."));
                QVERIFY(text.contains("The approved right sequence is missing."));
                QVERIFY(text.contains("The approved Lines v1 summary is the only source."));
                QVERIFY(!text.contains("Before-") && !text.contains("After-"));
                continue;
            }

            QVERIFY(text.contains("No. The ordered line values differ."));
            QVERIFY(text.contains("result.txt, left.txt and right.txt"));
            // Compare physical reading order in the continuous and paginated layouts.
            QStringList actual;
            qreal previous = -1;
            for (auto block = doc.begin(); block.isValid(); block = block.next()) {
                const auto row = block.text();
                if (row.startsWith("Before-") || row.startsWith("After-")) {
                    const auto y = doc.documentLayout()->blockBoundingRect(block).top();
                    QVERIFY(y > previous);
                    previous = y;
                    actual << row;
                }
            }
            QCOMPARE(actual, expected);
            if (media == "print") {
                QVERIFY(doc.pageCount() > 2);
                QVERIFY(previous > 2 * doc.pageSize().height());
            }
        }
    }

    // Reviewed notes are available in both modes, with only their intended LF
    // line breaks. Exercise the same encoded note through screen and print.
    const FrozenSelection withNote{
        {"Before-note", include},
        {"After-note", include},
        {"first\nnote café\u0085\u2028\u2029東京 \\u0085 \\u2028 \\u2029\nlast", include}};
    const auto displayedNote = QString::fromStdString(
        "first\nnote café\\u0085\\u2028\\u2029東京 \\\\u0085 \\\\u2028 \\\\u2029\nlast");
    for (auto mode : {ExportMode::reproducible, ExportMode::summary}) {
        ExportReview review;
        QVERIFY(review.approve(review.prepare(withNote, mode)));
        const auto report = render_report(review, withNote, mode);
        QVERIFY(report);
        for (auto media : {QStringLiteral("screen"), QStringLiteral("print")}) {
            QTextDocument doc;
            doc.setMetaInformation(QTextDocument::CssMedia, media);
            doc.setHtml(QString::fromStdString(*report));
            if (media == "print")
                doc.setPageSize({560, 700});
            else
                doc.setTextWidth(560);
            const auto text = doc.toPlainText();
            QVERIFY(text.contains(displayedNote));
            QVERIFY(text.contains("Reviewed commentary"));
            QVERIFY(!text.contains("No commentary is included."));
            QCOMPARE(text.contains("Before-note"), mode == ExportMode::reproducible);
            QCOMPARE(text.contains("After-note"), mode == ExportMode::reproducible);
        }
    }
}

void DesktopTest::offlineReport() {
    using namespace mapp::evidence;
    using enum Disclosure;
    // Open the delivered document with all resource requests intercepted.
    class Reader : public QTextBrowser {
      public:
        int requests = 0;
        QVariant loadResource(int, const QUrl&) override {
            ++requests;
            return {};
        }
    };
    for (auto mode : {ExportMode::reproducible, ExportMode::summary}) {
        FrozenSelection selected{{"Express", include},
                                 {"Pickup", include},
                                 {"<img src='https://invalid.example/x'>", include}};
        QStringList targets{"#result"};
        if (mode == ExportMode::summary)
            selected.right.decision = omit;
        else
            targets << "#left" << "#right";
        targets << "#commentary" << "#question";
        ExportReview review;
        QVERIFY(review.approve(review.prepare(selected, mode)));
        const auto report = render_report(review, selected, mode);
        QVERIFY(report);
        Reader reader;
        reader.resize(380, 200);
        reader.setTextInteractionFlags(Qt::TextBrowserInteraction | Qt::LinksAccessibleByKeyboard);
        reader.setHtml(QString::fromStdString(*report));
        reader.show();
        reader.setFocus();
        QCoreApplication::processEvents();
        QVERIFY(reader.toPlainText().contains("<img src="));
        const auto top = reader.verticalScrollBar()->value();
        for (const auto& target : targets) {
            QTest::keyClick(&reader, Qt::Key_Tab);
            QTest::keyClick(&reader, Qt::Key_Return);
            QCoreApplication::processEvents();
            QCOMPARE(reader.source(), QUrl(target));
            if (target == "#result")
                QVERIFY(reader.verticalScrollBar()->value() > top);
        }
        QCOMPARE(reader.requests, 0);
    }
}

void DesktopTest::receivedBundle() {
    using namespace mapp::evidence;
    const auto name = QStringLiteral("delivery.mappbundle");
    if (qEnvironmentVariableIsSet("MAPP_CHECK_BUNDLE_READER")) {
        // Fresh process, no Workspace, only the sender's file.
        const auto files = QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot;
        QCOMPARE(QDir().entryList(files), QStringList{name});
        QPointer<QDialog> reader = bundleReader(name);
        reader->show();
        reader->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(reader));
        auto* tabs = reader->findChild<QTabWidget*>();
        auto* table = reader->findChild<QTableView*>("comparison");
        QVERIFY(tabs && table);
        QCOMPARE(tabs->count(), 6);
        QCOMPARE(label(*reader, "bundleStatus"), "Result reproduced");
        QVERIFY(label(*reader, "bundleReport").contains("Author identity was not verified."));
        QCOMPARE(label(*reader, "summary"), "Different  ·  1 deletion");
        QVERIFY(label(*reader, "certainty").contains("2 lines retained"));
        QTRY_VERIFY(table->hasFocus());
        QCOMPARE(table->model()->rowCount(), 3);
        key(Qt::Key_J, Qt::ControlModifier);
        QCOMPARE(table->model()->index(0, 2).data().toString(), "− Omitted");
        key(Qt::Key_Up);
        QCOMPARE(table->currentIndex().row(), 0);
        key(Qt::Key_2, Qt::ControlModifier);
        QTRY_COMPARE(tabs->currentIndex(), 2);
        auto* notice = tabs->currentWidget()->findChild<QLabel*>("jumpNotice");
        QVERIFY(notice && notice->isVisible());
        key(Qt::Key_0, Qt::ControlModifier);
        key(Qt::Key_Down);
        key(Qt::Key_Down);
        QCOMPARE(table->currentIndex().row(), 2);
        key(Qt::Key_1, Qt::ControlModifier);
        QPointer<QPlainTextEdit> left = reader->findChild<QPlainTextEdit*>("left.txt");
        QVERIFY(left && left->isReadOnly() && left->hasFocus());
        QCOMPARE(left->textCursor().blockNumber(), 2);
        QVERIFY(left->textCursor().selectedText().contains("express"));
        key(Qt::Key_2, Qt::ControlModifier);
        auto* right = reader->findChild<QPlainTextEdit*>("right.txt");
        QVERIFY(right && right->isReadOnly() && right->hasFocus());
        QCOMPARE(right->textCursor().blockNumber(), 1);
        QVERIFY(right->textCursor().selectedText().contains("express"));
        key(Qt::Key_0, Qt::ControlModifier);
        QTRY_VERIFY(table->hasFocus());
        QCOMPARE(table->currentIndex().row(), 2);
        auto member = [&](const QString& file) {
            auto* view = reader->findChild<QPlainTextEdit*>(file);
            return view && view->isReadOnly() ? view->toPlainText() : QString{};
        };
        QVERIFY(member("manifest.txt").contains("profile lines-v1"));
        QVERIFY(member("result.txt").contains("retained 2"));
        QCOMPARE(member("commentary.txt"), "<b>Delivery</b>");
        key(Qt::Key_Escape);
        QTRY_VERIFY(!reader && !left);
        QCOMPARE(QDir().entryList(files), QStringList{name});
        return;
    }

    applyTheme();
    QTemporaryDir root, recipient;
    QVERIFY(root.isValid() && recipient.isValid());
    const auto packet =
        serialize({"standard\r\nstandard\nexpress", "standard\nexpress", "<b>Delivery</b>"});
    QVERIFY(std::holds_alternative<SerializedBundle>(packet));
    const auto frame = QByteArray::fromStdString(std::get<SerializedBundle>(packet).bytes);
    QFile file(recipient.filePath(name));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    QCOMPARE(file.write(frame), frame.size());
    file.close();
    QProcess child;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert("MAPP_CHECK_BUNDLE_READER", "1");
    child.setProcessEnvironment(environment);
    child.setWorkingDirectory(recipient.path());
    child.start(QCoreApplication::applicationFilePath(), {"receivedBundle"});
    QVERIFY(child.waitForFinished());
    QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0,
             (child.readAllStandardOutput() + child.readAllStandardError()).constData());

    Preferences prefs(root.filePath("preferences.json"));
    QVERIFY(prefs.edit("appearance.theme", Scope::user, "", std::string("dark")).isEmpty());
    Workspace w(prefs);
    w.showSource(texts("other", "private"), {"unrelated", 1}, "Other texts");
    w.show();
    const auto title = label(w, "title");
    QPointer<QDialog> dialog = bundleReader(file.fileName(), &w);
    dialog->open();
    dialog->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(dialog));
    capture(*dialog, "bundle-reader");
    key(Qt::Key_Escape);
    QTRY_VERIFY(!dialog);
    QCOMPARE(label(w, "title"), title);
    QVERIFY(w.findChildren<QPlainTextEdit*>("left.txt").isEmpty());
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), frame);
}

void DesktopTest::bundleCompatibility() {
    using namespace mapp::evidence;
    QTemporaryDir recipient;
    QVERIFY(recipient.isValid());
    QFile file(recipient.filePath("bundle.mappbundle"));
    const auto bundle = std::get<SerializedBundle>(serialize({"one", "two"}));
    const auto original = QByteArray::fromStdString(bundle.bytes);
    auto changed = [&](int member, const char* from, const char* to) {
        auto bytes = original;
        const auto& entry = bundle.members.at(member);
        const auto old = bytes.mid(entry.offset, entry.size);
        auto next = old;
        next.replace(from, to);
        bytes.replace(entry.offset, entry.size, next);
        bytes.replace(QByteArray::fromStdString(entry.sha256),
                      QCryptographicHash::hash(next, QCryptographicHash::Sha256).toHex());
        return bytes;
    };
    auto inspect = [&](const QByteArray& data, QString message, bool displayed,
                       QString summary = {}) {
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(data), data.size());
        file.close();
        QPointer<QDialog> dialog = bundleReader(file.fileName());
        dialog->show();
        const auto report = label(*dialog, "bundleReport");
        QVERIFY2(report.contains(message), qPrintable(report));
        QCOMPARE(bool(dialog->findChild<QPlainTextEdit*>("left.txt")), displayed);
        QCOMPARE(bool(dialog->findChild<QTableView*>("comparison")), !summary.isEmpty());
        if (!summary.isEmpty())
            QCOMPARE(label(*dialog, "summary"), summary);
        dialog->close();
        QTRY_VERIFY(!dialog);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), data);
        file.close();
    };
    inspect(original.left(40), "Invalid bundle structure", false);
    inspect(QByteArray(max_bundle_bytes + 1, 'a'), "exceeds", false);
    auto stale = original;
    stale[bundle.members.at(1).offset] = 'X';
    inspect(stale, "digest differs", false);
    inspect(changed(0, "lines-v1", "lines-v9"), "Unsupported profile", true);
    inspect(changed(0, "mappbundle 1", "mappbundle 2"), "newer than supported", true);
    inspect(changed(3, "left 1", "left 7"), "disagrees", true,
            "Different  ·  1 deletion  ·  1 addition");
    const auto empty = std::get<SerializedBundle>(serialize({"", ""}));
    inspect(QByteArray::fromStdString(empty.bytes), "matches", true, "Agree  ·  0 changes");

    // A lone CR, a paragraph separator and an embedded zero all belong to line one.
    const std::string value("a\r\xE2\x80\xA9\0b\nlast", 12);
    const auto controls = std::get<SerializedBundle>(serialize({value, "last"}));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(file.write(QByteArray::fromStdString(controls.bytes)),
             qsizetype(controls.bytes.size()));
    file.close();
    QPointer<QDialog> reader = bundleReader(file.fileName());
    reader->show();
    reader->activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(reader));
    key(Qt::Key_Down);
    key(Qt::Key_1, Qt::ControlModifier);
    auto* text = reader->findChild<QPlainTextEdit*>("left.txt");
    QVERIFY(text && text->hasFocus());
    QCOMPARE(text->textCursor().selectedText(), "last");
    QVERIFY(text->toPlainText().contains("\\x00"));
    key(Qt::Key_Escape);
    QTRY_VERIFY(!reader);
}
