#pragma once

#include "mapp/project.hpp"
#include <QStringMatcher>
#include <QWidget>

class QLabel;
class QDialog;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;

namespace desktop {
class Workspace;
class SearchResults final : public QWidget {
  public:
    SearchResults(const mapp::Project* project, std::shared_ptr<const mapp::har::Snapshot> source,
                  qint64 revision);
    void append(qint64 revision, size_t ordinal, qint64 note, quint64 count,
                const QStringMatcher& query);
    void clear();
    void reviewSelectionOn(Workspace* owner, QDialog* dialog);

  private:
    struct Hit {
        qint64 revision;
        size_t ordinal;
        qint64 note;
        quint64 count;
        quint64 occurrence = 0;
    };
    const mapp::Project* project;
    std::shared_ptr<const mapp::har::Snapshot> source;
    qint64 revision;
    std::vector<Hit> hits;
    QStringMatcher matcher;
    QStringList fields;
    QTreeWidget* list;
    QPlainTextEdit* preview;
    QPushButton* toggle;
    QLabel* location;
    QPoint savedScroll;
    int savedIndex = -1;

    void load(const Hit& hit);
    void open();
    void step(bool forward);
    void back();
};
} // namespace desktop
