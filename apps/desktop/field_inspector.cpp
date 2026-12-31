#include "workspace.hpp"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QStatusBar>
#include <QStringDecoder>
#include <QTableWidget>
#include <QVBoxLayout>
#include <map>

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
    const auto id = *chosen;
    const auto* record = rows.lookup(id);
    if (!record || rows.snapshot().policy == "desktop-pair-v1" ||
        (record->request_fields.empty() && record->response_fields.empty())) {
        statusBar()->showMessage("No reviewed header positions for this record.");
        return;
    }

    auto* dialog = new QDialog(this);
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
    if (slotA == chosen)
        slotsForRecord << "Slot A";
    if (slotB == chosen)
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
    connect(dialog, &QDialog::finished, this, [this] {
        activateWindow();
        history->setFocus();
    });
    table->setCurrentCell(0, 0);
    dialog->open();
    dialog->activateWindow();
    table->setFocus();
}
} // namespace desktop
