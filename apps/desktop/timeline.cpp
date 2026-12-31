#include "workspace.hpp"
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QSortFilterProxyModel>
#include <QStatusBar>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableView>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <cmath>
#include <map>

namespace desktop {
namespace {
QString milliseconds(std::optional<double> value) {
    return value ? QString::number(*value, 'g', QLocale::FloatingPointShortest) : "Missing";
}

QString phaseValue(std::optional<double> value) {
    return value ? milliseconds(value) : "Unknown";
}

constexpr size_t ssl = size_t(mapp::har::Phase::ssl);
constexpr int axisColumn = 8;

double elapsedMs(mapp::har::Instant origin, mapp::har::Instant start) {
    // Subtract before converting to double. Borrow across a second boundary
    // so even two starts a nanosecond apart remain distinct.
    auto seconds = start.unix_seconds - origin.unix_seconds;
    auto nanos = std::int64_t(start.nanoseconds) - origin.nanoseconds;
    if (nanos < 0) {
        --seconds;
        nanos += 1'000'000'000;
    }
    return double(seconds) * 1000 + double(nanos) / 1'000'000;
}

QString phaseName(size_t i) {
    const auto name = mapp::har::phase_names.at(i);
    return QString::fromLatin1(name.data(), qsizetype(name.size()));
}

struct Point {
    size_t ordinal;
    QString label, start;
    std::optional<double> total;
    std::array<std::optional<double>, mapp::har::phase_names.size()> phases{};
    std::optional<double> offset{}, sum{};

    std::optional<double> duration(int metric) const {
        return metric == 0 ? total : phases.at(size_t(metric - 1));
    }

    // Only the contiguous known prefix has positions. SSL is nested in
    // connect, with no separately recorded start.
    std::optional<double> boundary(size_t index) const {
        if (!offset)
            return {};
        double position = *offset;
        for (size_t i = 0; i < index; ++i) {
            if (i == ssl)
                continue;
            if (!phases[i])
                return {};
            position += *phases[i];
            if (!std::isfinite(position))
                return {};
        }
        return position;
    }
};

struct Group {
    QString label;
    int rows = 0, timed = 0;
    std::optional<double> shortest{}, longest{};

    void add(std::optional<double> ms) {
        ++rows;
        if (!ms)
            return;
        ++timed;
        shortest = std::min(shortest.value_or(*ms), *ms);
        longest = std::max(longest.value_or(*ms), *ms);
    }
};

class Groups final : public QAbstractTableModel {
  public:
    using QAbstractTableModel::QAbstractTableModel;
    void replace(const std::map<QString, Group>& counts) {
        beginResetModel();
        groups.clear();
        for (const auto& entry : counts)
            groups.push_back(entry.second);
        endResetModel();
    }
    int rowCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : int(groups.size());
    }
    int columnCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : 6;
    }
    QVariant headerData(int i, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole || orientation != Qt::Horizontal)
            return {};
        static const QStringList headers{"Application label", "Rows",     "Timed samples",
                                         "Missing",           "Min (ms)", "Max (ms)"};
        return headers.value(i);
    }
    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid() ||
            (role != Qt::DisplayRole && role != Qt::AccessibleTextRole && role != Qt::ToolTipRole))
            return {};
        const auto& g = groups.at(size_t(index.row()));
        switch (index.column()) {
        case 0:
            return g.label;
        case 1:
            return QString::number(g.rows);
        case 2:
            return QString::number(g.timed);
        case 3:
            return QString::number(g.rows - g.timed);
        case 4:
            return milliseconds(g.shortest);
        case 5:
            return milliseconds(g.longest);
        default:
            return {};
        }
    }

  private:
    std::vector<Group> groups;
};

class Timeline final : public QAbstractTableModel {
  public:
    Timeline(const Rows& rows, QObject* parent) : QAbstractTableModel(parent) {
        const auto& policy = rows.snapshot().policy;
        const bool local = policy == "desktop-pair-v1";
        const bool reviewed = policy == "review-v1" || policy == "review-details-v1";
        points.reserve(size_t(rows.total()));
        std::optional<mapp::har::Instant> origin;
        // Project only display metadata. No history pointers survive a source replacement.
        for (auto ordinal : rows.timeline()) {
            const auto& r = *rows.lookup({rows.revision(), ordinal});
            const auto label = reviewed && mapp::har::valid_label(r.route)
                                   ? QString::fromStdString(r.route)
                                   : QString("(Unlabelled)");
            Point p{ordinal, label, "Missing", recordedDuration(r, local)};
            if (!local && r.timing) {
                if (r.timing->start) {
                    p.start = QString::fromStdString(r.timing->start->source);
                    if (!origin)
                        origin = r.timing->start->utc;
                    p.offset = elapsedMs(*origin, r.timing->start->utc);
                }
                p.sum = r.timing->phase_total_ms();
                for (size_t i = 0; i < p.phases.size(); ++i) {
                    auto value = r.timing->phases_ms[i];
                    if (value && std::isfinite(*value) && *value >= 0)
                        p.phases[i] = value;
                }
            }
            if (p.offset) {
                span = std::max(span, *p.offset + p.total.value_or(0));
                for (size_t i = 1; i <= p.phases.size(); ++i) {
                    if (auto end = p.boundary(i))
                        span = std::max(span, *end);
                    else
                        break;
                }
            }
            points.push_back(std::move(p));
        }
    }
    const Point& point(int row) const {
        return points.at(size_t(row));
    }
    double spanMs() const {
        return span;
    }
    int selectMetric(int index, Groups& groups) {
        metric = index;
        std::map<QString, Group> counts;
        Group all;
        for (const auto& p : points) {
            auto value = p.duration(metric);
            counts.try_emplace(p.label, Group{p.label}).first->second.add(value);
            all.add(value);
        }
        maximum = all.longest.value_or(0);
        if (rowCount())
            emit dataChanged(this->index(0, 3), this->index(rowCount() - 1, 4));
        groups.replace(counts);
        return all.timed;
    }
    int rowCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : int(points.size());
    }
    int columnCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : axisColumn + 1;
    }
    QVariant headerData(int i, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole || orientation != Qt::Horizontal)
            return {};
        if (i == axisColumn)
            return points.empty() || !points.front().offset
                       ? QString("No recorded starts")
                       : QString("Shared axis   ·   0 to %1 ms").arg(milliseconds(span));
        static const QStringList headers{"No.",           "Application label",   "Recorded start",
                                         "Duration (ms)", "Relative to longest", "Start (ms)",
                                         "Recorded (ms)", "Phase sum (ms)"};
        return headers.value(i);
    }
    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid())
            return {};
        const auto& p = points.at(size_t(index.row()));
        if (role == Qt::UserRole && index.column() == 0)
            return qulonglong(p.ordinal);
        auto value = p.duration(metric);
        if (role == Qt::UserRole && index.column() == 4 && value && maximum > 0)
            return *value / maximum;
        if (role != Qt::DisplayRole && role != Qt::AccessibleTextRole && role != Qt::ToolTipRole)
            return {};
        switch (index.column()) {
        case 0:
            return QString::number(p.ordinal);
        case 1:
            return p.label;
        case 2:
            return p.start;
        case 3:
            return milliseconds(value);
        case 4:
            if (role != Qt::DisplayRole)
                return milliseconds(value);
            return {};
        case 5:
            return phaseValue(p.offset);
        case 6:
            return phaseValue(p.total);
        case 7:
            return phaseValue(p.sum);
        case axisColumn:
            if (!p.offset)
                return "Start unknown";
            if (role != Qt::DisplayRole) {
                QStringList items;
                for (size_t i = 0; i < p.phases.size(); ++i)
                    items << phaseName(i) + " " + phaseValue(p.phases[i]);
                return items.join(", ");
            }
            return {};
        default:
            return {};
        }
    }

  private:
    std::vector<Point> points;
    int metric = 0;
    double maximum = 0;
    double span = 0;
};

class PhaseBar final : public QStyledItemDelegate {
  public:
    PhaseBar(const Timeline& source, const QSortFilterProxyModel& order, QObject* parent)
        : QStyledItemDelegate(parent), timeline(source), sorted(order) {}

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        QStyledItemDelegate::paint(painter, option, index);
        const auto& p = timeline.point(sorted.mapToSource(index).row());
        const auto axis = option.rect.adjusted(6, 4, -6, -4);
        if (!p.offset || axis.width() < 2)
            return;
        const auto x = [&](double ms) {
            const auto ratio = timeline.spanMs() > 0 ? ms / timeline.spanMs() : 0;
            return axis.left() + qRound((axis.width() - 1) * ratio);
        };
        const bool selected = option.state & QStyle::State_Selected;
        const auto ink =
            option.palette.color(selected ? QPalette::HighlightedText : QPalette::Text);
        const auto paper = option.palette.color(selected ? QPalette::Highlight : QPalette::Base);
        painter->save();
        painter->setClipRect(axis);
        painter->setPen(ink);
        painter->setOpacity(0.25);
        for (int tick = 0; tick <= 4; ++tick) {
            const int pos = axis.left() + qRound((axis.width() - 1) * tick / 4.);
            painter->drawLine(pos, axis.top(), pos, axis.bottom());
        }
        painter->setOpacity(1);
        if (p.total) {
            const int from = x(*p.offset);
            painter->fillRect(from, axis.top(), qMax(1, x(*p.offset + *p.total) - from), 3, ink);
        }
        for (size_t i = 0; i < p.phases.size(); ++i) {
            if (i == ssl)
                continue;
            const auto end = p.boundary(i + 1);
            if (!end)
                break;
            const int from = x(*p.boundary(i));
            const int width = x(*end) - from;
            if (width <= 0)
                continue;
            QRect band(from, axis.top() + 6, width, axis.height() - 6);
            const bool solid = (i < ssl ? i : i - 1) % 2 == 0;
            painter->fillRect(band, solid ? ink : paper);
            painter->setPen(ink);
            painter->drawRect(band.adjusted(0, 0, -1, -1));
            const auto label = phaseName(i);
            if (option.fontMetrics.horizontalAdvance(label) + 6 <= width) {
                painter->setPen(solid ? paper : ink);
                painter->drawText(band, Qt::AlignCenter, label);
            }
        }
        painter->restore();
    }

  private:
    const Timeline& timeline;
    const QSortFilterProxyModel& sorted;
};

class DurationBar final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        QStyledItemDelegate::paint(painter, option, index);
        const double ratio = index.data(Qt::UserRole).toDouble();
        if (ratio <= 0)
            return;
        auto rect = option.rect.adjusted(6, 6, -6, -6);
        rect.setWidth(std::max(1, qRound(rect.width() * ratio)));
        const auto role =
            option.state & QStyle::State_Selected ? QPalette::HighlightedText : QPalette::Text;
        auto ink = option.palette.color(role);
        if (role == QPalette::Text && option.palette.base().color() == QColor("#141619"))
            ink = QColor("#9cd2ff");
        painter->fillRect(rect, ink);
    }
};

QTableView* table(QAbstractItemModel* model, QString name, QString description) {
    auto* view = new QTableView;
    view->setObjectName(name);
    view->setAccessibleName(description);
    view->setModel(model);
    view->verticalHeader()->hide();
    view->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    view->horizontalHeader()->setMinimumSectionSize(65);
    view->horizontalHeader()->setResizeContentsPrecision(128);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    view->setSelectionMode(QAbstractItemView::SingleSelection);
    view->setTabKeyNavigation(false);
    view->setAlternatingRowColors(true);
    view->setShowGrid(false);
    return view;
}

void addPhaseView(QTabWidget* tabs, Timeline* timeline, QTableView* durations) {
    auto* panel = new QWidget;
    auto* layout = new QVBoxLayout(panel);
    auto* order = new QComboBox;
    order->setObjectName("phaseOrder");
    order->setAccessibleName("Exchange order");
    order->addItems({"UTC start order", "Source number order"});
    auto* controls = new QHBoxLayout;
    controls->addWidget(order);
    controls->addSpacing(8);
    auto* key =
        new QLabel("Zero is the earliest approved start. The thin line is the recorded total. "
                   "Bands show successive phases until a duration is unknown. "
                   "SSL is included in connect. All values are in milliseconds.");
    key->setWordWrap(true);
    controls->addWidget(key, 1);
    layout->addLayout(controls);

    auto* sorted = new QSortFilterProxyModel(panel);
    sorted->setSourceModel(timeline);
    sorted->setSortRole(Qt::UserRole);
    auto* chart = table(sorted, "phaseRows", "Exchange starts and phases on a common axis");
    for (int i : {2, 3, 4})
        chart->hideColumn(i);
    chart->verticalHeader()->setDefaultSectionSize(qMax(38, chart->fontMetrics().height() + 18));
    chart->setItemDelegateForColumn(axisColumn, new PhaseBar(*timeline, *sorted, chart));
    chart->resizeColumnsToContents();
    chart->setColumnWidth(1, 132);
    for (int i : {5, 6, 7})
        chart->setColumnWidth(i, chart->columnWidth(i) + 12);
    chart->setColumnWidth(axisColumn, 300);
    chart->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(chart, 4);
    auto* title = new QLabel;
    title->setObjectName("phaseRecord");
    title->setTextFormat(Qt::PlainText);
    title->setWordWrap(true);
    layout->addWidget(title);
    auto* details = new QTableWidget(int(mapp::har::phase_names.size()) + 2, 4);
    details->setObjectName("phaseDetails");
    details->setAccessibleName("Selected exchange phase breakdown in milliseconds");
    details->setHorizontalHeaderLabels({"Measurement", "Start (ms)", "Duration (ms)", "Meaning"});
    details->verticalHeader()->hide();
    details->setSelectionBehavior(QAbstractItemView::SelectRows);
    details->setSelectionMode(QAbstractItemView::SingleSelection);
    details->setTabKeyNavigation(false);
    details->setEditTriggers(QAbstractItemView::NoEditTriggers);
    details->setAlternatingRowColors(true);
    details->setShowGrid(false);
    details->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    details->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    for (int c = 0; c < 3; ++c)
        details->setColumnWidth(c, 150);
    for (int r = 0; r < details->rowCount(); ++r)
        for (int c = 0; c < details->columnCount(); ++c)
            details->setItem(r, c, new QTableWidgetItem);
    layout->addWidget(details, 5);
    auto describe = [=](const QModelIndex& current) {
        if (!current.isValid())
            return;
        const auto& p = timeline->point(sorted->mapToSource(current).row());
        title->setText(QString("Exchange #%1   ·   %2   ·   Recorded start   %3")
                           .arg(p.ordinal)
                           .arg(p.label, p.start));
        auto row = [&](int r, QString name, std::optional<double> start, std::optional<double> ms,
                       QString meaning) {
            details->item(r, 0)->setText(name);
            details->item(r, 1)->setText(phaseValue(start));
            details->item(r, 2)->setText(phaseValue(ms));
            details->item(r, 3)->setText(meaning);
        };
        row(0, "Recorded total", p.offset, p.total, "Saved separately from the phases");
        for (size_t i = 0; i < p.phases.size(); ++i) {
            const auto start = i == ssl ? std::nullopt : p.boundary(i);
            row(int(i) + 1, phaseName(i), start, p.phases[i],
                i == ssl            ? "Within connect, no separate start or added time"
                : !p.offset         ? "Exchange start unknown"
                : !start            ? "Earlier phase unknown or outside the display range"
                : !p.phases[i]      ? "Duration unknown"
                : *p.phases[i] == 0 ? "Measured zero"
                                    : "Included in the phase sum");
        }
        row(details->rowCount() - 1, "Phase sum", p.offset, p.sum,
            p.sum ? "Six phases, counting connect once" : "Requires all six additive phases");
        for (int c = 1; c < 3; ++c) {
            details->resizeColumnToContents(c);
            details->setColumnWidth(c, qMax(150, details->columnWidth(c) + 12));
        }
        details->setCurrentCell(0, 0);
    };
    QObject::connect(chart->selectionModel(), &QItemSelectionModel::currentRowChanged, panel,
                     describe);
    QObject::connect(order, &QComboBox::currentIndexChanged, panel, [=](int index) {
        sorted->sort(index == 0 ? -1 : 0);
        chart->scrollTo(chart->currentIndex());
    });
    tabs->addTab(panel, "Shared time axis");
    QObject::connect(tabs, &QTabWidget::currentChanged, panel, [=](int tab) {
        if (tab == 1) {
            const auto source = durations->currentIndex().siblingAtColumn(0);
            chart->setCurrentIndex(sorted->mapFromSource(source));
            chart->setFocus();
        } else {
            const auto current = sorted->mapToSource(chart->currentIndex());
            durations->setCurrentIndex(current.siblingAtColumn(0));
            durations->setFocus();
        }
    });
}
} // namespace

void Workspace::showTimeline() {
    if (!rows.total()) {
        statusBar()->showMessage("No matching rows. Clear the History filter or open a source.");
        return;
    }
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("durationTimeline");
    dialog->setWindowTitle("Duration timeline");
    dialog->resize(1000, 720);
    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    auto* heading = new QLabel(QString("Source %1   ·   r%2   ·   All matching History rows")
                                   .arg(QString::fromStdString(rows.revision().project))
                                   .arg(rows.revision().number));
    heading->setTextFormat(Qt::PlainText);
    heading->setWordWrap(true);
    layout->addWidget(heading);
    auto* tabs = new QTabWidget;
    tabs->setObjectName("timelineViews");
    layout->addWidget(tabs, 1);
    auto* durations = new QWidget;
    tabs->addTab(durations, "Durations");
    auto* overview = new QVBoxLayout(durations);
    auto* controls = new QHBoxLayout;
    auto* metric = new QComboBox;
    metric->setObjectName("durationMetric");
    metric->setAccessibleName("Duration to measure");
    metric->addItem("Recorded total");
    for (auto name : mapp::har::phase_names)
        metric->addItem("Phase · " + QString::fromLatin1(name.data(), qsizetype(name.size())));
    controls->addWidget(metric);
    auto* counts = new QLabel;
    counts->setObjectName("durationCounts");
    controls->addSpacing(8);
    controls->addWidget(counts, 1);
    overview->addLayout(controls);
    auto* explanation = new QLabel(
        "Each recorded duration in milliseconds (ms) counts as one sample, including zero. "
        "Missing values are excluded. Rows follow UTC start time, then source number. "
        "Missing starts appear last.");
    explanation->setWordWrap(true);
    overview->addWidget(explanation);
    auto* timeline = new Timeline(rows, dialog);
    auto* groups = new Groups(dialog);
    auto* chart = table(timeline, "durationRows", "Duration timeline in milliseconds");
    for (int i = 5; i <= axisColumn; ++i)
        chart->hideColumn(i);
    chart->setItemDelegateForColumn(4, new DurationBar(chart));
    chart->horizontalHeader()->setStretchLastSection(true);
    overview->addWidget(chart, 2);
    auto* byLabel = new QLabel("By approved application label (History source)");
    auto font = byLabel->font();
    font.setBold(true);
    byLabel->setFont(font);
    overview->addWidget(byLabel);
    auto* summary = table(groups, "durationGroups", "Sample counts by approved application label");
    summary->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    overview->addWidget(summary, 1);
    auto update = [=](int index) {
        auto n = timeline->selectMetric(index, *groups);
        counts->setText(QString("Rows  %1     ·     Timed samples  %2     ·     Missing  %3")
                            .arg(timeline->rowCount())
                            .arg(n)
                            .arg(timeline->rowCount() - n));
        for (auto* view : {chart, summary}) {
            view->resizeColumnsToContents();
            view->setCurrentIndex(view->model()->index(0, 0));
        }
    };
    connect(metric, &QComboBox::currentIndexChanged, dialog, update);
    update(0);
    addPhaseView(tabs, timeline, chart);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    layout->addWidget(buttons);
    connect(&rows, &QAbstractItemModel::modelAboutToBeReset, dialog, &QDialog::reject);
    restoreFocusOnClose(dialog);
    dialog->open();
    dialog->activateWindow();
    chart->setFocus();
}
} // namespace desktop
