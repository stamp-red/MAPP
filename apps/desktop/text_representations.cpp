#include "mapp/utf8.hpp"
#include "workspace.hpp"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QStatusBar>
#include <QStringDecoder>
#include <QStyledItemDelegate>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace desktop {
namespace {
constexpr size_t maxBytes = 4096;

struct Unit {
    size_t width;
    QString glyph, text, escape, code, meaning;
    bool invalid = false;
};

Unit readUnit(std::string_view input, bool latin1, const QString& ending) {
    // One source range per line break even when its displayed width changes.
    if (input.front() == '\r' || input.front() == '\n') {
        const QString saved = input.starts_with("\r\n") ? "CRLF"
                              : input.front() == '\r'   ? "CR"
                                                        : "LF";
        const auto display = ending.isEmpty() ? saved : ending;
        return {saved == "CRLF" ? 2u : 1u,
                display,
                "\n",
                display == "CRLF" ? "\\r\\n"
                : display == "CR" ? "\\r"
                                  : "\\n",
                display == "CRLF" ? "U+000D U+000A"
                : display == "CR" ? "U+000D"
                                  : "U+000A",
                display == saved ? "Line ending" : saved + " → " + display};
    }

    const size_t width = latin1 ? 1 : mapp::scalar_width(input);
    if (!width) {
        // Never skip the start of the next valid scalar. Preserve each bad byte in escapes.
        const auto hex = QByteArray(input.data(), 1).toHex().toUpper();
        return {1,   "�", "�", "\\x" + QString::fromLatin1(hex), "—", "Invalid UTF-8 · replacement",
                true};
    }
    QStringDecoder decode(latin1 ? QStringDecoder::Latin1 : QStringDecoder::Utf8,
                          QStringConverter::Flag::Stateless |
                              QStringConverter::Flag::ConvertInitialBom);
    const QString text = decode(QByteArrayView(input.data(), qsizetype(width)));
    const auto cp = text.toUcs4().first();
    const auto hex = QString::number(uint(cp), 16).rightJustified(4, '0').toUpper();
    const QString escape = cp == '\\'              ? "\\\\"
                           : cp == '\t'            ? "\\t"
                           : cp >= 32 && cp <= 126 ? text
                           : cp <= 0xffff          ? "\\u" + hex
                                                   : "\\U" + hex.rightJustified(8, '0');
    // Keep controls, directional marks and Qt's special document separators visible.
    const bool visible = QChar::isPrint(cp) && cp != 0xa0 && cp != 0x2028 && cp != 0x2029;
    const QString glyph = cp == ' '      ? "Space"
                          : cp == '\t'   ? "Tab"
                          : cp == 0xfeff ? "BOM"
                          : visible      ? text
                                         : "·";
    return {width,
            glyph,
            visible ? text : escape,
            escape,
            "U+" + hex,
            cp == 0xfffd ? "Literal U+FFFD" : visible ? "Decoded" : "Shown as escape"};
}

class Divider final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        return QStyledItemDelegate::sizeHint(option, index) + QSize(0, 9);
    }
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        QStyledItemDelegate::paint(painter, option, index);
        const auto& rect = option.rect;
        if (option.state & QStyle::State_Selected) {
            if (index.column() == 0)
                painter->fillRect(rect.left(), rect.top(), 3, rect.height(),
                                  option.palette.highlightedText());
        } else {
            auto line = option.palette.text().color();
            line.setAlpha(25);
            painter->fillRect(rect.left(), rect.bottom(), rect.width(), 1, line);
        }
    }
};

class TextDialog final : public QDialog {
    QComboBox *encoding = new QComboBox, *endings = new QComboBox;
    QTreeWidget* table = new QTreeWidget;
    QPlainTextEdit *text = new QPlainTextEdit, *escapes = new QPlainTextEdit;
    QLabel* status = new QLabel;
    QPushButton* next = new QPushButton("Next invalid  ·  F3");
    std::string source;
    QList<int> invalid;

    void nextInvalid() {
        if (invalid.isEmpty())
            return;
        const int pos = table->indexOfTopLevelItem(table->currentItem());
        int target = invalid.first();
        for (int index : invalid)
            if (index > pos) {
                target = index;
                break;
            }
        table->setCurrentItem(table->topLevelItem(target));
        table->setFocus();
    }

    static void select(QPlainTextEdit* view, QPoint span) {
        auto cursor = view->textCursor();
        cursor.setPosition(span.x());
        cursor.setPosition(span.y(), QTextCursor::KeepAnchor);
        view->setTextCursor(cursor);
        view->ensureCursorVisible();
    }

    void render() {
        const int pos =
            table->currentItem() ? table->currentItem()->data(0, Qt::UserRole).toInt() : 0;
        table->clear();
        invalid.clear();
        QString plain, escaped;
        QTreeWidgetItem* selected = nullptr;
        const bool latin1 = encoding->currentIndex() == 1;
        const auto ending = endings->currentData().toString();
        std::string_view remaining(source);
        while (!remaining.empty()) {
            const auto part = readUnit(remaining, latin1, ending);
            const int offset = int(source.size() - remaining.size());
            const auto bytes =
                QByteArray(remaining.data(), qsizetype(part.width)).toHex(' ').toUpper();
            auto* item =
                new QTreeWidgetItem(table, {QString::number(offset), QString::fromLatin1(bytes),
                                            part.glyph, part.escape, part.code, part.meaning});
            if (offset <= pos)
                selected = item;
            if (part.invalid)
                invalid.append(table->topLevelItemCount() - 1);
            item->setTextAlignment(0, Qt::AlignCenter);
            item->setData(0, Qt::UserRole, offset);
            // The preview cursors use half-open UTF-16 ranges, independent of byte offsets.
            item->setData(1, Qt::UserRole,
                          QPoint(int(plain.size()), int(plain.size() + part.text.size())));
            item->setData(2, Qt::UserRole,
                          QPoint(int(escaped.size()), int(escaped.size() + part.escape.size())));
            plain += part.text;
            escaped += part.escape;
            remaining.remove_prefix(part.width);
        }
        text->setPlainText(plain);
        escapes->setPlainText(escaped);
        table->setCurrentItem(selected);
        next->setVisible(!invalid.isEmpty());
        if (!invalid.isEmpty())
            status->setText(
                QString("Invalid UTF-8 at byte %1  ·  %2 shown as � in text and \\xNN in escapes.")
                    .arg(table->topLevelItem(invalid.first())->text(0),
                         invalid.size() == 1 ? "1 byte" : QString("%1 bytes").arg(invalid.size())));
        else if (source.empty())
            status->setText("Empty input  ·  No bytes to display.");
        else
            status->setText("Offsets start at zero. Display changes leave the source unchanged.");
    }

  public:
    TextDialog(QWidget* owner, const Record& row, const Identity& id) : QDialog(owner) {
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName("textRepresentations");
        setWindowTitle("Text representations");
        resize(850, 492);
        auto* layout = new QVBoxLayout(this);
        auto* header = new QHBoxLayout;
        layout->addLayout(header);
        auto bold = font();
        bold.setBold(true);
        auto* heading =
            new QLabel(QString("Record #%1   ·   r%2").arg(id.ordinal).arg(id.revision.number));
        heading->setFont(bold);
        header->addWidget(heading);
        auto* origin = new QLabel;
        origin->setObjectName("textOrigin");
        header->addWidget(origin);
        header->addStretch();
        auto option = [&](QString title, QComboBox* choice, QString name) {
            auto* label = new QLabel(title);
            label->setBuddy(choice);
            header->addWidget(label);
            choice->setObjectName(name);
            choice->setAccessibleName(title.remove('&'));
            header->addWidget(choice);
        };
        option("&Encoding", encoding, "textEncoding");
        encoding->addItems({"UTF-8", "ISO-8859-1"});
        option("&Line endings", endings, "textEndings");
        endings->addItem("Preserve");
        for (const auto* ending : {"LF", "CRLF", "CR"})
            endings->addItem(ending, ending);

        auto fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        fixed.setStyleHint(QFont::Monospace);
        fixed.setFixedPitch(true);
        table->setObjectName("textOffsets");
        table->setAccessibleName("Source byte offsets and derived characters");
        table->setHeaderLabels(
            {"Offset", "Source bytes", "Text", "Escape", "Code point", "Interpretation"});
        table->headerItem()->setTextAlignment(0, Qt::AlignCenter);
        table->setRootIsDecorated(false);
        table->setUniformRowHeights(true);
        table->setAllColumnsShowFocus(true);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setItemDelegate(new Divider(table));
        table->setFont(fixed);
        table->header()->setFont(bold);
        table->header()->setMinimumHeight(fontMetrics().height() + 10);
        table->header()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        table->header()->setSectionsMovable(false);
        table->setColumnWidth(0, 78);
        table->setColumnWidth(1, 144);
        table->setColumnWidth(2, 84);
        table->setColumnWidth(3, 132);
        table->setColumnWidth(4, 152);
        table->setColumnWidth(
            5, table->fontMetrics().horizontalAdvance("Invalid UTF-8 · replacement") + 16);
        layout->addWidget(table, 3);

        auto* panels = new QHBoxLayout;
        layout->addLayout(panels, 1);
        auto panel = [&](QPlainTextEdit* field, QString title, QString name) {
            auto* column = new QVBoxLayout;
            panels->addLayout(column);
            auto* label = new QLabel(title);
            label->setFont(bold);
            label->setBuddy(field);
            column->addWidget(label);
            field->setObjectName(name);
            field->setAccessibleName(title);
            field->setFont(fixed);
            field->setReadOnly(true);
            field->setUndoRedoEnabled(false);
            field->setTabChangesFocus(true);
            field->document()->setDocumentMargin(9);
            column->addWidget(field);
        };
        panel(text, "Derived text", "textPreview");
        panel(escapes, "Derived escapes", "textEscapes");
        auto* footer = new QHBoxLayout;
        layout->addLayout(footer);
        status->setObjectName("textStatus");
        status->setWordWrap(true);
        status->setTextFormat(Qt::PlainText);
        footer->addWidget(status, 1);
        next->hide();
        next->setAutoDefault(false);
        footer->addWidget(next);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        buttons->button(QDialogButtonBox::Close)->setAutoDefault(false);
        footer->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(next, &QPushButton::clicked, this, &TextDialog::nextInvalid);
        connect(table, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
            if (item) {
                select(text, item->data(1, Qt::UserRole).toPoint());
                select(escapes, item->data(2, Qt::UserRole).toPoint());
            }
        });
        new QShortcut(Qt::Key_F3, this, [this] { nextInvalid(); });
        new QShortcut(Qt::CTRL | Qt::Key_1, this, [this] { table->setFocus(); });
        new QShortcut(Qt::CTRL | Qt::Key_2, this, [this] { text->setFocus(); });
        new QShortcut(Qt::CTRL | Qt::Key_3, this, [this] { escapes->setFocus(); });
        table->setFocus();

        using enum mapp::har::BodyRepresentation;
        encoding->setEnabled(false);
        endings->setEnabled(false);
        const auto representation = row.representation();
        if (representation == unavailable) {
            status->setText(row.body == mapp::har::BodyState::present
                                ? "Unknown or unsupported media type."
                                : availability(row) +
                                      "   ·   No complete approved text to display.");
            return;
        }
        // Saved text has its own byte coordinates. Never infer original octets from it.
        const auto bytes = row.original_bytes().value_or(std::string_view(row.text));
        const QString kind = representation == preserved_bytes   ? "Preserved bytes"
                             : representation == derived_display ? "Derived display only"
                                                                 : "Saved text only";
        origin->setText(QString("   %1   ·   %2 bytes").arg(kind).arg(bytes.size()));
        if (bytes.size() > maxBytes) {
            status->setText("Input exceeds the 4 KiB scratch limit. No partial preview.");
            return;
        }
        source = bytes;
        encoding->setEnabled(true);
        endings->setEnabled(true);
        connect(encoding, &QComboBox::currentIndexChanged, this, &TextDialog::render);
        connect(endings, &QComboBox::currentIndexChanged, this, &TextDialog::render);
        render();
    }
};
} // namespace

void Workspace::inspectText() {
    const auto* row = chosen && rows.position(*chosen) >= 0 ? rows.lookup(*chosen) : nullptr;
    if (!row) {
        statusBar()->showMessage("Select a visible History occurrence first.");
        return;
    }
    auto* dialog = new TextDialog(this, *row, *chosen);
    restoreFocusOnClose(dialog);
    connect(&rows, &QAbstractItemModel::modelAboutToBeReset, dialog, &QDialog::reject);
    dialog->open();
    dialog->activateWindow();
}
} // namespace desktop
