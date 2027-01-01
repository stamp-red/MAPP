#pragma once
#include "history.hpp"
#include "mapp/project.hpp"
#include <QMap>
#include <QWidget>
#include <functional>

class QComboBox;
class QLabel;
namespace desktop {
class ProjectEdits;
struct SearchFilter {
    QString route;
    HistoryRules rules;
    QString summary() const;
};

struct SavedSearch {
    enum Target { selection, snapshot, project } target = project;
    QString term;
    bool matchCase = false;
    std::optional<SearchFilter> filter;
    mapp::TextSources sources;
    std::size_t ordinal = 0;
    QString scopeLabel() const;
};

class SavedSearchBar final : public QWidget {
  public:
    SavedSearchBar(const QString& path, const mapp::Project& db, ProjectEdits& history);
    std::function<std::optional<SavedSearch>()> capture;
    std::function<void(const SavedSearch*)> select;
    const SavedSearch* current() const;

  private:
    using Entries = QMap<QString, SavedSearch>;
    QString path, owner;
    ProjectEdits& edits;
    QByteArray original;
    Entries entries;
    QComboBox* names;
    QLabel* message;
    bool load();
    void nameSearch(const SavedSearch&, bool rename, const QString& action);
    void confirmDelete();
    void commit(Entries next, const QString& name, const QString& action);
};
} // namespace desktop
