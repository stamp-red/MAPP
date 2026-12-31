#include "workspace.hpp"
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QStatusBar>
#include <QStyledItemDelegate>
#include <QTableView>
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

struct Point {
    size_t ordinal;
    QString label, start;
    std::optional<double> total;
    std::array<std::optional<double>, mapp::har::phase_names.size()> phases{};

    std::optional<double> duration(int metric) const {
        return metric == 0 ? total : phases.at(size_t(metric - 1));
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
        // Project only display metadata. No history pointers survive a source replacement.
        for (auto ordinal : rows.timeline()) {
            const auto& r = *rows.lookup({rows.revision(), ordinal});
            const auto label = reviewed && mapp::har::valid_label(r.route)
                                   ? QString::fromStdString(r.route)
                                   : QString("(Unlabelled)");
            Point p{ordinal, label, "Missing", recordedDuration(r, local)};
            if (!local && r.timing) {
                if (r.timing->start)
                    p.start = QString::fromStdString(r.timing->start->source);
                for (size_t i = 0; i < p.phases.size(); ++i) {
                    auto value = r.timing->phases_ms[i];
                    if (value && std::isfinite(*value) && *value >= 0)
                        p.phases[i] = value;
                }
            }
            points.push_back(std::move(p));
        }
    }
    int selectMetric(int index, Groups& groups) {
        beginResetModel();
        metric = index;
        std::map<QString, Group> counts;
        Group all;
        for (const auto& p : points) {
            auto value = p.duration(metric);
            counts.try_emplace(p.label, Group{p.label}).first->second.add(value);
            all.add(value);
        }
        maximum = all.longest.value_or(0);
        endResetModel();
        groups.replace(counts);
        return all.timed;
    }
    int rowCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : int(points.size());
    }
    int columnCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : 5;
    }
    QVariant headerData(int i, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole || orientation != Qt::Horizontal)
            return {};
        static const QStringList headers{"No.", "Application label", "Recorded start",
                                         "Duration (ms)", "Relative to longest"};
        return headers.value(i);
    }
    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid())
            return {};
        const auto& p = points.at(size_t(index.row()));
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
        default:
            return {};
        }
    }

  private:
    std::vector<Point> points;
    int metric = 0;
    double maximum = 0;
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
    dialog->resize(910, 630);
    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    auto* heading = new QLabel(QString("Source %1   ·   r%2   ·   All matching History rows")
                                   .arg(QString::fromStdString(rows.revision().project))
                                   .arg(rows.revision().number));
    heading->setTextFormat(Qt::PlainText);
    heading->setWordWrap(true);
    layout->addWidget(heading);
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
    layout->addLayout(controls);
    auto* explanation = new QLabel(
        "Each recorded duration in milliseconds (ms) counts as one sample, including zero. "
        "Missing values are excluded. Rows follow UTC start time, then source number. "
        "Missing starts appear last.");
    explanation->setWordWrap(true);
    layout->addWidget(explanation);
    auto* timeline = new Timeline(rows, dialog);
    auto* groups = new Groups(dialog);
    auto* chart = table(timeline, "durationRows", "Duration timeline in milliseconds");
    chart->setItemDelegateForColumn(4, new DurationBar(chart));
    chart->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(chart, 2);
    auto* byLabel = new QLabel("By approved application label (History source)");
    auto font = byLabel->font();
    font.setBold(true);
    byLabel->setFont(font);
    layout->addWidget(byLabel);
    auto* summary = table(groups, "durationGroups", "Sample counts by approved application label");
    summary->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    layout->addWidget(summary, 1);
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
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    layout->addWidget(buttons);
    connect(&rows, &QAbstractItemModel::modelAboutToBeReset, dialog, &QDialog::reject);
    connect(dialog, &QDialog::finished, this, [this] {
        activateWindow();
        history->setFocus();
    });
    dialog->open();
    dialog->activateWindow();
    chart->setFocus();
}
} // namespace desktop
