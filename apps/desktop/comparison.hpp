#pragma once
#include "history.hpp"
#include "mapp/input.hpp"
#include <QWidget>
#include <functional>

class QLabel;
class QLineEdit;
class QTableView;
class QComboBox;
class QTabBar;
class QPlainTextEdit;
namespace desktop {
class Evidence;
class Comparison final : public QWidget {
  public:
    using Matcher = std::function<mapp::AlignmentResult(const mapp::Source&, const mapp::Source&)>;
    explicit Comparison(QWidget* parent = nullptr, Matcher matcher = {});
    void clear(QString message = "Assign two occurrences to compare their text.");
    void compare(const Record& a, const Record& b);
    bool flip();
    QTableView* table;

  private:
    void discardResult();
    void ordered();
    void selectProfile(int index);
    QTabBar* profiles;
    QWidget* values;
    QWidget* difference;
    QLineEdit* path;
    QPlainTextEdit *before, *after;
    std::string rawA, rawB;
    Matcher match;
    quint64 generation = 0;
    mapp::Tie preferred = mapp::Tie::first;
    QLabel *summary, *certainty;
    QComboBox* pairing;
    Evidence* evidence;
};
} // namespace desktop
