#include "export_receipts.hpp"
#include "focus_delegate.hpp"
#include "workspace.hpp"
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QGridLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <utility>

namespace desktop {
namespace {
enum Column { timeUtc, format, revisionNumber, byteCount, digest };
}

std::optional<QJsonArray> ExportReceipts::decode(const QByteArray& data, const QString& owner) {
    const auto doc = QJsonDocument::fromJson(data);
    const auto object = doc.object();
    const auto events = object["receipts"].toArray();
    // Accept only our compact format. Never normalize a duplicate key or
    // silently discard an unknown field during a removal.
    if (doc.toJson(QJsonDocument::Compact) != data || object.size() != 3 ||
        object["version"].toInt() != 1 || object["project"].toString() != owner ||
        events.isEmpty() || events.size() > capacity)
        return {};
    static const QRegularExpression hex(R"(\A[0-9a-f]{64}\z)");
    for (const auto& event : events) {
        const auto row = event.toArray();
        if (row.size() != 5)
            return {};
        const auto stamp = row[timeUtc].toString();
        const auto time = QDateTime::fromString(stamp, Qt::ISODateWithMs);
        if (!time.isValid() || time.toUTC().toString(Qt::ISODateWithMs) != stamp ||
            (row[format].toString() != "Bundle" && row[format].toString() != "Summary") ||
            row[revisionNumber].toInteger() <= 0 || row[byteCount].toInt() <= 0 ||
            !hex.match(row[digest].toString()).hasMatch())
            return {};
    }
    return events;
}

ExportReceipts::ExportReceipts(const Preferences& preferences, const std::string& project)
    : path(preferences.receiptPath(project)), owner(QString::fromStdString(project)),
      original(readProjectStore(path)) {
    if (original && !original->isEmpty()) {
        if (const auto parsed = decode(*original, owner))
            rows = *parsed;
        else
            original.reset();
    }
}

bool ExportReceipts::save(QJsonArray next) {
    const auto data =
        next.isEmpty()
            ? QByteArray{}
            : QJsonDocument(QJsonObject{{"version", 1}, {"project", owner}, {"receipts", next}})
                  .toJson(QJsonDocument::Compact);
    if (!original || !replaceProjectStore(path, *original, data))
        return false;
    original = data;
    rows = std::move(next);
    return true;
}

bool ExportReceipts::record(qint64 revision, bool summary, const QByteArray& output) {
    if (!hasRoom() || revision <= 0 || output.isEmpty())
        return false;
    auto next = rows;
    const auto sha = QCryptographicHash::hash(output, QCryptographicHash::Sha256).toHex();
    next.prepend(QJsonArray{QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs),
                            summary ? "Summary" : "Bundle", revision, qint64(output.size()),
                            QString::fromLatin1(sha)});
    return save(std::move(next));
}

bool ExportReceipts::remove(int index) {
    if (index < 0 || index >= rows.size())
        return false;
    auto next = rows;
    next.removeAt(index);
    return save(std::move(next));
}

namespace {
QLabel* label(const QString& text, bool strong = false) {
    auto* item = new QLabel(text);
    item->setTextFormat(Qt::PlainText);
    auto font = item->font();
    font.setBold(strong);
    item->setFont(font);
    return item;
}

class ReceiptDialog final : public QDialog {
    ExportReceipts book;
    QTreeWidget* history = new QTreeWidget;
    QWidget* details = new QWidget;
    QLabel* state = label({});
    QLabel* fingerprint = label({});
    QCheckBox* confirm = new QCheckBox("Remove &only this receipt. External copies may remain.");
    QPushButton* remove = new QPushButton("&Remove receipt");
    const bool readOnly;

    void inspect() {
        confirm->setChecked(false);
        const auto index = history->indexOfTopLevelItem(history->currentItem());
        const auto& events = book.entries();
        const bool selected = index >= 0 && index < events.size();
        details->setVisible(selected);
        confirm->setEnabled(selected && !readOnly);
        remove->setEnabled(false);
        fingerprint->setText(selected ? "SHA-256  " + events[index].toArray()[digest].toString()
                                      : QString{});
        if (!book.available())
            state->setText("Cannot read local receipts. Check Storage and retention.");
        else if (!selected)
            state->setText("No local receipts. Files outside this project may still exist.");
        else if (readOnly)
            state->setText("Read-only view. Open for editing to remove a receipt.");
        else
            state->setText(QString("%1 local  ·  Latest write first").arg(events.size()));
    }

    void forget() {
        if (!isVisible() || readOnly || !confirm->isChecked())
            return;
        auto* current = history->currentItem();
        const auto index = history->indexOfTopLevelItem(current);
        if (!book.remove(index)) {
            confirm->setChecked(false);
            state->setText("Removal failed. Check access and reopen this view.");
            return;
        }
        delete history->takeTopLevelItem(index);
        if (history->topLevelItemCount())
            history->setCurrentItem(
                history->topLevelItem(qMin(index, history->topLevelItemCount() - 1)));
        inspect();
        history->setFocus();
    }

  public:
    ReceiptDialog(Workspace& parent, const Preferences& prefs, const mapp::Project& project)
        : QDialog(&parent), book(prefs, project.id()), readOnly(project.read_only()) {
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName("exportReceipts");
        setWindowTitle("Export receipts");
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(20, 18, 20, 16);
        layout->setSpacing(12);
        auto* top = new QHBoxLayout;
        top->addWidget(label("Export receipts  ·  Lines v1", true));
        state->setObjectName("receiptState");
        top->addWidget(state, 1, Qt::AlignRight);
        layout->addLayout(top);
        history->setAccessibleName("Local exports");
        history->setItemDelegate(new FocusDelegate(history));
        history->setRootIsDecorated(false);
        history->setUniformRowHeights(true);
        history->setAlternatingRowColors(true);
        history->setHeaderLabels({"Exported (UTC)", "Format", "Revision", "Bytes"});
        history->header()->setSectionResizeMode(QHeaderView::Stretch);
        history->header()->setSectionResizeMode(0, QHeaderView::Fixed);
        history->header()->setMinimumHeight(history->fontMetrics().height() + 12);
        auto mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        mono.setStyleHint(QFont::Monospace);
        mono.setFixedPitch(true);
        const QFontMetrics metrics(mono);
        history->setColumnWidth(0, metrics.horizontalAdvance("2000-09-10 10:00:00.000") + 32);
        for (const auto& event : book.entries()) {
            const auto row = event.toArray();
            auto* item = new QTreeWidgetItem(
                history,
                {row[timeUtc].toString().left(23).replace('T', ' '), row[format].toString(),
                 "r" + QString::number(row[revisionNumber].toInteger()),
                 QString::number(row[byteCount].toInt())});
            for (int i : {0, 2, 3})
                item->setFont(i, mono);
            item->setSizeHint(0, QSize(history->columnWidth(0), metrics.height() + 12));
            item->setTextAlignment(3, Qt::AlignRight | Qt::AlignVCenter);
        }
        history->headerItem()->setTextAlignment(3, Qt::AlignRight | Qt::AlignVCenter);
        layout->addWidget(history, 1);
        fingerprint->setFont(mono);
        fingerprint->setObjectName("receiptDigest");
        fingerprint->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                             Qt::TextSelectableByKeyboard);
        auto* facts = new QGridLayout(details);
        facts->setContentsMargins(0, 0, 0, 0);
        facts->addWidget(fingerprint, 0, 0, 1, 2);
        facts->setColumnStretch(1, 1);
        facts->setHorizontalSpacing(24);
        auto fact = [&](int row, QString name, QString source) {
            facts->addWidget(label(name, true), row, 0);
            facts->addWidget(label(source), row, 1);
        };
        fact(1, "Exported", "The local receipt records a completed file write.");
        fact(2, "Access ended", "Unknown. MAPP manages no links.");
        fact(3, "Disposal reported", "Unknown. MAPP collects no recipient reports.");
        fact(4, "Whereabouts unknown", "MAPP does not track files after export.");
        layout->addWidget(details);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        buttons->addButton(remove, QDialogButtonBox::DestructiveRole);
        remove->setAutoDefault(false);
        remove->setObjectName("removeReceipt");
        confirm->setObjectName("confirmReceipt");
        auto* footer = new QHBoxLayout;
        footer->addWidget(confirm, 1);
        footer->addWidget(buttons);
        layout->addLayout(footer);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(history, &QTreeWidget::currentItemChanged, this, &ReceiptDialog::inspect);
        connect(confirm, &QCheckBox::toggled, remove, &QPushButton::setEnabled);
        connect(remove, &QPushButton::clicked, this, &ReceiptDialog::forget);
        history->setCurrentItem(history->topLevelItem(0));
        inspect();
        history->setFocus();
        resize(720, 415);
    }
};
} // namespace

void Workspace::showReceipts() {
    if (!project)
        return;
    auto* dialog = new ReceiptDialog(*this, preferences, *project);
    connect(this, &Workspace::sourceChanging, dialog, &QDialog::reject);
    restoreFocusOnClose(dialog);
    dialog->open();
}
} // namespace desktop
