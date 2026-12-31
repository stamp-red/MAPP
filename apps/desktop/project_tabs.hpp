#pragma once
#include "history.hpp"
#include <QTabBar>
#include <utility>

namespace desktop {
class Workspace;

// Only the active tab owns a displayed source. Everything else is a reference
// to the same project's committed data, including any pinned notebook result.
class ProjectTabs final : public QTabBar {
  public:
    explicit ProjectTabs(Workspace& owner);
    void open(Snapshot latest, const mapp::Revision& key);
    bool save();
    void remember();
    void suspend();
    void replace(Snapshot source, const mapp::Revision& key);
    QString addProblem() const;
    void add(const mapp::ComparisonNote* note = nullptr);
    void closeCurrent();
    void next();
    void reset();

  private:
    struct Tab {
        qint64 revision = 0, note = 0;
        size_t chosen = 0, a = 0, b = 0;
        std::optional<mapp::ResultSelection> selection{};
        bool unavailable = false;
        QString label() const;
        bool matches(const mapp::ComparisonNote&) const;
    };
    Workspace& w;
    QList<Tab> tabs;
    int active = 0;
    qint64 latestRevision = 0;
    bool writable = true;
    std::optional<std::pair<QRect, QList<int>>> pending;
    void showEvent(QShowEvent* event) override;
    void populate();
    void activate(int index, std::optional<Snapshot> source = {});
    void remove(int index);
    void place(QRect bounds, QList<int> sizes);
    bool read(QRect& bounds, QList<int>& sizes);
};
} // namespace desktop
