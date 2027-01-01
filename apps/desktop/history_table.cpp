#include "history_table.hpp"
#include "chrome.hpp"
#include "clipboard.hpp"
#include "focus_delegate.hpp"
#include <QAction>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace desktop {
using namespace mapp;

class HistoryDelegate final : public FocusDelegate {
    QTableView* view;

  public:
    explicit HistoryDelegate(QTableView* table) : FocusDelegate(table), view(table) {}
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        FocusDelegate::paint(painter, option, index);
        const QRect cell = option.rect;
        auto rule = option.palette.mid().color();
        rule.setAlpha(100);
        painter->fillRect(cell.left(), cell.bottom(), cell.width(), 1, rule);
        if ((option.state & QStyle::State_Selected) && index.column() == view->columnAt(0))
            painter->fillRect(0, cell.top(), 3, cell.height(), option.palette.highlightedText());
    }
};

// Preserve the original history viewport density. Both panes use identical
// row height and header geometry so they scroll to the same observation.
class HistoryTable final : public QTableView {
  public:
    explicit HistoryTable(QTableView* frozen) : companion(frozen) {}
    void target(int count) {
        rows = count;
        auto limit = rows * qMax(36, fontMetrics().height() + 6) + horizontalHeader()->height() +
                     2 * frameWidth();
        setMaximumHeight(limit);
        if (companion)
            companion->setMaximumHeight(limit);
        fit();
    }

  protected:
    void resizeEvent(QResizeEvent* event) override {
        QTableView::resizeEvent(event);
        fit();
    }

  private:
    QPointer<QTableView> companion;
    int rows = 50;
    void fit() {
        auto* header = verticalHeader();
        int height = qMax(fontMetrics().height() + 6, viewport()->height() / rows);
        height = qMax(header->minimumSectionSize(), height);
        if (header->defaultSectionSize() != height)
            header->setDefaultSectionSize(height);
        if (companion && companion->verticalHeader()->defaultSectionSize() != height)
            companion->verticalHeader()->setDefaultSectionSize(height);
    }
};

HistoryPane::HistoryPane(Rows& model) : rows(model) {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(3);
    auto* pair = new QHBoxLayout;
    pair->setContentsMargins(0, 0, 0, 0);
    pair->setSpacing(0);
    outer->addLayout(pair, 1);
    pinned = new QTableView;
    pinned->setObjectName("pinnedHistory");
    pinned->setAccessibleName("Pinned history columns");
    main = new HistoryTable(pinned);
    main->setObjectName("history");
    main->setAccessibleName("History");
    main->setModel(&rows);
    for (auto* table : {static_cast<QTableView*>(main), pinned}) {
        table->setItemDelegate(new HistoryDelegate(table));
        table->setFont(sourceFont());
        table->horizontalHeader()->setFont(font());
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setMinimumHeight(130);
        table->setShowGrid(false);
        table->verticalHeader()->hide();
        table->verticalHeader()->setMinimumSectionSize(28);
        table->verticalHeader()->setDefaultSectionSize(36);
        table->horizontalHeader()->setMinimumSectionSize(min_history_width);
        table->horizontalHeader()->setSectionsMovable(false);
        table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    }
    pinned->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    pinned->hide();
    pair->addWidget(pinned);
    pair->addWidget(main, 1);
    sortSummary = new QLabel;
    sortSummary->setObjectName("historySortSummary");
    sortSummary->setAccessibleName("History sort precedence");
    sortSummary->setTextFormat(Qt::PlainText);
    sortSummary->setWordWrap(true);
    sortSummary->hide();
    outer->addWidget(sortSummary);

    auto sync = [this](QTableView* other, int value) {
        if (!hasPinned || scrolling)
            return;
        scrolling = true;
        other->verticalScrollBar()->setValue(value);
        scrolling = false;
    };
    QObject::connect(main->verticalScrollBar(), &QScrollBar::valueChanged, this,
                     [=, this](int value) { sync(pinned, value); });
    QObject::connect(pinned->verticalScrollBar(), &QScrollBar::valueChanged, this,
                     [=, this](int value) { sync(main, value); });
    applyLayout(default_history_layout());
}
QTableView* HistoryPane::mainView() const {
    return main;
}
QModelIndex HistoryPane::indexForRow(int row) const {
    if (row < 0 || row >= rows.rowCount())
        return {};
    auto* header = main->horizontalHeader();
    for (int i = 0; i < header->count(); ++i) {
        const int logical = header->logicalIndex(i);
        if (!main->isColumnHidden(logical))
            return rows.index(row, logical);
    }
    return {};
}
QList<int> HistoryPane::visibleColumns() const {
    QList<int> columns;
    for (auto* table : {pinned, static_cast<QTableView*>(main)}) {
        if (table->isHidden() || !table->model())
            continue;
        auto* header = table->horizontalHeader();
        for (int visual = 0; visual < header->count(); ++visual) {
            const auto column = header->logicalIndex(visual);
            if (!table->isColumnHidden(column))
                columns.append(column);
        }
    }
    return columns;
}

void HistoryPane::reviewCopyKeys(QAction* action) {
    for (auto* table : {pinned, static_cast<QTableView*>(main)})
        reviewCopyOn(table, [action] { action->trigger(); });
}

void HistoryPane::target(int count) {
    main->target(count);
    setMaximumHeight(main->maximumHeight() +
                     (!sortSummary->isHidden() ? sortSummary->sizeHint().height() + 3 : 0));
}
void HistoryPane::applyLayout(const HistoryLayout& layout) {
    if (current && *current == layout)
        return;
    const auto selected = main->currentIndex();
    current = layout;
    const bool previousPins = hasPinned;
    hasPinned = std::any_of(layout.columns.begin(), layout.columns.end(),
                            [](const auto& col) { return col.visible && col.pinned; });
    if (hasPinned && !previousPins) {
        pinned->setModel(&rows);
        auto* generated = pinned->selectionModel();
        pinned->setSelectionModel(main->selectionModel());
        if (generated != main->selectionModel() && generated->parent() == pinned)
            generated->deleteLater();
    }
    if (!hasPinned)
        pinned->hide();
    if (!hasPinned && previousPins)
        pinned->setModel(nullptr);

    for (auto* table : {static_cast<QTableView*>(main), pinned}) {
        if (!table->model())
            continue;
        auto* header = table->horizontalHeader();
        header->setSectionResizeMode(QHeaderView::Fixed);
        for (int visual = 0; visual < int(layout.columns.size()); ++visual) {
            const auto& col = layout.columns[size_t(visual)];
            int logical = int(col.column);
            header->moveSection(header->visualIndex(logical), visual);
            const bool hidden = !col.visible || ((table == pinned) != col.pinned);
            table->setColumnHidden(logical, hidden);
            if (!hidden)
                table->setColumnWidth(logical, col.width);
        }
    }
    // Preserve the prior responsive source-column layout when the settings
    // are at their built-in defaults.
    if (layout == default_history_layout())
        main->horizontalHeader()->setSectionResizeMode(int(HistoryColumn::route),
                                                       QHeaderView::Stretch);
    main->setVerticalScrollMode(hasPinned ? QAbstractItemView::ScrollPerPixel
                                          : QAbstractItemView::ScrollPerItem);
    main->setHorizontalScrollMode(layout == default_history_layout()
                                      ? QAbstractItemView::ScrollPerItem
                                      : QAbstractItemView::ScrollPerPixel);
    pinned->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    main->setHorizontalScrollBarPolicy(hasPinned ? Qt::ScrollBarAlwaysOn : Qt::ScrollBarAsNeeded);
    pinned->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    if (hasPinned)
        pinned->show();
    if (selected.isValid() && main->isColumnHidden(selected.column()))
        main->setCurrentIndex(indexForRow(selected.row()));
    alignPinned();
    QTimer::singleShot(0, this, [this] { alignPinned(); });
}
void HistoryPane::alignPinned() {
    if (!hasPinned)
        return;
    pinned->horizontalHeader()->setFixedHeight(main->horizontalHeader()->height());
    const auto requested = pinned->horizontalHeader()->length() + 2 * pinned->frameWidth() + 8;
    pinned->setFixedWidth(std::min(requested, std::max(1, width() / 2)));
    pinned->verticalHeader()->setDefaultSectionSize(main->verticalHeader()->defaultSectionSize());
    pinned->verticalScrollBar()->setValue(main->verticalScrollBar()->value());
}
void HistoryPane::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    alignPinned();
}
void HistoryPane::showSort(const std::vector<HistorySort>& keys, bool reverse) {
    sortSummary->setText(historySortDescription(keys, reverse));
    sortSummary->setVisible(!keys.empty());
}

namespace {
QString suffix(HistoryColumn column) {
    const auto id = history_column_key(column);
    return QString::fromLatin1(id.data(), qsizetype(id.size()));
}
QString effectiveScope(Source value) {
    return sourceName(value);
}
} // namespace

void customizeHistory(QWidget* owner, Preferences& preferences, const std::string& project,
                      const std::function<bool()>& stillCurrent) {
    auto draft = preferences.begin(project);
    QDialog dialog(owner);
    dialog.setObjectName("historyLayoutDialog");
    dialog.setWindowTitle("Customize history table");
    dialog.resize(760, 460);
    auto* outer = new QVBoxLayout(&dialog);
    auto* scopeLine = new QHBoxLayout;
    outer->addLayout(scopeLine);
    auto* scope = new QComboBox;
    scope->setObjectName("historyLayoutScope");
    scope->addItem("User");
    if (!project.empty())
        scope->addItem("Project");
    auto* scopeLabel = new QLabel("&Scope");
    scopeLabel->setBuddy(scope);
    scopeLine->addWidget(scopeLabel);
    scopeLine->addWidget(scope);
    auto* source = new QLabel;
    scopeLine->addWidget(source, 1);
    auto* help =
        new QLabel("Choose columns, widths and order. Pinned columns stay in a leading pane. "
                   "Use each sort priority once, beginning at 1 (0 means no sort). "
                   "The source number and at least one unpinned column remain visible.");
    help->setWordWrap(true);
    outer->addWidget(help);
    auto* table = new QTableWidget(history_column_count, 6);
    table->setObjectName("historyColumns");
    table->setAccessibleName("History columns and sorting");
    table->setHorizontalHeaderLabels(
        {"Column", "Visible", "Pinned", "Width", "Sort priority", "Direction"});
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int i = 1; i < table->columnCount(); ++i)
        table->horizontalHeader()->setSectionResizeMode(i, QHeaderView::ResizeToContents);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    outer->addWidget(table, 1);
    auto* moves = new QHBoxLayout;
    outer->addLayout(moves);
    auto* up = new QPushButton("Move up");
    up->setObjectName("historyMoveUp");
    auto* down = new QPushButton("Move down");
    down->setObjectName("historyMoveDown");
    moves->addWidget(up);
    moves->addWidget(down);
    moves->addStretch();
    auto* warning = new QLabel;
    warning->setObjectName("historyLayoutWarning");
    warning->setTextFormat(Qt::PlainText);
    warning->setWordWrap(true);
    outer->addWidget(warning);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel);
    auto* apply = buttons->button(QDialogButtonBox::Apply);
    apply->setObjectName("historyApply");
    auto* reset = buttons->addButton("Reset layout", QDialogButtonBox::ActionRole);
    reset->setObjectName("historyReset");
    outer->addWidget(buttons);

    int currentScope = 0;
    HistoryLayout loaded;
    auto selectedScope = [&] { return currentScope == 0 ? Scope::user : Scope::project; };
    auto showLoaded = [&](const HistoryLayout& layout) {
        // Rebuild only the cells; the table and move button identities stay stable.
        for (int r = 0; r < table->rowCount(); ++r) {
            for (int c = 1; c < table->columnCount(); ++c) {
                if (auto* old = table->cellWidget(r, c)) {
                    old->setObjectName({});
                    table->removeCellWidget(r, c);
                    // The old cell's deferred deletion must not leave a stale
                    // named editor discoverable during keyboard-driven moves.
                }
            }
        }
        table->clearContents();
        for (int row = 0; row < int(layout.columns.size()); ++row) {
            const auto& col = layout.columns[size_t(row)];
            const auto name = historyColumnName(col.column);
            const auto id = suffix(col.column);
            auto* item = new QTableWidgetItem(name);
            item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            item->setData(Qt::UserRole, id);
            table->setItem(row, 0, item);
            auto* visible = new QCheckBox;
            visible->setObjectName("historyVisible_" + id);
            visible->setAccessibleName("Show " + name);
            visible->setChecked(col.visible);
            visible->setEnabled(col.column != HistoryColumn::ordinal);
            table->setCellWidget(row, 1, visible);
            auto* pinned = new QCheckBox;
            pinned->setObjectName("historyPinned_" + id);
            pinned->setAccessibleName("Pin " + name);
            pinned->setChecked(col.pinned);
            pinned->setEnabled(col.visible);
            table->setCellWidget(row, 2, pinned);
            QObject::connect(visible, &QCheckBox::toggled, pinned, [pinned](bool on) {
                if (!on)
                    pinned->setChecked(false);
                pinned->setEnabled(on);
            });
            auto* width = new QSpinBox;
            width->setObjectName("historyWidth_" + id);
            width->setAccessibleName(name + " width");
            width->setRange(min_history_width, max_history_width);
            width->setValue(col.width);
            table->setCellWidget(row, 3, width);
            auto* priority = new QSpinBox;
            priority->setObjectName("historyPriority_" + id);
            priority->setAccessibleName(name + " sort priority");
            priority->setRange(0, history_column_count);
            auto at = std::find_if(layout.sort.begin(), layout.sort.end(),
                                   [&](const auto& key) { return key.column == col.column; });
            priority->setValue(at == layout.sort.end() ? 0 : int(at - layout.sort.begin()) + 1);
            table->setCellWidget(row, 4, priority);
            auto* direction = new QComboBox;
            direction->setObjectName("historyDirection_" + id);
            direction->setAccessibleName(name + " sort direction");
            direction->addItems({"Ascending", "Descending"});
            direction->setCurrentIndex(at != layout.sort.end() && at->descending ? 1 : 0);
            table->setCellWidget(row, 5, direction);
        }
        table->selectRow(0);
        table->setCurrentCell(0, 0);
    };
    auto loadScope = [&] {
        auto effective = preferences.resolve(draft, historyLayout, selectedScope());
        loaded = parse_history_layout(std::get<std::string>(effective.value)).value();
        source->setText("Current source: " + effectiveScope(effective.source));
        showLoaded(loaded);
    };
    auto collect = [&]() -> std::optional<HistoryLayout> {
        HistoryLayout proposal;
        std::vector<std::pair<int, HistorySort>> ranked;
        for (int row = 0; row < table->rowCount(); ++row) {
            const auto id = table->item(row, 0)->data(Qt::UserRole).toString();
            const auto at = std::find_if(loaded.columns.begin(), loaded.columns.end(),
                                         [&](const auto& c) { return suffix(c.column) == id; });
            if (at == loaded.columns.end())
                return {};
            const auto column = at->column;
            auto* visible = qobject_cast<QCheckBox*>(table->cellWidget(row, 1));
            auto* pin = qobject_cast<QCheckBox*>(table->cellWidget(row, 2));
            auto* width = qobject_cast<QSpinBox*>(table->cellWidget(row, 3));
            auto* priority = qobject_cast<QSpinBox*>(table->cellWidget(row, 4));
            auto* direction = qobject_cast<QComboBox*>(table->cellWidget(row, 5));
            proposal.columns.push_back(
                {column, width->value(), visible->isChecked(), pin->isChecked()});
            if (priority->value())
                ranked.push_back({priority->value(), {column, direction->currentIndex() == 1}});
        }
        std::sort(ranked.begin(), ranked.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        for (int i = 0; i < int(ranked.size()); ++i) {
            if (ranked[size_t(i)].first != i + 1)
                return {};
            proposal.sort.push_back(ranked[size_t(i)].second);
        }
        if (!parse_history_layout(encode_history_layout(proposal)))
            return {};
        return proposal;
    };
    auto failLayout = [&] {
        warning->setText(
            "Use distinct consecutive sort priorities and keep a visible unpinned column.");
    };
    auto stageCurrent = [&] {
        auto proposal = collect();
        if (!proposal) {
            failLayout();
            return false;
        }
        // Simply opening or switching an inherited layout must not create an override.
        if (*proposal != loaded) {
            auto error = preferences.stage(draft, historyLayout, selectedScope(),
                                           encode_history_layout(*proposal));
            if (!error.isEmpty()) {
                warning->setText(error);
                return false;
            }
        }
        warning->clear();
        return true;
    };
    auto move = [&](int by) {
        const auto row = table->currentRow();
        if (row < 0 || row + by < 0 || row + by >= table->rowCount())
            return;
        auto proposal = collect();
        if (!proposal) {
            failLayout();
            return;
        }
        std::swap(proposal->columns[size_t(row)], proposal->columns[size_t(row + by)]);
        showLoaded(*proposal);
        table->selectRow(row + by);
        table->setCurrentCell(row + by, 0);
        warning->clear();
    };
    loadScope();
    auto selectButtons = [&] {
        up->setEnabled(table->currentRow() > 0);
        down->setEnabled(table->currentRow() >= 0 && table->currentRow() + 1 < table->rowCount());
    };
    selectButtons();
    QObject::connect(table, &QTableWidget::currentCellChanged, &dialog, selectButtons);
    QObject::connect(up, &QPushButton::clicked, &dialog, [&] { move(-1); });
    QObject::connect(down, &QPushButton::clicked, &dialog, [&] { move(1); });
    QObject::connect(scope, &QComboBox::currentIndexChanged, &dialog, [&](int index) {
        if (!stageCurrent()) {
            QSignalBlocker block(scope);
            scope->setCurrentIndex(currentScope);
            return;
        }
        currentScope = index;
        loadScope();
    });
    QObject::connect(reset, &QPushButton::clicked, &dialog, [&] {
        auto error = preferences.stage(draft, historyLayout, selectedScope(), {});
        if (!error.isEmpty()) {
            warning->setText(error);
            return;
        }
        warning->clear();
        loadScope();
    });
    QObject::connect(apply, &QPushButton::clicked, &dialog, [&] {
        if (!stillCurrent()) {
            dialog.reject();
            return;
        }
        if (!stageCurrent())
            return;
        auto error = preferences.apply(draft);
        if (!error.isEmpty())
            warning->setText(error);
        else
            dialog.accept();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (!preferences.warning().isEmpty()) {
        warning->setText(preferences.warning());
        apply->setDisabled(true);
        reset->setDisabled(true);
    }
    dialog.exec();
}
} // namespace desktop
