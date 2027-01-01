#include "workspace.hpp"
#include <QApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
#include <QTabBar>
#include <QTableView>
#include <QTemporaryDir>
#include <QtTest>
#include <iostream>

namespace {
using namespace desktop;
bool expose(Workspace& window) {
    window.show();
    window.activateWindow();
    return QTest::qWaitForWindowExposed(&window) && QTest::qWaitForWindowActive(&window);
}

QString exercise(const QTemporaryDir& root) {
    const auto settings = root.filePath("preferences.json");
    const auto path = root.filePath("example.db");
    mapp::Revision saved;
    {
        Preferences prefs(settings);
        Workspace window(prefs);
        if (!expose(window))
            return "expose";
        auto* table = window.findChild<QTableView*>("history");
        auto* tabs = window.findChild<QTabBar*>("profiles");
        auto* summary = window.findChild<QLabel*>("summary");
        auto* text = window.findChild<QPlainTextEdit*>("sourcePreview");
        if (!table || !tabs || !summary || !text)
            return "workspace";
        auto& rows = *static_cast<Rows*>(table->model());
        table->setFocus();
        QTest::keyClick(table, Qt::Key_D, Qt::ControlModifier);
        if (rows.rowCount() != 2 || text->toPlainText() != "standard\nstandard\nexpress\n")
            return "delivery";
        {
            mapp::Project file(QFile(path).filesystemFileName());
            auto revision = file.save(rows.snapshot());
            if (!revision)
                return "commit";
            saved = *revision;
        }
        if (!window.openProject(path) || rows.revision() != saved)
            return "open";
        table->setFocus();
        QTest::keyClick(table, Qt::Key_A, Qt::AltModifier);
        QTest::keyClick(table, Qt::Key_Down);
        if (table->currentIndex().row() != 1 || text->toPlainText() != "standard\nexpress\n")
            return "selection";
        QTest::keyClick(table, Qt::Key_B, Qt::AltModifier);
        QTest::keyClick(table, Qt::Key_Return, Qt::ControlModifier);
        if (summary->text() != "Different  ·  1 deletion")
            return "ordered-lines";
        tabs->setFocus();
        QTest::keyClick(tabs, Qt::Key_Right);
        QTest::keyClick(tabs, Qt::Key_Right);
        if (tabs->currentIndex() != 2 || summary->text() != "Agree  ·  2 distinct values")
            return "distinct-values";
        window.closeProject();
        window.close();
    }

    Preferences reopened(settings);
    Workspace restored(reopened);
    if (!expose(restored) || !restored.openProject(path))
        return "reopen";
    auto* table = restored.findChild<QTableView*>("history");
    auto* summary = restored.findChild<QLabel*>("summary");
    if (!table || !summary || table->model()->rowCount() != 2 ||
        static_cast<Rows*>(table->model())->revision() != saved ||
        table->currentIndex().row() != 1 || summary->text() != "Agree  ·  2 distinct values")
        return "restore";
    return {};
}
} // namespace

int runInstalledSmoke() {
    QTemporaryDir root;
    QString failure;
    try {
        failure = root.isValid() ? exercise(root) : "temporary-directory";
    } catch (const mapp::ProjectError&) {
        failure = "project";
    }
    const QJsonObject report{{"os", QSysInfo::prettyProductName()},
                             {"target", QSysInfo::buildCpuArchitecture()},
                             {"platform", QGuiApplication::platformName()},
                             {"qt", qVersion()},
                             {"compiler", MAPP_SMOKE_COMPILER},
                             {"cmake", MAPP_SMOKE_CMAKE},
                             {"passed", failure.isEmpty()},
                             {"failedStage", failure}};
    std::cout << QJsonDocument(report).toJson(QJsonDocument::Compact).constData() << std::endl;
    return failure.isEmpty() ? 0 : 1;
}
