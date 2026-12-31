#include "mapp/http_fields.hpp"
#include "workspace.hpp"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QStatusBar>
#include <QStringDecoder>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <map>
#include <set>

namespace desktop {
namespace {
using namespace mapp::har;

// Keep the initial BOM, controls, line breaks and literal backslashes distinguishable.
QString escaped(const std::string& text) {
    QStringDecoder decode(QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom |
                                                    QStringConverter::Flag::Stateless);
    const QString input = decode(QByteArrayView(text.data(), qsizetype(text.size())));
    if (decode.hasError())
        return "[invalid UTF-8]";
    QString result;
    for (QChar c : input) {
        if (c == '\n')
            result += "\\n";
        else if (c == '\r')
            result += "\\r";
        else if (c == '\t')
            result += "\\t";
        else if (c == '\\' || c == '"')
            result += QString("\\") + c;
        else if (c.category() == QChar::Other_Control || c.category() == QChar::Other_Format ||
                 c.category() == QChar::Separator_Line ||
                 c.category() == QChar::Separator_Paragraph || c.unicode() == 0xa0)
            result += QString("\\u%1").arg(unsigned(c.unicode()), 4, 16, QChar('0'));
        else
            result += c;
    }
    return result;
}

QString bodySource(const Record& record) {
    using enum BodyRepresentation;
    switch (record.representation()) {
    case preserved_bytes:
        return QString("Preserved bytes (%1) and separate saved text")
            .arg(record.original_bytes()->size());
    case exported_text:
        return "Exported text only";
    case derived_display:
        return "Derived display · individual transformation steps unavailable";
    default:
        return (record.body == BodyState::present ? "Unavailable" : availability(record)) +
               " · no original bytes available";
    }
}

QString decision(const Field& field) {
    if (field.state == FieldState::missing)
        return "Missing";
    if (field.state == FieldState::present && may_save_field_value(field.name))
        return "Kept";
    return "Removed";
}
} // namespace

void Workspace::inspectFields() {
    if (!chosen || rows.position(*chosen) < 0) {
        statusBar()->showMessage("Select a visible History occurrence first.");
        return;
    }
    inspectFieldAt(*chosen, 0, this);
}

void Workspace::inspectFieldAt(Identity id, int initialRow, QWidget* origin) {
    const auto* record = rows.lookup(id);
    if (!record || rows.snapshot().policy == "desktop-pair-v1" ||
        (record->request_fields.empty() && record->response_fields.empty())) {
        statusBar()->showMessage("No reviewed header positions for this record.");
        return;
    }

    auto* dialog = new QDialog(origin->window());
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("Saved fields");
    dialog->resize(840, 610);
    auto* layout = new QVBoxLayout(dialog);
    auto label = [&](QString name, QString text) {
        auto* result = new QLabel(text);
        result->setTextFormat(Qt::PlainText);
        result->setObjectName(name);
        result->setWordWrap(true);
        layout->addWidget(result);
        return result;
    };
    QStringList slotsForRecord;
    if (slotA == id)
        slotsForRecord << "Slot A";
    if (slotB == id)
        slotsForRecord << "Slot B";
    auto heading = QString("Record #%1   ·   r%2").arg(id.ordinal).arg(id.revision.number);
    if (!slotsForRecord.isEmpty())
        heading += "   ·   " + slotsForRecord.join(" / ");
    auto* title = label("fieldRecord", heading);
    auto font = title->font();
    font.setBold(true);
    if (font.pointSizeF() > 0)
        font.setPointSizeF(font.pointSizeF() + 2);
    title->setFont(font);
    label("fieldPolicy", "Project " + escaped(id.revision.project) + "   ·   Policy " +
                             escaped(rows.snapshot().policy));
    label("fieldBody", "Body   ·   " + bodySource(*record));

    auto* table = new QTableWidget;
    table->setObjectName("fieldTable");
    table->setAccessibleName("Reviewed fields in source order");
    table->setColumnCount(5);
    table->setHorizontalHeaderLabels(
        {"Side", "Position", "Reviewed field", "Occurrence", "Decision"});
    table->verticalHeader()->hide();
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setTabKeyNavigation(false);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->setShowGrid(false);
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    table->setRowCount(int(record->request_fields.size() + record->response_fields.size()));
    int row = 0;
    auto append = [&](QString side, const auto& fields) {
        std::map<std::string, int> counts;
        for (const auto& field : fields) {
            auto name = escaped(field.name);
            auto key = field.name;
            for (auto& c : key)
                if (c >= 'A' && c <= 'Z')
                    c = static_cast<char>(c - 'A' + 'a');
            int occurrence = ++counts[key];
            int column = 0;
            for (auto cell : {side, QString::number(field.position), name,
                              QString::number(occurrence), decision(field)})
                table->setItem(row, column++, new QTableWidgetItem(cell));
            ++row;
        }
    };
    append("Request", record->request_fields);
    append("Response", record->response_fields);
    layout->addWidget(table, 2);

    auto* selected = label("fieldName", {});
    auto* evidence = label("fieldEvidence", {});
    auto* value = new QPlainTextEdit;
    value->setObjectName("fieldValue");
    value->setAccessibleName("Reviewed value");
    value->setReadOnly(true);
    value->setUndoRedoEnabled(false);
    value->setTabChangesFocus(true);
    value->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(value, 1);

    connect(
        table, &QTableWidget::currentCellChanged, dialog,
        [this, id, selected, evidence, value](int index) {
            value->clear();
            selected->clear();
            evidence->clear();
            const auto* entry = rows.lookup(id);
            if (!entry || index < 0)
                return;
            auto n = size_t(index);
            const auto request = entry->request_fields.size();
            if (n >= request + entry->response_fields.size())
                return;
            const auto& field =
                n < request ? entry->request_fields.at(n) : entry->response_fields.at(n - request);
            selected->setText("Reviewed name   ·   " + escaped(field.name));
            if (field.state == FieldState::missing)
                evidence->setText(
                    "Missing · position absent or reviewed name did not match exactly.");
            else if (!may_save_field_value(field.name))
                evidence->setText("Removed · value withheld by the saved-field policy.");
            else if (field.state != FieldState::present)
                evidence->setText("Removed · value withheld by the review. No value was retained.");
            else if (!QByteArrayView(field.value.data(), qsizetype(field.value.size()))
                          .isValidUtf8())
                evidence->setText("Kept · invalid UTF-8. Value cannot be displayed as text.");
            else {
                evidence->setText(
                    "Kept · saved UTF-8 text. Quotes and control escapes are for display only.");
                value->setPlainText("\"" + escaped(field.value) + "\"");
            }
        });
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    layout->addWidget(buttons);
    connect(&rows, &QAbstractItemModel::modelAboutToBeReset, dialog, [dialog] {
        dialog->hide();
        dialog->deleteLater();
    });
    if (origin == this)
        restoreFocusOnClose(dialog);
    else
        connect(dialog, &QDialog::finished, origin, [origin] {
            origin->window()->activateWindow();
            origin->setFocus();
        });
    table->setCurrentCell(initialRow, 0);
    dialog->open();
    table->scrollToItem(table->currentItem());
    dialog->activateWindow();
    table->setFocus();
}

namespace {
using namespace mapp;

QString sectionName(FieldSection section) {
    return section == FieldSection::request ? "Request" : "Response";
}

QString originLabel(const FieldRow& row, const std::optional<FieldOrigin>& origin) {
    if (!origin)
        return "Not selected";
    const auto position = QString::number(origin->position) + "  ·  ";
    if (origin->state == FieldState::missing)
        return position + "Missing";
    if (!may_save_field_value(row.name))
        return position + "Removed by policy";
    return position + (origin->state == FieldState::removed ? "Removed by review" : "Kept");
}

QString verdict(const Outcome& outcome) {
    switch (mapp::describe(outcome).conclusion) {
    case Conclusion::agree:
        return "Agree";
    case Conclusion::different:
        return "Different";
    default:
        return "Incomplete";
    }
}

class FieldResultsDialog final : public QDialog {
    // All occurrences of a name in one section share a rule. Excluding a group cannot
    // change the pairing of the other groups, so only their aggregate needs updating.
    using Key = std::pair<FieldSection, std::string>;
    const FieldComparison comparison;
    std::set<Key> ignored;
    QLabel* summary;
    QListWidget* omissions;
    QPushButton* toggle;

    bool excluded(const FieldRow& row) const {
        return ignored.contains({row.section, row.name});
    }

    void updateActions() {
        toggle->setEnabled(table->currentRow() >= 0);
        if (table->currentRow() < 0) {
            inspectA->setEnabled(false);
            inspectB->setEnabled(false);
            return;
        }
        const auto& row = current();
        inspectA->setEnabled(row.left.has_value());
        inspectB->setEnabled(row.right.has_value());
        toggle->setText(excluded(row) ? "Require this field" : "Ignore this field");
    }

    void refresh() {
        omissions->clear();
        std::vector<Outcome> required;
        int unavailable = 0;
        for (int i = 0; i < table->rowCount(); ++i) {
            const auto& row = comparison.rows.at(size_t(i));
            const bool omit = excluded(row);
            table->item(i, 5)->setText(omit ? "Ignored" : "Required");
            table->item(i, 6)->setText(omit ? "—" : verdict(row.outcome));
            if (!omit) {
                required.push_back(row.outcome);
                if (std::holds_alternative<Incomplete>(row.outcome))
                    ++unavailable;
            } else if (row.occurrence == 1) {
                auto* item =
                    new QListWidgetItem("Ignored by choice  ·  " + sectionName(row.section) +
                                            "  ·  " + escaped(row.name),
                                        omissions);
                item->setData(Qt::UserRole, i);
            }
        }
        omissions->setVisible(!ignored.empty());
        const auto combined = summarize(required);
        summary->setText(
            QString("%1  ·  Required occurrences %2  ·  Known differences %3  ·  Unavailable %4")
                .arg(verdict(combined.overall))
                .arg(required.size())
                .arg(combined.differences.size())
                .arg(unavailable));
        updateActions();
    }

  public:
    QTableWidget* table;
    QPushButton *inspectA, *inspectB;
    const FieldRow& current() const {
        return comparison.rows.at(size_t(table->currentRow()));
    }

    FieldResultsDialog(QWidget* owner, FieldComparison result, Identity a, Identity b)
        : QDialog(owner), comparison(std::move(result)) {
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName("fieldComparison");
        setWindowTitle("Compare saved fields");
        resize(950, 545);
        auto* layout = new QVBoxLayout(this);
        auto label = [&](QString name, QString text) {
            auto* view = new QLabel(text);
            view->setObjectName(name);
            view->setTextFormat(Qt::PlainText);
            view->setWordWrap(true);
            layout->addWidget(view);
            return view;
        };
        summary = label("fieldSummary", {});
        auto font = summary->font();
        font.setBold(true);
        summary->setFont(font);
        label("fieldRules", QString("HTTP fields v1  ·  r%1  ·  A #%2  /  B #%3\n"
                                    "Match names ignoring ASCII case within each section. Pair "
                                    "repeats in reviewed order. "
                                    "Compare saved strings exactly. Missing, removed or unpaired "
                                    "required positions make "
                                    "the comparison incomplete. Ignoring a name excludes all its "
                                    "repeats in this section.")
                                .arg(a.revision.number)
                                .arg(a.ordinal)
                                .arg(b.ordinal));
        table = new QTableWidget(int(comparison.rows.size()), 7);
        table->setObjectName("fieldResults");
        table->setAccessibleName("HTTP fields v1 comparisons by occurrence");
        table->setHorizontalHeaderLabels(
            {"Section", "Field", "Occurrence", QString("A #%1 position").arg(a.ordinal),
             QString("B #%1 position").arg(b.ordinal), "Rule", "Result"});
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setTabKeyNavigation(false);
        table->setShowGrid(false);
        table->setAlternatingRowColors(true);
        table->verticalHeader()->hide();
        table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        table->horizontalHeader()->setMinimumSectionSize(72);
        for (int i = 0; i < table->rowCount(); ++i) {
            const auto& row = comparison.rows.at(size_t(i));
            int column = 0;
            for (const auto& cell :
                 {sectionName(row.section), escaped(row.name), QString::number(row.occurrence),
                  originLabel(row, row.left), originLabel(row, row.right), QString(), QString()})
                table->setItem(i, column++, new QTableWidgetItem(cell));
        }
        layout->addWidget(table, 1);
        omissions = new QListWidget;
        omissions->setObjectName("ignoredFields");
        omissions->setAccessibleName("Fields ignored by choice");
        omissions->setMaximumHeight(80);
        layout->addWidget(omissions);
        auto reveal = [this](const QListWidgetItem* item) {
            if (!item)
                return;
            table->setCurrentCell(item->data(Qt::UserRole).toInt(), 1);
            table->setFocus();
        };
        connect(omissions, &QListWidget::itemActivated, this, reveal);
        for (auto key : {Qt::Key_Return, Qt::Key_Enter}) {
            auto* jump = new QShortcut(QKeySequence(key), omissions);
            jump->setContext(Qt::WidgetShortcut);
            connect(jump, &QShortcut::activated, this,
                    [this, reveal] { reveal(omissions->currentItem()); });
        }
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        inspectA = buttons->addButton("Inspect A   Ctrl+1", QDialogButtonBox::ActionRole);
        inspectB = buttons->addButton("Inspect B   Ctrl+2", QDialogButtonBox::ActionRole);
        connect(new QShortcut(QKeySequence("Ctrl+1"), this), &QShortcut::activated, inspectA,
                &QPushButton::click);
        connect(new QShortcut(QKeySequence("Ctrl+2"), this), &QShortcut::activated, inspectB,
                &QPushButton::click);
        toggle = buttons->addButton("Ignore this field", QDialogButtonBox::ActionRole);
        toggle->setObjectName("toggleFieldRule");
        // Enter on the omissions list should navigate to the result, never close the dialog.
        for (auto* button : buttons->findChildren<QPushButton*>()) {
            button->setFocusPolicy(Qt::StrongFocus);
            button->setAutoDefault(false);
        }
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(table, &QTableWidget::currentCellChanged, this, [this] { updateActions(); });
        connect(toggle, &QPushButton::clicked, this, [this] {
            const auto& row = current();
            const Key key{row.section, row.name};
            if (!ignored.erase(key))
                ignored.insert(key);
            refresh();
            table->setFocus();
        });
        table->setCurrentCell(0, 0);
        refresh();
    }
};
} // namespace

void Workspace::compareFields() {
    const auto* a = slotA ? rows.lookup(*slotA) : nullptr;
    const auto* b = slotB ? rows.lookup(*slotB) : nullptr;
    if (!a || !b || rows.snapshot().policy == "desktop-pair-v1") {
        statusBar()->showMessage("Assign two saved History records with reviewed fields.");
        return;
    }
    auto result = mapp::compare_fields({a->request_fields, a->response_fields},
                                       {b->request_fields, b->response_fields});
    if (result.rows.empty()) {
        statusBar()->showMessage(
            std::holds_alternative<mapp::InvalidRequest>(result.summary.overall)
                ? "Invalid saved field positions or names."
                : "Incomplete  ·  Neither record has reviewed field positions.");
        return;
    }
    auto* dialog = new FieldResultsDialog(this, std::move(result), *slotA, *slotB);
    auto inspect = [this, dialog](Identity id, bool left) {
        const auto& row = dialog->current();
        const auto& origin = left ? row.left : row.right;
        const auto* record = rows.lookup(id);
        if (!record || !origin)
            return;
        // The comparison is grouped by folded name. The inspector is in original
        // source order and includes only reviewed positions, which may be sparse.
        const bool request = row.section == mapp::FieldSection::request;
        const auto& fields = request ? record->request_fields : record->response_fields;
        const auto it = std::ranges::lower_bound(fields, origin->position, {}, &Field::position);
        if (it == fields.end() || it->position != origin->position)
            return;
        const size_t index =
            size_t(it - fields.begin()) + (request ? 0 : record->request_fields.size());
        inspectFieldAt(id, int(index), dialog->table);
    };
    connect(dialog->inspectA, &QPushButton::clicked, dialog,
            [inspect, id = *slotA] { inspect(id, true); });
    connect(dialog->inspectB, &QPushButton::clicked, dialog,
            [inspect, id = *slotB] { inspect(id, false); });
    connect(&rows, &QAbstractItemModel::modelAboutToBeReset, dialog, &QDialog::reject);
    restoreFocusOnClose(dialog);
    dialog->open();
    dialog->activateWindow();
    dialog->table->setFocus();
}
} // namespace desktop
