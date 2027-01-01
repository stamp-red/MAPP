#pragma once
#include "collections.hpp"
#include "mapp/project.hpp"
#include "review_store.hpp"
#include <QWidget>
#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
namespace desktop {
class Preferences;
QString notebookProfileName(mapp::SavedProfile profile);

class ReviewQueue final : public QWidget {
  public:
    using Notes = std::shared_ptr<const std::vector<mapp::ComparisonNote>>;
    ReviewQueue(QWidget* parent, const mapp::Project&, const Preferences&, const QString& heading,
                Notes notes, qint64 latestRevision, ProjectEdits& history);
    QListWidget* list() const {
        return snapshots;
    }

  private:
    Notes notes;
    qint64 latest;
    CollectionStore collections;
    ReviewStore reviews;
    ProjectEdits& edits;
    QComboBox *collection, *state;
    QLineEdit* search;
    QCheckBox* onlyBookmarks;
    QListWidget* snapshots;
    QLabel *count, *message;
    QPushButton* toggle;

    void describe(int row);
    void filter(int preferred = -1);
    void updateToggle();
    void changeState();
};
} // namespace desktop
