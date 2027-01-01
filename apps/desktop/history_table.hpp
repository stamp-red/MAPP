#pragma once

#include "history.hpp"
#include "preferences.hpp"
#include <QTableView>
#include <QWidget>
#include <functional>

class QLabel;
namespace desktop {
class HistoryTable;
class HistoryPane final : public QWidget {
  public:
    explicit HistoryPane(Rows& rows);
    QTableView* mainView() const;
    QList<int> visibleColumns() const;
    void reviewCopyKeys(QAction* action);
    QModelIndex indexForRow(int row) const;
    void target(int rows);
    void applyLayout(const mapp::HistoryLayout& layout);
    void showSort(const std::vector<mapp::HistorySort>& keys, bool reverse);

  protected:
    void resizeEvent(QResizeEvent* event) override;

  private:
    Rows& rows;
    HistoryTable* main;
    QTableView* pinned;
    QLabel* sortSummary;
    std::optional<mapp::HistoryLayout> current;
    bool hasPinned = false, scrolling = false;
    void alignPinned();
};

// Edits an isolated MAP-121 draft and applies it once, to the chosen scope.
void customizeHistory(QWidget* owner, Preferences&, const std::string& project,
                      const std::function<bool()>& stillCurrent);
} // namespace desktop
