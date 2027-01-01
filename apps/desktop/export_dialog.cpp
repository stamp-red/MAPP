#include "export_receipts.hpp"
#include "local_output.hpp"
#include "mapp/export_review.hpp"
#include "workspace.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QStatusBar>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace desktop {
namespace {
using namespace mapp::evidence;

QLabel* heading(const QString& text) {
    auto* label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    auto font = label->font();
    font.setBold(true);
    label->setFont(font);
    return label;
}

// QTextDocument normalizes line endings and some Unicode characters. Make
// every byte independently inspectable, including a literal backslash.
QString escaped(const QByteArray& data) {
    QString text;
    for (unsigned char c : data) {
        switch (c) {
        case '\\':
            text += "\\\\";
            break;
        case '\n':
            text += "\\n\n";
            break;
        case '\r':
            text += "\\r";
            break;
        case '\t':
            text += "\\t";
            break;
        default:
            if (c > 32 && c <= 126)
                text += QChar(c);
            else
                text += QString("\\x%1").arg(c, 2, 16, QChar('0'));
        }
    }
    return text;
}

class RecipientView final : public QWidget {
    QLabel* title = heading({});
    QTreeWidget* inventory = new QTreeWidget;
    QPlainTextEdit* content = new QPlainTextEdit;
    QLabel* digest = new QLabel;
    QCheckBox* exact = new QCheckBox("Escaped &bytes");

    void inspect() {
        auto* item = inventory->currentItem();
        const auto data = item ? item->data(0, Qt::UserRole).toByteArray() : QByteArray{};
        const auto sha = item ? item->data(0, Qt::UserRole + 1).toString() : QString{};
        digest->setText(sha.isEmpty() ? QString{} : "SHA-256  " + sha);
        content->setPlainText(exact->isChecked() ? escaped(data) : QString::fromUtf8(data));
    }

  public:
    RecipientView() {
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        auto* bar = new QHBoxLayout;
        title->setObjectName("recipientTitle");
        title->setWordWrap(true);
        bar->addWidget(title, 1);
        exact->setChecked(true);
        exact->setObjectName("escapedBytes");
        bar->addWidget(exact);
        layout->addLayout(bar);
        auto* panes = new QSplitter;
        panes->setChildrenCollapsible(false);
        inventory->setAccessibleName("Recipient inventory");
        inventory->setRootIsDecorated(false);
        inventory->setHeaderLabels({"Part", "Offset", "Bytes"});
        inventory->header()->setStretchLastSection(false);
        inventory->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        for (int i = 1; i < 3; ++i)
            inventory->header()->setSectionResizeMode(i, QHeaderView::ResizeToContents);
        panes->addWidget(inventory);
        content->setAccessibleName("Part contents");
        content->setObjectName("recipientContents");
        content->setReadOnly(true);
        content->setTabChangesFocus(true);
        content->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        panes->addWidget(content);
        panes->setSizes({290, 530});
        layout->addWidget(panes, 1);
        digest->setObjectName("partDigest");
        digest->setTextFormat(Qt::PlainText);
        digest->setWordWrap(true);
        digest->setFont(content->font());
        digest->setMinimumHeight(digest->fontMetrics().lineSpacing());
        digest->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        layout->addWidget(digest);
        connect(inventory, &QTreeWidget::currentItemChanged, this, &RecipientView::inspect);
        connect(exact, &QCheckBox::toggled, this, &RecipientView::inspect);
    }

    void clear() {
        inventory->clear();
        content->clear();
        digest->clear();
        title->setText("Recipient file  ·  Preview required");
    }

    void display(const ExportPreview& preview, const QString& destination) {
        const auto bytes = *preview.bytes();
        const auto name = QFileInfo(destination).fileName();
        title->setText(QString("Recipient file  ·  %1 bytes  ·  %2")
                           .arg(bytes.size())
                           .arg(name.isEmpty() ? "Choose a destination" : escaped(name.toUtf8())));
        auto append = [&](const QString& label, size_t offset, size_t length,
                          const QString& sha = {}) {
            auto* item = new QTreeWidgetItem(
                inventory, {label, QString::number(offset), QString::number(length)});
            item->setData(0, Qt::UserRole, QByteArray(bytes.data() + offset, length));
            item->setData(0, Qt::UserRole + 1, sha);
            for (int i = 1; i < 3; ++i)
                item->setTextAlignment(i, Qt::AlignRight | Qt::AlignVCenter);
        };
        if (const auto* lines = std::get_if<LineProjection>(&preview.candidate)) {
            const auto& members = lines->bundle.members;
            append("Frame inventory", 0, members.front().offset);
            for (const auto& member : members)
                append(QString::fromStdString(member.name), member.offset, member.size,
                       QString::fromStdString(member.sha256));
        } else {
            append("Summary text", 0, bytes.size());
        }
        inventory->setCurrentItem(inventory->topLevelItem(0));
        inventory->setFocus();
    }
};

class ExportDialog final : public QDialog {
    const Preferences& preferences;
    const std::filesystem::path project;
    const mapp::Revision sourceRevision;
    bool recorded = false;
    // Keep the immutable records underlying the selected string views alive.
    const std::shared_ptr<const Snapshot> owner;
    const Record& left;
    const Record& right;
    QCheckBox* useA = new QCheckBox;
    QCheckBox* useB = new QCheckBox;
    QString reviewedPath;
    std::string commentary;
    ExportReview review;
    ExportReview::Preview candidate;
    QComboBox* mode = new QComboBox;
    QComboBox* annotation = new QComboBox;
    QPlainTextEdit* note = new QPlainTextEdit;
    QLineEdit* destination = new QLineEdit;
    QLabel* explanation = new QLabel;
    RecipientView* recipient = new RecipientView;
    QCheckBox* approve = new QCheckBox("I &approve this exact file for the recipient");
    QPushButton* save = new QPushButton("&Save new file");

    ExportMode choice() const {
        return mode->currentIndex() == 0 ? ExportMode::reproducible : ExportMode::summary;
    }
    QString extension() const {
        return choice() == ExportMode::reproducible ? ".mappbundle" : ".txt";
    }

    FrozenSelection currentSelection() {
        auto selected = [](const Record& row, const QCheckBox* check) {
            return RecipientText::saved(row, check->isChecked() ? Disclosure::include
                                                                : Disclosure::omit);
        };
        commentary = note->toPlainText().toStdString();
        return {selected(left, useA), selected(right, useB),
                annotation->currentIndex() ? RecipientText{commentary, Disclosure::include}
                                           : RecipientText{}};
    }

    void invalidate() {
        review.invalidate();
        candidate.reset();
        reviewedPath.clear();
        commentary.clear();
        approve->setChecked(false);
        approve->setEnabled(false);
        save->setEnabled(false);
        recipient->clear();
        destination->setPlaceholderText("Full path to a new " + extension() + " file");
        explanation->setText("Check the text for private details. Choose a local folder outside "
                             "synced storage. MAPP saves one file and never uploads it.");
    }

    void preview() {
        invalidate();
        reviewedPath = destination->text();
        candidate = review.prepare(currentSelection(), choice());
        auto message = QString::fromStdString(candidate->explanation());
        if (std::holds_alternative<SerializeError>(candidate->candidate))
            message += "\nUse valid UTF-8, up to 4,096 bytes per text and 256 lines per sequence. "
                       "Selected commentary must contain text.";
        explanation->setText(message);
        if (!candidate->bytes())
            return;
        recipient->display(*candidate, reviewedPath);
        approve->setEnabled(!reviewedPath.isEmpty());
    }

    void publish() {
        if (!isVisible() || !approve->isChecked() || !review.approve(candidate))
            return;
        const auto bytes = review.approved_bytes(currentSelection(), choice());
        if (!bytes || reviewedPath != destination->text()) {
            invalidate();
            return;
        }
        ExportReceipts receipts(preferences, sourceRevision.project);
        if (!receipts.hasRoom()) {
            invalidate();
            explanation->setText(
                receipts.available()
                    ? "No file saved. Remove an old receipt under Project → Export receipts first."
                    : "No file saved. Check the local receipt file under Storage and retention.");
            return;
        }
        const auto output = QByteArray::fromStdString(*bytes);
        if (!saveNewOutput(preferences, reviewedPath, output, extension(), project)) {
            invalidate();
            explanation->setText("Cannot save. Use a new " + extension() +
                                 " path outside MAPP settings in a writable local folder "
                                 "that supports hard links. Preview again.");
            destination->setFocus();
            return;
        }
        // The external file already exists. Never undo publication or suggest
        // repeating it if the independent local settings write fails.
        recorded = receipts.record(sourceRevision.number, choice() == ExportMode::summary, output);
        accept();
    }

  public:
    bool receiptSaved() const {
        return recorded;
    }

    ExportDialog(Workspace& parent, const Preferences& prefs, const std::filesystem::path& path,
                 std::shared_ptr<const Snapshot> source, const Record& a, const Record& b,
                 const std::vector<mapp::ComparisonNote>& notes, const mapp::Revision& revision)
        : QDialog(&parent), preferences(prefs), project(path), sourceRevision(revision),
          owner(std::move(source)), left(a), right(b) {
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName("exportPreview");
        setWindowTitle("Review export");
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(18, 16, 18, 16);
        layout->setSpacing(10);
        auto* controls = new QHBoxLayout;
        controls->addWidget(heading("Export review  ·  Lines v1"));
        mode->setObjectName("exportMode");
        mode->setAccessibleName("Export mode");
        mode->addItems({"Reproducible bundle", "Summary only"});
        controls->addWidget(mode);
        controls->addStretch();
        auto include = [&](QString side, const Record& row, QCheckBox* check) {
            check->setText(QString("Use %1  ·  #%2").arg(side).arg(row.ordinal));
            check->setObjectName("export" + side);
            if (!RecipientText::saved(row, Disclosure::omit).text) {
                check->setText(check->text() + " unavailable");
                check->setEnabled(false);
            }
            controls->addWidget(check);
            connect(check, &QCheckBox::toggled, this, &ExportDialog::invalidate);
        };
        include("A", a, useA);
        include("B", b, useB);
        annotation->setAccessibleName("Commentary source");
        annotation->setObjectName("exportAnnotation");
        annotation->addItems({"No commentary", "Write commentary"});
        for (const auto& n : notes)
            if (n.source == revision && n.a == a.ordinal && n.b == b.ordinal &&
                n.selection.profile == mapp::SavedProfile::lines_v1 && !n.note.empty())
                annotation->addItem(QString("Note #%1").arg(n.result),
                                    QString::fromStdString(n.note));
        controls->addWidget(annotation);
        layout->addLayout(controls);
        note->setObjectName("exportCommentary");
        note->setAccessibleName("Commentary for this recipient");
        note->setPlaceholderText("Edit the recipient copy here. The project note stays unchanged.");
        note->setMaximumHeight(note->fontMetrics().lineSpacing() * 3 + 12);
        note->setTabChangesFocus(true);
        note->hide();
        layout->addWidget(note);
        auto* pathRow = new QHBoxLayout;
        auto* label = new QLabel("&Destination");
        label->setBuddy(destination);
        destination->setObjectName("exportPath");
        pathRow->addWidget(label);
        pathRow->addWidget(destination, 1);
        auto* prepare = new QPushButton("&Preview");
        prepare->setObjectName("previewExport");
        prepare->setDefault(true);
        pathRow->addWidget(prepare);
        layout->addLayout(pathRow);
        layout->addWidget(heading("Reviewer only"));
        explanation->setTextFormat(Qt::PlainText);
        explanation->setObjectName("exportExplanation");
        explanation->setWordWrap(true);
        layout->addWidget(explanation);
        layout->addWidget(recipient, 1);
        auto* privacy = new QLabel("Local receipt  ·  Time, format, revision, size and SHA-256 "
                                   "stay in settings. No path or text.");
        privacy->setWordWrap(true);
        layout->addWidget(privacy);
        auto* footer = new QHBoxLayout;
        footer->addWidget(approve);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
        buttons->addButton(save, QDialogButtonBox::AcceptRole);
        save->setObjectName("saveExport");
        save->setAutoDefault(false);
        approve->setObjectName("approveExport");
        footer->addWidget(buttons);
        layout->addLayout(footer);

        connect(mode, &QComboBox::currentIndexChanged, this, &ExportDialog::invalidate);
        connect(annotation, &QComboBox::currentIndexChanged, this, [this](int index) {
            note->setVisible(index != 0);
            note->setPlainText(annotation->currentData().toString());
            if (index)
                note->setFocus();
            invalidate();
        });
        connect(note, &QPlainTextEdit::textChanged, this, &ExportDialog::invalidate);
        connect(destination, &QLineEdit::textChanged, this, &ExportDialog::invalidate);
        connect(prepare, &QPushButton::clicked, this, &ExportDialog::preview);
        connect(approve, &QCheckBox::toggled, save, &QPushButton::setEnabled);
        connect(buttons, &QDialogButtonBox::accepted, this, &ExportDialog::publish);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        invalidate();
        resize(850, 530);
        mode->setFocus();
    }
};
} // namespace

void Workspace::reviewExport() {
    const auto* a = slotA ? rows.lookup(*slotA) : nullptr;
    const auto* b = slotB ? rows.lookup(*slotB) : nullptr;
    if (largeInFlight || draft || !project || !rows.revision().number ||
        rows.revision().project != project->id() || !a || !b) {
        statusBar()->showMessage("Assign A and B on a committed revision first.");
        return;
    }
    try {
        auto* dialog = new ExportDialog(*this, preferences, projectPath, rows.sharedSnapshot(), *a,
                                        *b, project->notes(), rows.revision());
        connect(this, &Workspace::sourceChanging, dialog, &QDialog::reject);
        connect(dialog, &QDialog::accepted, this, [this, dialog] {
            if (dialog->receiptSaved())
                statusBar()->showMessage(
                    "Reviewed export saved locally. See Project → Export receipts.", 5000);
            else
                statusBar()->showMessage("File saved, but the local receipt could not be recorded. "
                                         "Check storage and locks.");
        });
        restoreFocusOnClose(dialog);
        dialog->open();
    } catch (const mapp::ProjectError&) {
        statusBar()->showMessage("Cannot read the project notebook for export.");
    }
}
} // namespace desktop
