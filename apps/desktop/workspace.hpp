#pragma once
#include "commands.hpp"
#include "comparison.hpp"
#include "preferences.hpp"
#include "project_store.hpp"
#include <QMainWindow>
#include <QMap>
#include <functional>
#include <optional>
#include <stop_token>

class QLineEdit;
class QSplitter;
class QStackedWidget;
class QToolButton;
class QTabWidget;
class QPlainTextEdit;
class QPushButton;
namespace desktop {
class HistoryPane;
class ProjectTabs;
class ProxyPage;
using LargeLoader = std::function<std::optional<Snapshot>(const QString&, std::stop_token)>;
class Workspace final : public QMainWindow {
    Q_OBJECT
  public:
    explicit Workspace(Preferences& preferences = Preferences::local(), LargeLoader loader = {});
    ~Workspace() override;
    void showWelcome();
    void showSource(Snapshot data, mapp::Revision revision, QString name,
                    bool preserveWorkspaceTab = false);
    void openPair(const QString& a, const QString& b);
    void openLarge(QString path);
    bool createProject(const QString& path);
    bool openProject(const QString& path);
    void recoverProject();
    void closeProject();

  signals:
    void sourceChanging();

  protected:
    void closeEvent(QCloseEvent*) override;
    void changeEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent*) override;

  private:
    struct Bookmark {
        Order order;
        Identity choice;
    };
    QMap<QString, Bookmark> views;
    Rows rows;
    std::optional<std::vector<mapp::HistorySort>> recalledSort;
    const std::vector<mapp::HistorySort>& currentHistorySort() const;
    Preferences& preferences;
    LargeLoader largeLoader;
    std::stop_source largeStop;
    bool largeInFlight = false;
    enum class ImportFailure { none, textLimit, retention, largeStart, largeRead };
    ImportFailure importFailure = ImportFailure::none;
    void reviewDiagnostics();
    void reviewExport();
    void showReceipts();
    QLabel* visible;
    void settingsDialog();
    void showPreferences();
    void styleWorkbench();
    QWidget* workbench = nullptr;
    QList<QToolButton*> sectionButtons;
    void updateAppearance();
    void showWorkbench();
    void compareInitialPair();
    QStackedWidget* pages;
    QWidget* welcome = nullptr;
    void readingView();
    void zoom(int percent);
    int magnification = 100;
    bool nativeContrast = false;
    std::string projectId() const;
    std::optional<Identity> chosen, slotA, slotB;
    std::unique_ptr<mapp::Project> project;
    std::filesystem::path projectPath;
    ProjectEdits edits;
    static QPushButton* storageGuideButton(QDialog* parent);
    void showStorage();
    void deleteProject();
    void backupDialog(bool restoring);
    std::optional<int> importLimit() const;
    bool draft = false;
    void commitPair();
    void chooseProject(bool create);
    void restore(Snapshot snapshot, const mapp::Revision& revision);
    QString context() const;
    quint64 generation = 0;
    void cancelLarge();
    QTableView* history;
    HistoryPane* historyPane;
    QSplitter* split;
    QTabWidget* mainTabs;
    friend class ProjectTabs;
    friend class ProxyPage;
    ProjectTabs* projectTabs;
    ProxyPage* proxyPage = nullptr;
    QLabel *title, *slotInfo, *details;
    QPlainTextEdit* preview;
    QLineEdit* filter;
    HistoryRules rules;
    QPushButton* filterConditions;
    void editConditions();
    void searchText();
    void copyHistory();
    void copyNote(QDialog* notebook, const mapp::ComparisonNote& note);
    void clearFilters();
    QLabel* emptyHistory;
    QPushButton* recoverHistory;
    void reviewExclusions();
    void reviewUnavailableText();
    Comparison* diff;
    QAction* reverse;
    CommandRegistry commands;
    void paletteDialog();
    void restoreFocusOnClose(QDialog* dialog);
    void refresh();
    QString describe(const std::optional<Identity>& id) const;
    void refreshPins();
    void inspectFields();
    void inspectDocument();
    void inspectText();
    void inspectFieldAt(Identity id, int initialRow, QWidget* origin);
    void compareFields();
    void pairCases();
    void showTimeline();
    void showEvents();
    void saveNote();
    void notebook();
    void showCollections();
    void swapSides();
    void jump(bool a);
    void reorder();
    void assign(bool a);
    void saveView();
    void recall();
    void delivery();
    void compare();
    void compareBytes();
};
void applyTheme();
} // namespace desktop
