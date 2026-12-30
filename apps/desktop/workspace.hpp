#pragma once
#include "comparison.hpp"
#include <QMainWindow>
#include <QMap>

class QLineEdit;
class QSplitter;
class QPlainTextEdit;
namespace desktop {
class Workspace final : public QMainWindow {
  public:
    Workspace();
    void showSource(Snapshot data, mapp::Revision revision, QString name);
    void openPair(const QString& a, const QString& b);
    void openLarge(QString path);

  protected:
    void resizeEvent(QResizeEvent*) override;

  private:
    struct Bookmark {
        Order order;
        Identity choice;
    };
    QMap<QString, Bookmark> views;
    Rows rows;
    std::optional<Identity> chosen, slotA, slotB;
    quint64 generation = 0;
    QTableView* history;
    QSplitter* split;
    QLabel *title, *slotInfo, *details;
    QPlainTextEdit* preview;
    QLineEdit* filter;
    Comparison* diff;
    QAction* reverse;
    QList<QAction*> commands;
    void paletteDialog();
    void refresh();
    void reorder();
    void assign(bool a);
    void saveView();
    void recall();
    void delivery();
    void compare();
};
void applyTheme();
} // namespace desktop
