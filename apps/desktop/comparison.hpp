#pragma once
#include "history.hpp"
#include "mapp/input.hpp"
#include <QWidget>

class QLabel;
class QTableView;
class QComboBox;
namespace desktop {
class Evidence;
class Comparison final : public QWidget {
  public:
    explicit Comparison(QWidget* parent = nullptr);
    void clear(QString message = "Assign two occurrences to compare their text.");
    void compare(const Record& a, const Record& b);
    void flip();
    QTableView* table;

  private:
    QLabel *summary, *certainty;
    QComboBox* pairing;
    Evidence* evidence;
};
} // namespace desktop
