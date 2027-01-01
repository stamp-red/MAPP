#include "clipboard.hpp"
#include "history_table.hpp"
#include "workspace.hpp"

#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStatusBar>
#include <QVBoxLayout>

namespace desktop {
namespace {
class CopyFilter final : public QObject {
    std::function<void()> invoke;

  public:
    CopyFilter(QWidget* widget, std::function<void()> callback)
        : QObject(widget), invoke(std::move(callback)) {}
    bool eventFilter(QObject*, QEvent* event) override {
        if ((event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress) ||
            !static_cast<QKeyEvent*>(event)->matches(QKeySequence::Copy))
            return false;
        event->accept();
        if (event->type() == QEvent::KeyPress && !static_cast<QKeyEvent*>(event)->isAutoRepeat())
            invoke();
        return true;
    }
};

using Fields = QList<QPair<QString, QString>>;
void review(Workspace* owner, QWidget* parent, const Fields& fields, bool written,
            std::function<bool()> valid, const QString& title = {}) {
    auto* dialog = new QDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("reviewCopy");
    const auto headingText =
        title.isEmpty() ? (written ? QString("Notebook entry") : QString("Selected History row"))
                        : title;
    dialog->setWindowTitle("Copy " + headingText);
    auto* layout = new QVBoxLayout(dialog);
    auto* heading = new QLabel(headingText);
    auto font = heading->font();
    font.setBold(true);
    heading->setFont(font);
    layout->addWidget(heading);
    auto* message = new QLabel(written ? "User-written text may include private information. "
                                         "Other apps can read the clipboard."
                                       : "Uncheck fields to exclude them. Only the plain text "
                                         "shown here will be copied.");
    message->setWordWrap(true);
    layout->addWidget(message);
    auto* line = new QHBoxLayout;
    layout->addLayout(line, 1);
    auto* choices = new QVBoxLayout;
    line->addLayout(choices);
    QList<QCheckBox*> options;
    for (const auto& field : fields) {
        auto* check = new QCheckBox(field.first);
        check->setChecked(true);
        choices->addWidget(check);
        options.append(check);
    }
    choices->addStretch();
    auto* preview = new QPlainTextEdit;
    preview->setObjectName("copyPreview");
    preview->setAccessibleName("Plain text to copy");
    preview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    preview->setReadOnly(true);
    preview->setTabChangesFocus(true);
    preview->setTextInteractionFlags(Qt::NoTextInteraction);
    preview->setContextMenuPolicy(Qt::NoContextMenu);
    line->addWidget(preview, 1);
    auto* warning = new QCheckBox("I reviewed this user-written text and want to copy it");
    warning->setObjectName("copyConsent");
    layout->addWidget(warning);
    warning->setVisible(written);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto* copy = buttons->addButton("&Copy", QDialogButtonBox::AcceptRole);
    copy->setObjectName("confirmCopy");
    copy->setAutoDefault(false);
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    layout->addWidget(buttons);
    auto enable = [=] {
        copy->setEnabled(!preview->document()->isEmpty() && (!written || warning->isChecked()));
    };
    auto update = [=] {
        warning->setChecked(false);
        QStringList lines;
        for (qsizetype i = 0; i < fields.size(); ++i) {
            if (options[i]->isChecked()) {
                auto value = fields[i].second;
                value.replace(QChar::Null, QChar::ReplacementCharacter);
                lines << fields[i].first + ": " + value;
            }
        }
        preview->setPlainText(lines.join('\n'));
        enable();
    };
    for (auto* check : options)
        QObject::connect(check, &QCheckBox::toggled, dialog, update);
    QObject::connect(warning, &QCheckBox::toggled, dialog, enable);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    QObject::connect(owner, &Workspace::sourceChanging, dialog, &QDialog::reject);
    if (auto* book = qobject_cast<QDialog*>(parent))
        QObject::connect(book, &QDialog::finished, dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, [=] {
        if (!dialog->isVisible() || !copy->isEnabled() || !valid()) {
            dialog->reject();
            return;
        }
        QGuiApplication::clipboard()->setText(preview->toPlainText());
        dialog->accept();
    });
    update();
    dialog->resize(520, 325);
    dialog->open();
}
} // namespace

void reviewCopyOn(QWidget* widget, std::function<void()> invoke) {
    widget->setContextMenuPolicy(Qt::NoContextMenu);
    widget->installEventFilter(new CopyFilter(widget, std::move(invoke)));
}

void reviewSearchSelection(Workspace* owner, QDialog* dialog, const QString& text, bool note) {
    if (!text.isEmpty() && dialog->isVisible())
        review(
            owner, dialog, {{"Selection", text}}, note, [dialog] { return dialog->isVisible(); },
            note ? "Notebook search match" : "Search match");
}

void Workspace::copyHistory() {
    const QPersistentModelIndex current = history->currentIndex();
    const auto columns = historyPane->visibleColumns();
    auto valid = [this, current, columns] {
        return current.isValid() && current == history->currentIndex() &&
               history->selectionModel()->isSelected(current) && !columns.isEmpty() &&
               columns == historyPane->visibleColumns();
    };
    if (!valid()) {
        statusBar()->showMessage("Select a visible History row to copy.", 5000);
        return;
    }
    Fields fields;
    for (int column : columns)
        fields.append({rows.headerData(column, Qt::Horizontal, Qt::DisplayRole).toString(),
                       rows.data(rows.index(current.row(), column)).toString()});
    review(this, this, fields, false, valid);
}

void Workspace::copyNote(QDialog* notebook, const mapp::ComparisonNote& note) {
    review(this, notebook,
           {{"Name", QString::fromStdString(note.name)},
            {"Author", QString::fromStdString(note.author)},
            {"Tags", QString::fromStdString(note.tags)},
            {"Note", QString::fromStdString(note.note)}},
           true, [notebook] { return notebook->isVisible(); });
}
} // namespace desktop
