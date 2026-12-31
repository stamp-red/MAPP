#pragma once
#include "history.hpp"
#include "mapp/input.hpp"
#include <QWidget>

class QLabel;
class QTableView;
class QComboBox;
class QTabBar;
class QPlainTextEdit;
namespace desktop {
class Evidence;
class Comparison final : public QWidget {
  public:
    explicit Comparison(QWidget* parent = nullptr);
    void clear(QString message = "Assign two occurrences to compare their text.");
    void compare(const Record& a, const Record& b);
    bool flip();
    QTableView* table;

  private:
    void ordered(const Record& a, const Record& b);
    void selectProfile(int index);
    QTabBar* profiles;
    QWidget* values;
    QPlainTextEdit *before, *after;
    std::string rawA, rawB;
    QString lineSummary, lineNote;
    QLabel *summary, *certainty;
    QComboBox* pairing;
    Evidence* evidence;
};
} // namespace desktop
