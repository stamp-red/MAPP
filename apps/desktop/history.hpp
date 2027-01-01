#pragma once
#include "mapp/history_layout.hpp"
#include "mapp/saved_view.hpp"
#include <QAbstractTableModel>
#include <stop_token>

namespace desktop {
using Snapshot = mapp::har::Snapshot;
using Record = mapp::har::Record;
struct Identity {
    mapp::Revision revision;
    size_t ordinal;
    bool operator==(const Identity&) const = default;
};
struct Condition {
    enum Field { status, duration, textBytes } field = status;
    enum Missing { skip, include, only } missing = skip;
    bool enabled = true, exclude = false;
    std::optional<double> minimum, maximum;
    bool matches(const Record&, bool local) const;
};
struct ConditionGroup {
    bool any = false;
    std::vector<Condition> conditions;
};
struct HistoryRules {
    bool any = false;
    std::vector<ConditionGroup> groups;
    bool matches(const Record&, bool local, const QString& route = {}) const;
};
struct Order {
    QString filter;
    bool reverse = false;
    std::optional<std::vector<mapp::HistorySort>> sort{};
    HistoryRules rules{};
};

class Rows final : public QAbstractTableModel {
  public:
    static constexpr int page = 256;
    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex&, int role = Qt::DisplayRole) const override;
    QVariant headerData(int, Qt::Orientation, int role) const override;
    void fetchMore(const QModelIndex& parent = {}) override;
    bool canFetchMore(const QModelIndex& parent = {}) const override;
    void reset(Snapshot snapshot, mapp::Revision revision);
    void arrange(const Order&);
    bool setSort(std::vector<mapp::HistorySort> keys);
    const std::vector<mapp::HistorySort>& sort() const {
        return sortKeys;
    }
    std::optional<Identity> at(int row) const;
    const Record* lookup(const Identity&) const;
    int position(const Identity&) const;
    std::vector<size_t> timeline() const;
    bool hasSource() const {
        return bool(source);
    }
    const Snapshot& snapshot() const {
        return *source;
    }
    std::shared_ptr<const Snapshot> sharedSnapshot() const {
        return source;
    }
    int total() const {
        return int(selection.ordinals.size());
    }
    const mapp::Revision& revision() const {
        return selection.revision;
    }

  private:
    std::shared_ptr<const Snapshot> source;
    mapp::SavedRows selection{};
    int visible = 0;
    bool inserting = false;
    std::vector<mapp::HistorySort> sortKeys;
    void sortRows(mapp::SavedRows&, const std::vector<mapp::HistorySort>&) const;
};
Snapshot texts(const std::optional<std::string>& a, const std::optional<std::string>& b);
std::optional<Snapshot> loadLarge(const QString& filename, std::stop_token stop = {});
QString availability(const Record&);
std::optional<double> recordedDuration(const Record&, bool local);
double elapsedMs(mapp::har::Instant origin, mapp::har::Instant start);
QString historyColumnName(mapp::HistoryColumn);
QString historySortDescription(const std::vector<mapp::HistorySort>&, bool reverse);
} // namespace desktop
