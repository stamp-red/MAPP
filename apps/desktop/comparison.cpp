#include "comparison.hpp"
#include "chrome.hpp"
#include "focus_delegate.hpp"
#include "mapp/pinned.hpp"
#include <QAccessible>
#include <QComboBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTabBar>
#include <QTableView>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <utility>

namespace desktop {
using namespace mapp;
namespace {
constexpr std::array savedProfiles{SavedProfile::lines_v1, SavedProfile::preserved_v1,
                                   SavedProfile::distinct_v1, SavedProfile::json_v1};

class RegionLabel final : public QLabel {
  public:
    RegionLabel() {
        setTextInteractionFlags(Qt::TextSelectableByKeyboard | Qt::TextSelectableByMouse);
        setFocusPolicy(Qt::StrongFocus);
        setMargin(4);
    }

  protected:
    void paintEvent(QPaintEvent* event) override {
        QLabel::paintEvent(event);
        if (hasFocus()) {
            QPainter painter(this);
            painter.setPen(QPen(palette().windowText(), 2));
            painter.drawRect(rect().adjusted(1, 1, -1, -1));
        }
    }
};
} // namespace
void trackAccessibleRows(QTableView* table) {
    // An inactive platform bridge skips cache invalidation for interfaces already
    // queried. Discard cells tied to old model indexes after a pairing or fold changes.
    QObject::connect(table->model(), &QAbstractItemModel::modelReset, table, [table] {
        if (QAccessible::isActive())
            return;
        if (auto* api = QAccessible::queryAccessibleInterface(table);
            api && api->tableInterface()) {
            QAccessibleTableModelChangeEvent reset(table,
                                                   QAccessibleTableModelChangeEvent::ModelReset);
            api->tableInterface()->modelChange(&reset);
        }
    });
}

class Evidence final : public QAbstractTableModel {
    struct Row {
        size_t a, b;
        bool optional;
    };
    std::vector<Row> rows;
    QTableView& owner;

  public:
    explicit Evidence(QTableView* view) : QAbstractTableModel(view), owner(*view) {}
    Source left, right;
    ExactAlignment result;
    // Keep the original optimum and gap order. Re-running the tie breaker
    // with reversed inputs can select a different pair of repeated lines.
    bool swapped = false;
    bool optional(int row) const {
        return rows.at(row).optional;
    }
    const Occurrence* line(int row, bool a) const {
        if (row < 0 || row >= rowCount())
            return nullptr;
        const bool originalLeft = a != swapped;
        const auto n = originalLeft ? rows[row].a : rows[row].b;
        return n ? &(originalLeft ? left : right)->at(n - 1) : nullptr;
    }
    std::pair<size_t, size_t> originalOrdinals(int row) const {
        return row < 0 || row >= rowCount() ? std::pair<size_t, size_t>{}
                                            : std::pair{rows[row].a, rows[row].b};
    }
    void transpose() {
        swapped = !swapped;
        if (rowCount())
            emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1));
    }
    int rowCount(const QModelIndex& p = {}) const override {
        return p.isValid() ? 0 : int(rows.size());
    }
    int columnCount(const QModelIndex& p = {}) const override {
        return p.isValid() ? 0 : 5;
    }
    QVariant headerData(int col, Qt::Orientation o, int role) const override {
        if (o == Qt::Horizontal && role == Qt::DisplayRole)
            return QStringList{"A", "Before", "Match", "B", "After"}.value(col);
        return QAbstractTableModel::headerData(col, o, role);
    }
    QVariant data(const QModelIndex& i, int role) const override {
        if (!i.isValid() || i.row() >= rowCount())
            return {};
        const auto& row = rows[i.row()];
        const auto* a = line(i.row(), true);
        const auto* b = line(i.row(), false);
        if (role == Qt::TextAlignmentRole && (i.column() == 2 || i.column() % 3 == 0))
            return int(Qt::AlignCenter);
        if (role == Qt::BackgroundRole && (!a || !b))
            return owner.palette().alternateBase();
        if (role == Qt::FontRole && !b && i.column() == 1) {
            auto font = owner.font();
            font.setStrikeOut(true);
            return font;
        }
        if (role != Qt::DisplayRole && role != Qt::AccessibleTextRole)
            return {};
        if (i.column() == 2) {
            const QString state = !a             ? "+ Added"
                                  : !b           ? "− Omitted"
                                  : row.optional ? "○ Optional"
                                                 : "● Required";
            if (role == Qt::DisplayRole)
                return state;
            QStringList description{state};
            if (a)
                description << QString("A line %1").arg(a->id.ordinal);
            if (b)
                description << QString("B line %1").arg(b->id.ordinal);
            return description.join(". ");
        }
        const auto* occurrence = i.column() < 2 ? a : b;
        if (!occurrence)
            return i.column() % 3 == 0 ? "" : "—";
        if (i.column() % 3 == 0)
            return QString::number(occurrence->id.ordinal);
        return QString::fromStdString(occurrence->text);
    }
    void reset() {
        beginResetModel();
        rows.clear();
        left.reset();
        right.reset();
        result = {};
        endResetModel();
    }
    int draw(int alternative) {
        beginResetModel();
        rows.clear();
        int focus = 0;
        bool found = false;
        if (left && right) {
            auto pairs = result.choose(alternative ? Tie::last : Tie::first);
            size_t a = 1, b = 1;
            auto gaps = [&](size_t endA, size_t endB) {
                while (a < endA)
                    rows.push_back({a++, 0, {}});
                while (b < endB)
                    rows.push_back({0, b++, {}});
            };
            for (size_t rank = 0; rank < pairs.size(); ++rank) {
                gaps(pairs[rank].left, pairs[rank].right);
                if (!found && result.choices[rank].size() > 1) {
                    focus = int(rows.size());
                    found = true;
                }
                rows.push_back({a++, b++, result.choices[rank].size() > 1});
            }
            gaps(left->size() + 1, right->size() + 1);
        }
        endResetModel();
        return focus;
    }
};

namespace {
// Keep the words and symbols in the model for screen readers and monochrome
// displays. The two sides of a change also differ by texture.
class AlignmentDelegate final : public FocusDelegate {
    const Evidence& evidence;

  public:
    AlignmentDelegate(QTableView* view, const Evidence& model)
        : FocusDelegate(view), evidence(model) {}

    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override {
        FocusDelegate::initStyleOption(option, index);
        auto& p = option->palette;
        if (p.base() == p.alternateBase() || p.highlight() == p.text() ||
            !(option->state & QStyle::State_Enabled))
            return;

        const bool a = evidence.line(index.row(), true);
        const bool b = evidence.line(index.row(), false);
        const bool dark = p.base().color().lightness() < 128;
        const QColor added = dark ? QColor("#91dbab") : QColor("#226542");
        const QColor omitted = dark ? QColor("#ff998e") : QColor("#a03528");
        const QColor optional = dark ? QColor("#f5bf69") : QColor("#754700");
        if (index.column() == 2) {
            option->backgroundBrush = p.alternateBase();
            if (!a || !b || evidence.optional(index.row())) {
                const bool selected = option->state & QStyle::State_Selected;
                if (!selected || (dark && p.highlight().color().lightness() < 68))
                    p.setColor(selected ? QPalette::HighlightedText : QPalette::Text,
                               !a   ? added
                               : !b ? omitted
                                    : optional);
            }
        } else if (!a || !b) {
            const bool gap = index.column() < 2 ? !a : !b;
            auto color = gap ? p.text().color() : a ? omitted : added;
            color.setAlpha(gap ? 32 : 40);
            option->backgroundBrush = QBrush(color, gap ? Qt::BDiagPattern : Qt::SolidPattern);
        }
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        FocusDelegate::paint(painter, option, index);
        const auto cell = option.rect;
        const bool selected = option.state & QStyle::State_Selected;
        const auto ink = selected ? option.palette.highlightedText() : option.palette.text();
        auto rule = ink.color();
        rule.setAlpha(36);
        painter->fillRect(cell.left(), cell.bottom(), cell.width(), 1, rule);
        if (selected && index.column() == 0)
            painter->fillRect(cell.left(), cell.top(), 3, cell.height(), ink);
        if (index.column() != 2)
            return;
        painter->fillRect(cell.left(), cell.top(), 1, cell.height(), rule);
        painter->fillRect(cell.right(), cell.top(), 1, cell.height(), rule);
        if (selected && (!evidence.line(index.row(), true) || !evidence.line(index.row(), false)) &&
            cell.width() >= option.fontMetrics.horizontalAdvance(index.data().toString()) + 36) {
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setPen(QPen(ink, 1.5));
            painter->setBrush(Qt::NoBrush);
            painter->drawEllipse(QPointF(cell.right() - 11, cell.center().y()), 4, 4);
            painter->restore();
        }
    }
};
} // namespace

Comparison::Comparison(QWidget* parent, Matcher matcher)
    : QWidget(parent), match(std::move(matcher)) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(7);
    profiles = new QTabBar;
    profiles->setObjectName("profiles");
    profiles->setAccessibleName("Comparison profile");
    profiles->setDrawBase(false);
    profiles->setExpanding(false);
    profiles->setUsesScrollButtons(true);
    profiles->addTab("Ordered lines");
    profiles->addTab("Preserved text");
    profiles->addTab("Distinct values");
    profiles->addTab("JSON values");
    difference = new QWidget;
    auto* location = new QHBoxLayout(difference);
    location->setContentsMargins(0, 0, 0, 0);
    location->addWidget(new QLabel("First difference"));
    path = new QLineEdit;
    path->setObjectName("jsonDifference");
    path->setAccessibleName("First differing JSON path");
    path->setReadOnly(true);
    location->addWidget(path, 1);
    values = new QWidget;
    auto* columns = new QHBoxLayout(values);
    columns->setContentsMargins(0, 0, 0, 0);
    columns->setSpacing(10);
    auto pane = [&](QString name, QString id, QLabel*& heading) {
        auto* column = new QVBoxLayout;
        column->setSpacing(6);
        heading = new QLabel(name);
        auto font = heading->font();
        font.setWeight(QFont::DemiBold);
        heading->setFont(font);
        column->addWidget(heading);
        auto* text = new QPlainTextEdit;
        text->setObjectName(id);
        text->setAccessibleName(name);
        text->setReadOnly(true);
        text->setTabChangesFocus(true);
        text->document()->setDocumentMargin(9);
        text->setLineWrapMode(QPlainTextEdit::NoWrap);
        column->addWidget(text);
        columns->addLayout(column);
        return text;
    };
    before = pane("A  ·  Before", "profileA", beforeHeading);
    after = pane("B  ·  After", "profileB", afterHeading);
    summary = new RegionLabel;
    summary->setAccessibleDescription("Comparison summary");
    summary->setObjectName("summary");
    auto font = summary->font();
    font.setPointSizeF(QFontInfo(font).pointSizeF() * 1.85);
    font.setBold(true);
    summary->setFont(font);
    pairing = new QComboBox;
    pairing->setAccessibleName("Optimal alignment");
    pairing->setObjectName("pairing");
    linksLabel = new QLabel;
    linksLabel->setObjectName("linkExamples");
    linksLabel->setFont(sourceFont());
    table = new QTableView;
    table->setObjectName("comparison");
    table->setAccessibleName("Lines v1 comparison");
    evidence = new Evidence(table);
    table->setModel(evidence);
    table->setItemDelegate(new AlignmentDelegate(table, *evidence));
    trackAccessibleRows(table);
    table->setTabKeyNavigation(false);
    table->setShowGrid(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->verticalHeader()->hide();
    table->setWordWrap(false);
    table->horizontalHeader()->setFont(this->font());
    table->horizontalHeader()->setMinimumHeight(fontMetrics().height() + 14);
    for (int i : {1, 4})
        table->horizontalHeader()->setSectionResizeMode(i, QHeaderView::Stretch);
    zoom(100);
    certainty = new RegionLabel;
    certainty->setAccessibleDescription("Comparison explanation");
    certainty->setObjectName("certainty");
    for (auto* l : {summary, certainty, linksLabel}) {
        l->setTextFormat(Qt::PlainText);
        l->setWordWrap(true);
    }
    layout->addWidget(profiles);
    layout->addWidget(summary);
    layout->addWidget(pairing);
    layout->addWidget(linksLabel);
    layout->addWidget(difference);
    layout->addWidget(table, 1);
    layout->addWidget(values, 1);
    layout->addWidget(certainty);
    recover = new QPushButton;
    recover->setObjectName("recoverComparison");
    recover->setFocusPolicy(Qt::StrongFocus);
    layout->addWidget(recover, 0, Qt::AlignLeft);
    connect(recover, &QPushButton::clicked, this, [this] {
        if (unavailable)
            emit reviewTextRequested();
        else
            profiles->setFocus();
    });
    setTabOrder(table, before);
    setTabOrder(before, after);
    setTabOrder(after, certainty);
    connect(table->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            &Comparison::updateLinePanes);
    connect(evidence, &QAbstractItemModel::modelReset, this, &Comparison::updateLinePanes);
    connect(evidence, &QAbstractItemModel::dataChanged, this, &Comparison::updateLinePanes);
    connect(profiles, &QTabBar::currentChanged, this, &Comparison::selectProfile);
    connect(pairing, &QComboBox::currentIndexChanged, this, [this](int n) {
        if (n >= 0) {
            preferred = n == 1 ? Tie::last : Tie::first;
            const auto row = evidence->draw(n);
            // Move the keyboard cursor without toggling a selection while Ctrl+J is held.
            table->selectionModel()->setCurrentIndex(evidence->index(row, 1),
                                                     QItemSelectionModel::NoUpdate);
        }
    });
    clear();
}
void Comparison::focusRegion(bool backward) {
    QList<QWidget*> regions;
    if (table->isVisible() && evidence->rowCount())
        regions << table;
    else
        regions << summary;
    if (values->isVisible() && complete)
        regions << before << after;
    regions << certainty;
    auto i = regions.indexOf(window()->focusWidget());
    if (i < 0)
        i = backward ? regions.size() - 1 : 0;
    else
        i = (i + (backward ? -1 : 1) + regions.size()) % regions.size();
    regions[i]->setFocus(Qt::ShortcutFocusReason);
}

void Comparison::updateLinePanes() {
    if (profiles->currentIndex() != 0)
        return;
    values->setVisible(evidence->rowCount() > 0);
    if (!evidence->rowCount())
        return;
    auto show = [&](bool left, QLabel* heading, QPlainTextEdit* editor) {
        const auto* line = currentLine(left);
        auto title = QString(left ? "A  ·  Before" : "B  ·  After");
        if (line)
            title += QString("  ·  Line %1").arg(line->id.ordinal);
        else if (table->currentIndex().isValid())
            title += "  ·  Gap";
        heading->setText(title);
        editor->setAccessibleName(title);
        editor->setPlainText(line ? QString::fromStdString(line->text) : QString());
        editor->setPlaceholderText(!table->currentIndex().isValid() ? "Select a change"
                                   : line                           ? "Empty line"
                                                                    : "No line on this side");
    };
    show(true, beforeHeading, before);
    show(false, afterHeading, after);
}

void Comparison::zoom(int percent) {
    auto fixed = sourceFont();
    fixed.setPointSizeF((QFontInfo(fixed).pointSizeF() + 1) * percent / 100.0);
    for (auto* editor : {before, after})
        editor->setFont(fixed);
    path->setFont(fixed);
    table->setFont(fixed);
    const auto metrics = table->fontMetrics();
    table->verticalHeader()->setDefaultSectionSize(qMax(40, metrics.height() + 10));
    for (int i : {0, 3})
        table->setColumnWidth(i, qMax(55, metrics.horizontalAdvance("100000") + 12));
    table->setColumnWidth(2, metrics.horizontalAdvance("● Required") + 40);
}

void Comparison::clear(QString message) {
    const QSignalBlocker block(profiles);
    profiles->setCurrentIndex(0);
    profiles->setEnabled(false);
    unavailable = false;
    evidence->swapped = false;
    rawA.clear();
    rawB.clear();
    preferred = Tie::first;
    orderedAnchor = {};
    discardResult();
    values->hide();
    table->show();
    summary->setText("Lines v1");
    certainty->setText(message);
}
void Comparison::discardResult() {
    recover->hide();
    complete = false;
    ++generation;
    path->setText({});
    difference->hide();
    pairing->clear();
    pairing->hide();
    linksLabel->clear();
    linksLabel->hide();
    before->clear();
    after->clear();
    beforeHeading->setText("A  ·  Before");
    afterHeading->setText("B  ·  After");
    before->setAccessibleName(beforeHeading->text());
    after->setAccessibleName(afterHeading->text());
    before->setPlaceholderText({});
    after->setPlaceholderText({});
    summary->clear();
    certainty->clear();
    evidence->reset();
}
bool Comparison::flip() {
    if (profiles->currentIndex() != 0 || pairing->count() != 2)
        return false;
    pairing->setCurrentIndex(1 - pairing->currentIndex());
    return true;
}

const Occurrence* Comparison::currentLine(bool a) const {
    return evidence->line(table->currentIndex().row(), a);
}

bool Comparison::swapSides() {
    // Pins can be swapped before Compare. Only a prior missing-input
    // message needs the caller to supply the new availability labels.
    if (!profiles->isEnabledTo(this))
        return !unavailable;
    evidence->transpose();
    if (profiles->currentIndex() != 0) {
        selectProfile(profiles->currentIndex());
    } else if (evidence->left && evidence->right) {
        const auto current = table->currentIndex();
        const int y = table->verticalScrollBar()->value();
        const int x = table->horizontalScrollBar()->value();
        describeLines();
        if (current.isValid() && current.column() != 2) {
            const int column = current.column() < 2 ? current.column() + 3 : current.column() - 3;
            table->selectionModel()->setCurrentIndex(current.siblingAtColumn(column),
                                                     QItemSelectionModel::NoUpdate);
        }
        table->verticalScrollBar()->setValue(y);
        table->horizontalScrollBar()->setValue(x);
    }
    return true;
}

void Comparison::offerProfileChange() {
    recover->setText("Choose another profile");
    recover->show();
}

void Comparison::selectProfile(int index) {
    if (!profiles->isEnabledTo(this))
        return;
    // currentChanged is emitted after the profile index changes. Capture
    // the old row from the evidence itself, before discarding its model.
    if (table->currentIndex().isValid())
        orderedAnchor = evidence->originalOrdinals(table->currentIndex().row());
    discardResult();
    const auto pin = profile_pin(savedProfiles.at(size_t(index)));
    const bool lines = pin.id == SavedProfile::lines_v1;
    table->setVisible(lines);
    values->setVisible(!lines);
    values->setMaximumHeight(lines ? 100 : QWIDGETSIZE_MAX);
    if (lines) {
        ordered();
        return;
    }

    const auto comparison =
        evidence->swapped ? compare_pinned(pin, rawB, rawA) : compare_pinned(pin, rawA, rawB);
    if (const auto* problem = std::get_if<ProfileProblem>(&comparison)) {
        summary->setText("Unsupported comparison");
        certainty->setText(QString::fromUtf8(problem->explanation.data()));
        offerProfileChange();
        return;
    }
    const auto& result = std::get<ValueResult>(comparison);
    if (const auto* error = std::get_if<ProfileFailure>(&result)) {
        offerProfileChange();
        const QString side = error->side == Side::left ? "A" : "B";
        summary->setText("Unsupported comparison  ·  " + side);
        switch (error->reason) {
        case ProfileError::invalid_text:
            certainty->setText("This view requires valid UTF-8 text.");
            break;
        case ProfileError::limit:
            summary->setText("Incomplete comparison  ·  " + side);
            certainty->setText("Input exceeds the size or complexity limit for this view.");
            break;
        case ProfileError::invalid_json:
            certainty->setText("Expected a single valid JSON value.");
            break;
        case ProfileError::duplicate_key:
            certainty->setText("Duplicate JSON key after decoding. No value was selected.");
            break;
        case ProfileError::unsupported_number:
            certainty->setText(
                "Unsupported JSON number. Use integer literals from -9223372036854775808 to "
                "9223372036854775807. Fractions and exponents are unsupported.");
            break;
        }
        return;
    }
    const auto& view = std::get<ValueView>(result);
    complete = true;
    before->setPlainText(QString::fromStdString(view.before));
    after->setPlainText(QString::fromStdString(view.after));
    QString verdict = view.agree ? "Agree" : "Different";
    const QString counts = QString("A %1  /  B %2").arg(view.before_count).arg(view.after_count);
    switch (pin.id) {
    case SavedProfile::preserved_v1:
        summary->setText(verdict + "  ·  " + counts + " bytes");
        certainty->setText(
            "Preserved text v1  ·  Compare the assigned UTF-8 texts byte for byte, including "
            "line endings. Escapes show control characters.");
        break;
    case SavedProfile::distinct_v1:
        if (view.agree)
            summary->setText(verdict + QString("  ·  %1 distinct value%2")
                                           .arg(view.before_count)
                                           .arg(view.before_count == 1 ? "" : "s"));
        else
            summary->setText(verdict + "  ·  " + counts + " distinct values");
        certainty->setText("Distinct values v1  ·  Ignores order and multiplicity. Counts after × "
                           "show original occurrences. Each Lines v1 value counts once.");
        break;
    case SavedProfile::json_v1:
        summary->setText(verdict + "  ·  " + counts + " JSON values");
        certainty->setText(
            "JSON values v1  ·  Decode escapes, sort object keys and remove formatting. "
            "Array order matters. Indices start at 0. Use signed 64-bit integer literals.");
        if (!view.first_difference.empty()) {
            const auto text = QString::fromStdString(view.first_difference);
            // The bounded input can still produce a path beyond the default edit limit.
            path->setMaxLength(static_cast<int>(text.size()));
            path->setText(text);
            path->setCursorPosition(0);
            difference->show();
        }
        break;
    default:
        clear("This profile has no supported text view.");
        summary->setText("Unsupported comparison");
        break;
    }
}

void Comparison::compare(const Record& a, const Record& b) {
    if (loadTexts(a, b))
        selectProfile(0);
}

void Comparison::showBundleLines(std::string_view left, std::string_view right) {
    // Recipients may inspect alternative pairings, but the verified profile stays fixed.
    clear();
    profiles->hide();
    rawA = left;
    rawB = right;
    values->setMaximumHeight(100);
    ordered();
}

bool Comparison::loadTexts(const Record& a, const Record& b) {
    clear();
    if (a.body != har::BodyState::present || b.body != har::BodyState::present) {
        clear("Incomplete  ·  A " + availability(a) + "  /  B " + availability(b) +
              ". Both texts are needed. Choose a record with available text and assign it to the "
              "unavailable side. Showing a hidden record clears the filter.");
        unavailable = true;
        recover->setText(a.body != har::BodyState::present ? "Show A in History"
                                                           : "Show B in History");
        recover->show();
        return false;
    }
    rawA = a.text;
    rawB = b.text;
    profiles->setEnabled(true);
    return true;
}
void Comparison::ordered() {
    const auto request = generation;
    summary->setText("Lines v1");
    auto l = parse_lines(Side::left, rawA), r = parse_lines(Side::right, rawB);
    if (!std::holds_alternative<Source>(l) || !std::holds_alternative<Source>(r)) {
        certainty->setText("Incomplete  ·  Use valid UTF-8 within the Lines v1 input limits.");
        offerProfileChange();
        return;
    }
    const auto& a = std::get<Source>(l);
    const auto& b = std::get<Source>(r);
    auto result = match ? match(a, b) : compare_lines(a, b);
    // Returning to the same tab does not make an earlier calculation current.
    if (request != generation)
        return;
    auto* exact = std::get_if<ExactAlignment>(&result);
    if (!exact) {
        offerProfileChange();
        certainty->setText(
            "Incomplete  ·  " +
            QString::fromUtf8(describe(std::get<Incomplete>(result)).explanation.data()));
        return;
    }
    evidence->left = std::move(std::get<Source>(l));
    evidence->right = std::move(std::get<Source>(r));
    evidence->result = std::move(*exact);
    describeLines();
    const auto defaultRow = evidence->draw(preferred == Tie::last ? 1 : 0);
    if (profiles->isEnabledTo(this) && evidence->rowCount()) {
        // Re-establish the actual cursor so a completed result can be saved
        // without clicking the table. Keep the profile tabs' focus and the
        // cleared selection highlight. Bundle inspection has no profile tabs.
        int row = defaultRow;
        if (orderedAnchor.first || orderedAnchor.second) {
            for (int i = 0; i < evidence->rowCount(); ++i) {
                if (evidence->originalOrdinals(i) == orderedAnchor) {
                    row = i;
                    break;
                }
            }
        }
        table->selectionModel()->setCurrentIndex(evidence->index(row, 1),
                                                 QItemSelectionModel::NoUpdate);
    }
    complete = true;
}

std::optional<ResultSelection> Comparison::selection() const {
    if (!complete)
        return {};
    ResultSelection result;
    result.profile = savedProfiles.at(size_t(profiles->currentIndex()));
    result.transposed = evidence->swapped;
    if (result.profile == SavedProfile::lines_v1) {
        result.second = preferred == Tie::last;
        if (const auto* a = currentLine(true))
            result.line_a = a->id.ordinal;
        if (const auto* b = currentLine(false))
            result.line_b = b->id.ordinal;
        if (evidence->rowCount() && !result.line_a && !result.line_b)
            return {};
    }
    return result;
}

bool Comparison::preview(const Record& a, const Record& b, const ResultSelection& saved) {
    if (!replay(a, b, saved))
        return false;
    profiles->setEnabled(false);
    pairing->setEnabled(false);
    return true;
}

bool Comparison::replay(const Record& a, const Record& b, const ResultSelection& saved) {
    if (const auto problem =
            check_profile(saved.pin(), Representation::text, Representation::text)) {
        clear(QString::fromUtf8(problem->explanation.data()));
        summary->setText("Unsupported comparison");
        return false;
    }
    // Swapping transposes a chosen optimum. Running the tie breaker in reverse can move it.
    const auto tab = std::find(savedProfiles.begin(), savedProfiles.end(), saved.profile);
    if (tab == savedProfiles.end() ||
        !loadTexts(saved.transposed ? b : a, saved.transposed ? a : b))
        return false;
    // Replay the pinned profile directly. Do not run today's default first.
    {
        const QSignalBlocker block(profiles);
        profiles->setCurrentIndex(int(tab - savedProfiles.begin()));
    }
    if (saved.profile != SavedProfile::lines_v1)
        evidence->swapped = saved.transposed;
    selectProfile(profiles->currentIndex());
    if (!complete || (saved.second && !flip()) ||
        (saved.profile == SavedProfile::lines_v1 && saved.transposed && !swapSides()))
        return false;
    if (saved.profile == SavedProfile::lines_v1 && evidence->rowCount()) {
        auto ordinal = [&](int row, bool left) {
            const auto* line = evidence->line(row, left);
            return line ? line->id.ordinal : size_t{0};
        };
        int row = 0;
        while (row < evidence->rowCount() &&
               (ordinal(row, true) != saved.line_a || ordinal(row, false) != saved.line_b))
            ++row;
        if (row == evidence->rowCount())
            return false;
        table->selectionModel()->setCurrentIndex(evidence->index(row, 1),
                                                 QItemSelectionModel::ClearAndSelect |
                                                     QItemSelectionModel::Rows);
        table->scrollTo(table->currentIndex(), QAbstractItemView::PositionAtCenter);
    }
    return selection() == saved;
}

void Comparison::describeLines() {
    const auto kept = evidence->result.choices.size();
    auto deleted = evidence->left->size() - kept, added = evidence->right->size() - kept;
    if (evidence->swapped)
        std::swap(deleted, added);
    QStringList counts;
    if (deleted)
        counts << QString("%1 deletion%2").arg(deleted).arg(deleted == 1 ? "" : "s");
    if (added)
        counts << QString("%1 addition%2").arg(added).arg(added == 1 ? "" : "s");
    summary->setText(counts.isEmpty() ? "Agree  ·  0 changes"
                                      : "Different  ·  " + counts.join("  ·  "));
    QString note = QString("Lines v1  ·  %1 line%2 retained. LF and CRLF delimit lines. "
                           "Order and repeats matter.")
                       .arg(kept)
                       .arg(kept == 1 ? "" : "s");
    if (auto other = evidence->result.alternative()) {
        auto chosen = evidence->result.choose();
        auto at =
            std::mismatch(chosen.begin(), chosen.end(), other->begin()).first - chosen.begin();
        // Preserve a tie preference for this assignment, never cached pairs.
        const QSignalBlocker block(pairing);
        pairing->clear();
        QStringList links;
        for (auto p : {chosen[at], (*other)[at]}) {
            if (evidence->swapped)
                std::swap(p.left, p.right);
            pairing->addItem(QString("Match A line %1 with B line %2").arg(p.left).arg(p.right));
            links << QString("○ Optional A%1→B%2").arg(p.left).arg(p.right);
        }
        pairing->setCurrentIndex(preferred == Tie::last ? 1 : 0);
        pairing->show();
        // Show both alternatives together, even though only one can occupy the row.
        // Keep the summary bounded when many repeated lines can pair with each other.
        const auto& choices = evidence->result.choices;
        const auto required = std::find_if(choices.begin(), choices.end(),
                                           [](const auto& group) { return group.size() == 1; });
        QString examples = links.join("  or  ");
        if (required != choices.end()) {
            auto p = required->front();
            if (evidence->swapped)
                std::swap(p.left, p.right);
            examples += QString("   ·   ● Required A%1→B%2").arg(p.left).arg(p.right);
        }
        linksLabel->setText("Examples    " + examples);
        linksLabel->show();
        // Keep the explanation independent of direction so swapping does
        // not resize the viewport and clamp the final scroll position.
        if (deleted + added == 1)
            note += "\nOptional links show possible matches. The texts cannot tell us which "
                    "copy was added or removed.";
        else
            note += "\nTwo optimal pairings shown. Optional links can change. Required links hold "
                    "in every optimum.";
    } else {
        preferred = Tie::first;
    }
    certainty->setText(note);
}
} // namespace desktop
