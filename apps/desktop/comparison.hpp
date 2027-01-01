#pragma once
#include "history.hpp"
#include "mapp/input.hpp"
#include <QWidget>
#include <functional>
#include <string_view>
#include <utility>

class QLabel;
class QLineEdit;
class QTableView;
class QComboBox;
class QTabBar;
class QPlainTextEdit;
class QPushButton;
namespace desktop {
void trackAccessibleRows(QTableView* table);
class Evidence;
class Comparison final : public QWidget {
    Q_OBJECT
  public:
    using Matcher = std::function<mapp::AlignmentResult(const mapp::Source&, const mapp::Source&)>;
    explicit Comparison(QWidget* parent = nullptr, Matcher matcher = {});
    void clear(QString message = "Assign two occurrences to compare their text.");
    void compare(const Record& a, const Record& b);
    void showBundleLines(std::string_view left, std::string_view right);
    bool flip();
    bool swapSides();
    void zoom(int percent);
    void focusRegion(bool backward);
    const mapp::Occurrence* currentLine(bool a) const;
    std::optional<mapp::ResultSelection> selection() const;
    bool replay(const Record& a, const Record& b, const mapp::ResultSelection& saved);
    bool preview(const Record& a, const Record& b, const mapp::ResultSelection& saved);
    QTableView* table;

  signals:
    void reviewTextRequested();

  private:
    bool loadTexts(const Record& a, const Record& b);
    void updateLinePanes();
    void discardResult();
    void ordered();
    void describeLines();
    void selectProfile(int index);
    QTabBar* profiles;
    QWidget* values;
    QWidget* difference;
    QLineEdit* path;
    QPlainTextEdit *before, *after;
    QLabel *beforeHeading, *afterHeading;
    std::string rawA, rawB;
    Matcher match;
    quint64 generation = 0;
    bool unavailable = false;
    bool complete = false;
    mapp::Tie preferred = mapp::Tie::first;
    // The current Ordered lines row, in original (not transposed) input ordinals.
    std::pair<size_t, size_t> orderedAnchor{};
    QLabel *summary, *certainty, *linksLabel;
    QComboBox* pairing;
    QPushButton* recover;
    void offerProfileChange();
    Evidence* evidence;
};
} // namespace desktop
