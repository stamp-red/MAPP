#include "mapp/profiles.hpp"
#include "workspace.hpp"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStringDecoder>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QXmlStreamReader>

namespace desktop {
namespace {
constexpr size_t maxBytes = 64 * 1024;
constexpr int maxItems = 2048;
constexpr int maxPath = 4096;
enum Format { plain, json, xml };
struct Fallback {
    QString reason;
};

// Keep controls, line separators and literal escapes distinct in single-line cells.
QString escaped(QStringView value) {
    QString text;
    for (QChar c : value) {
        if (c == '\\')
            text += "\\\\";
        else if (c.category() == QChar::Other_Control || c.category() == QChar::Other_Format ||
                 c.category() == QChar::Separator_Line ||
                 c.category() == QChar::Separator_Paragraph || c.unicode() == 0xa0)
            text += QString("\\u%1").arg(unsigned(c.unicode()), 4, 16, QChar('0'));
        else
            text += c;
    }
    return text;
}

QString jsonError(mapp::ProfileError error) {
    using enum mapp::ProfileError;
    switch (error) {
    case duplicate_key:
        return "Duplicate JSON object key after decoding.";
    case unsupported_number:
        return "JSON values v1 requires signed 64-bit integers without fractions or exponents.";
    case limit:
        return "JSON nesting exceeds depth 32.";
    case invalid_text:
        return "Invalid UTF-8.";
    default:
        return "Expected one complete JSON value.";
    }
}

class RowDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        return QStyledItemDelegate::sizeHint(option, index) + QSize(0, 9);
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        QStyledItemDelegate::paint(painter, option, index);
        if (index.column() == 0 && (option.state & QStyle::State_Selected))
            painter->fillRect(option.rect.left() - 3, option.rect.top(), 2, option.rect.height(),
                              option.palette.highlightedText());
    }
};

class Outline final : public QTreeWidget {
    QHash<QString, QTreeWidgetItem*> paths;

    QTreeWidgetItem* add(QTreeWidgetItem* parent, const QString& step, const QString& name,
                         const QString& value, const QString& kind) {
        if (paths.size() >= maxItems)
            throw Fallback{QString("More than %1 display rows.").arg(maxItems)};
        auto path = parent->data(0, Qt::UserRole).toString() + step;
        if (path.size() > maxPath)
            throw Fallback{QString("Path exceeds %1 UTF-16 units.").arg(maxPath)};
        auto* item = new QTreeWidgetItem(parent, {name, value, kind});
        item->setData(0, Qt::UserRole, path);
        paths.insert(path, item);
        return item;
    }

    void appendJson(QTreeWidgetItem* parent, const mapp::JsonDisplay& node) {
        auto step = QString::fromStdString(node.step);
        auto name = step.startsWith("[\"") ? step.mid(2, step.size() - 4) : step;
        auto value = QString::fromStdString(node.value);
        QString kind;
        if (value == "{}" || value == "[]") {
            kind = value == "{}" ? "Object" : "Array";
            value = QString("%1   ·   %2").arg(value).arg(node.children.size());
        } else if (value.startsWith('"'))
            kind = "String";
        else if (value == "true" || value == "false")
            kind = "Boolean";
        else
            kind = value == "null" ? "Null" : "Integer";
        auto* item = add(parent, step, name.isEmpty() ? QString("\"\"") : name, value, kind);
        for (const auto& child : node.children)
            appendJson(item, child);
    }

    void appendLines(QStringView text) {
        int line = 1;
        while (!text.isEmpty()) {
            qsizetype i = 0;
            while (i < text.size() && text.at(i) != '\r' && text.at(i) != '\n')
                ++i;
            const auto part = text.left(i);
            text = text.sliced(i);
            QString ending = "No ending";
            if (!text.isEmpty()) {
                const bool pair = text.startsWith(u"\r\n");
                ending = pair ? "CRLF" : text.front() == '\r' ? "CR" : "LF";
                text = text.sliced(pair ? 2 : 1);
            }
            add(invisibleRootItem(), QString("line[%1]").arg(line), QString("Line %1").arg(line),
                escaped(part), ending);
            ++line;
        }
    }

    void appendXml(const QString& text) {
        // Only Unicode already held in memory. Reject DTDs before the reader sees
        // any declaration. No entity resolver, URL handler or stylesheet engine.
        if (text.contains("<!DOCTYPE"))
            throw Fallback{"XML document type declarations are disabled. No references resolved."};
        QXmlStreamReader reader(text);
        reader.setEntityExpansionLimit(0);
        auto* parent = invisibleRootItem();
        QList<QHash<QString, int>> counts(1);
        auto child = [&](const QString& name, const QString& value, const QString& kind) {
            const int ordinal = ++counts.back()[name];
            const auto step = "/" + name + "[" + QString::number(ordinal) + "]";
            return add(parent, step, name, value, kind);
        };
        while (!reader.atEnd()) {
            switch (reader.readNext()) {
            case QXmlStreamReader::StartElement:
                if (counts.size() > 33)
                    throw Fallback{"XML nesting exceeds depth 32."};
                parent = child(reader.qualifiedName().toString(), {}, "Element");
                counts.emplaceBack();
                for (const auto& ns : reader.namespaceDeclarations()) {
                    auto name = QString("xmlns");
                    if (!ns.prefix().isEmpty())
                        name += ":" + ns.prefix().toString();
                    add(parent, "/@" + name, name, escaped(ns.namespaceUri()), "Namespace");
                }
                for (const auto& attribute : reader.attributes()) {
                    const auto name = attribute.qualifiedName().toString();
                    add(parent, "/@" + name, name, escaped(attribute.value()), "Attribute");
                }
                break;
            case QXmlStreamReader::EndElement:
                parent = parent->parent() ? parent->parent() : invisibleRootItem();
                counts.removeLast();
                break;
            case QXmlStreamReader::Characters:
                child("text()", escaped(reader.text()), reader.isCDATA() ? "CDATA" : "Text");
                break;
            case QXmlStreamReader::Comment:
                child("comment()", escaped(reader.text()), "Comment");
                break;
            case QXmlStreamReader::ProcessingInstruction:
                child("instruction()",
                      escaped(reader.processingInstructionTarget()) + " " +
                          escaped(reader.processingInstructionData()),
                      "Instruction");
                break;
            case QXmlStreamReader::DTD:
            case QXmlStreamReader::EntityReference:
                throw Fallback{"XML declarations and unresolved entities are disabled."};
            default:
                break;
            }
        }
        if (reader.hasError())
            throw Fallback{QString("Invalid XML at line %1, column %2.")
                               .arg(reader.lineNumber())
                               .arg(reader.columnNumber())};
    }

  public:
    void resetOutline() {
        paths.clear();
        clear();
    }

    void populate(int format, const QString& text, const std::string& original) {
        resetOutline();
        if (format == json) {
            const auto result = mapp::display_json(original);
            if (const auto* error = std::get_if<mapp::ProfileError>(&result))
                throw Fallback{jsonError(*error)};
            appendJson(invisibleRootItem(), std::get<mapp::JsonDisplay>(result));
        } else if (format == xml)
            appendXml(text);
        else
            appendLines(text);
        expandToDepth(1);
        setCurrentItem(topLevelItem(0));
    }

    bool jump(const QString& path) {
        auto* item = paths.value(path);
        if (!item)
            return false;
        for (auto* parent = item->parent(); parent; parent = parent->parent())
            parent->setExpanded(true);
        setCurrentItem(item);
        scrollToItem(item);
        setFocus();
        return true;
    }
};

class DocumentDialog final : public QDialog {
    QTabBar* tabs = new QTabBar;
    QComboBox* format = new QComboBox;
    QStackedWidget* pages = new QStackedWidget;
    QPlainTextEdit* source = new QPlainTextEdit;
    Outline* outline = new Outline;
    QPlainTextEdit* value = new QPlainTextEdit;
    QLineEdit* path = new QLineEdit;
    QLabel* status = new QLabel;
    QString text;
    std::string original;

    void unavailable(const QString& reason) {
        tabs->setCurrentIndex(0);
        tabs->setTabEnabled(1, false);
        outline->resetOutline();
        if (!format->isEnabled())
            source->setPlaceholderText("No document preview");
        status->setText(reason);
    }
    void describe() {
        status->setText(tabs->currentIndex() == 0
                            ? "Saved text   ·   Line endings normalized on screen"
                        : format->currentIndex() == json
                            ? "Derived   ·   JSON values v1   ·   Keys sorted by decoded name"
                        : format->currentIndex() == xml
                            ? "Derived   ·   XML   ·   External references are inactive"
                            : "Derived   ·   Plain text   ·   Line endings shown separately");
    }
    void render() {
        path->clear();
        value->clear();
        try {
            outline->populate(format->currentIndex(), text, original);
        } catch (const Fallback& error) {
            unavailable("Source only   ·   " + error.reason);
            return;
        }
        tabs->setTabEnabled(1, true);
        tabs->setCurrentIndex(1);
        describe();
    }

  public:
    DocumentDialog(QWidget* owner, const Record& row, const Identity& id) : QDialog(owner) {
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName("document");
        setWindowTitle("Inspect document");
        resize(820, 526);
        auto* layout = new QVBoxLayout(this);
        auto* header = new QHBoxLayout;
        layout->addLayout(header);
        auto* heading =
            new QLabel(QString("Record #%1   ·   r%2").arg(id.ordinal).arg(id.revision.number));
        auto bold = heading->font();
        bold.setBold(true);
        bold.setPointSizeF(QFontInfo(bold).pointSizeF() * 1.15);
        heading->setFont(bold);
        header->addWidget(heading);
        const bool isJson = row.media_type == mapp::har::MediaType::application_json;
        const bool isText = row.media_type == mapp::har::MediaType::text_plain;
        if (row.body == mapp::har::BodyState::present && (isJson || isText)) {
            auto* media = new QLabel(QString("    %1   ·   %2 bytes")
                                         .arg(isJson ? "application/json" : "text/plain")
                                         .arg(row.text.size()));
            media->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            header->addWidget(media);
        }
        header->addStretch();
        auto* as = new QLabel("Display &as");
        as->setBuddy(format);
        header->addWidget(as);
        format->setObjectName("documentFormat");
        format->setAccessibleName("Display as");
        format->addItems({"Plain text", "JSON", "XML"});
        format->setCurrentIndex(isJson ? json : plain);
        format->setEnabled(false);
        header->addWidget(format);
        tabs->setObjectName("documentTabs");
        tabs->setAccessibleName("Document view");
        tabs->setDocumentMode(true);
        tabs->setExpanding(false);
        tabs->addTab("&Source");
        tabs->addTab("&Formatted");
        layout->addWidget(tabs);
        layout->addWidget(pages, 1);
        pages->addWidget(source);
        auto* formatted = new QWidget;
        auto* body = new QVBoxLayout(formatted);
        body->setContentsMargins(0, 0, 0, 0);
        pages->addWidget(formatted);

        auto fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        fixed.setStyleHint(QFont::Monospace);
        fixed.setFixedPitch(true);
        auto* tools = new QHBoxLayout;
        body->addLayout(tools);
        auto* label = new QLabel("&Path");
        label->setBuddy(path);
        tools->addWidget(label);
        path->setAccessibleName("Document path");
        path->setObjectName("documentPath");
        path->setMaxLength(maxPath + 1);
        path->setFont(fixed);
        tools->addWidget(path, 1);
        auto* go = new QPushButton("Go");
        auto* fold = new QPushButton("Fold all");
        auto* expand = new QPushButton("Expand all");
        for (auto* button : {go, fold, expand}) {
            button->setFocusPolicy(Qt::StrongFocus);
            button->setAutoDefault(false);
            tools->addWidget(button);
        }
        connect(fold, &QPushButton::clicked, outline, &QTreeView::collapseAll);
        connect(expand, &QPushButton::clicked, outline, &QTreeView::expandAll);
        for (auto key : {Qt::Key_Return, Qt::Key_Enter})
            new QShortcut(key, path, [go] { go->click(); }, Qt::WidgetShortcut);
        connect(go, &QPushButton::clicked, this, [this] {
            if (outline->jump(path->text()))
                describe();
            else {
                status->setText("Path not found. Enter the complete path including its root.");
                path->setFocus();
                path->selectAll();
            }
        });
        new QShortcut(Qt::CTRL | Qt::Key_L, formatted, [this] {
            path->setFocus();
            path->selectAll();
        });

        outline->setObjectName("documentOutline");
        outline->setAccessibleName("Formatted document");
        outline->setHeaderLabels({"Field", "Value", "Kind"});
        outline->setItemDelegate(new RowDelegate(outline));
        outline->setFont(fixed);
        auto columnFont = font();
        columnFont.setBold(true);
        outline->header()->setFont(columnFont);
        outline->header()->setMinimumHeight(fontMetrics().height() + 10);
        outline->header()->setStretchLastSection(false);
        outline->header()->setSectionResizeMode(1, QHeaderView::Stretch);
        outline->setColumnWidth(0, 300);
        outline->setColumnWidth(2, 128);
        outline->setAlternatingRowColors(true);
        outline->setUniformRowHeights(true);
        outline->setEditTriggers(QAbstractItemView::NoEditTriggers);
        outline->setIndentation(18);
        body->addWidget(outline, 1);

        source->setObjectName("documentSource");
        source->setAccessibleName("Saved document text");
        source->setLineWrapMode(QPlainTextEdit::NoWrap);
        value->setObjectName("documentValue");
        value->setAccessibleName("Selected display value");
        auto* selectedLabel = new QLabel("Selected value");
        selectedLabel->setFont(columnFont);
        body->addWidget(selectedLabel);
        value->setMaximumHeight(value->fontMetrics().lineSpacing() * 3 + 16);
        body->addWidget(value);
        for (auto* field : {source, value}) {
            field->setReadOnly(true);
            field->setUndoRedoEnabled(false);
            field->setTabChangesFocus(true);
            field->setFont(fixed);
            field->document()->setDocumentMargin(8);
        }
        auto* footer = new QHBoxLayout;
        layout->addLayout(footer);
        status->setObjectName("documentStatus");
        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        footer->addWidget(status, 1);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        buttons->button(QDialogButtonBox::Close)->setAutoDefault(false);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        footer->addWidget(buttons);
        connect(tabs, &QTabBar::currentChanged, this, [this](int index) {
            pages->setCurrentIndex(index);
            describe();
        });
        connect(outline, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
            path->setText(item ? item->data(0, Qt::UserRole).toString() : QString());
            value->setPlainText(item ? item->text(1) : QString());
            if (item)
                describe();
        });
        new QShortcut(Qt::CTRL | Qt::Key_1, this, [this] {
            tabs->setCurrentIndex(0);
            source->setFocus();
        });
        new QShortcut(Qt::CTRL | Qt::Key_2, this, [this] {
            if (tabs->isTabEnabled(1)) {
                tabs->setCurrentIndex(1);
                outline->setFocus();
            }
        });

        if (row.body != mapp::har::BodyState::present)
            unavailable(availability(row) + "   ·   No complete approved text to display.");
        else if (!isJson && !isText)
            unavailable("Unknown or unsupported media type. Content was not opened.");
        else if (row.text.size() > maxBytes)
            unavailable("Document exceeds the 64 KiB display limit.");
        else {
            QStringDecoder decode(QStringDecoder::Utf8,
                                  QStringConverter::Flag::Stateless |
                                      QStringConverter::Flag::ConvertInitialBom);
            text = decode(QByteArrayView(row.text.data(), qsizetype(row.text.size())));
            if (decode.hasError())
                unavailable("Invalid UTF-8. Content was not opened.");
            else {
                source->setPlainText(text);
                original = row.text;
                format->setEnabled(true);
                connect(format, &QComboBox::currentIndexChanged, this, &DocumentDialog::render);
                render();
            }
        }
        if (pages->currentIndex())
            outline->setFocus();
        else
            source->setFocus();
    }
};
} // namespace

void Workspace::inspectDocument() {
    const auto* row = chosen && rows.position(*chosen) >= 0 ? rows.lookup(*chosen) : nullptr;
    if (!row) {
        statusBar()->showMessage("Select a visible History occurrence first.");
        return;
    }
    auto* dialog = new DocumentDialog(this, *row, *chosen);
    restoreFocusOnClose(dialog);
    connect(&rows, &QAbstractItemModel::modelAboutToBeReset, dialog, &QDialog::reject);
    dialog->open();
    dialog->activateWindow();
}
} // namespace desktop
