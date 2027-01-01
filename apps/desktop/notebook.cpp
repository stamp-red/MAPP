#include "clipboard.hpp"
#include "project_tabs.hpp"
#include "review_queue.hpp"
#include "workspace.hpp"
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QStatusBar>
#include <QTabWidget>
#include <QTableView>
#include <QVBoxLayout>
#include <algorithm>

namespace desktop {
namespace {
using mapp::ComparisonNote;
using mapp::SavedProfile;

QString reference(const ComparisonNote& n) {
    auto text = QString("Source r%1   ·   A #%2 / B #%3   ·   %4")
                    .arg(n.source.number)
                    .arg(n.a)
                    .arg(n.b)
                    .arg(notebookProfileName(n.selection.profile));
    if (n.selection.profile == SavedProfile::lines_v1) {
        text += n.selection.second ? "   ·   Alignment 2" : "   ·   Alignment 1";
        if (n.selection.line_a || n.selection.line_b) {
            auto line = [](size_t ordinal) {
                return ordinal ? QString::number(ordinal) : QString("gap");
            };
            text += "   ·   A " + line(n.selection.line_a) + " / B " + line(n.selection.line_b);
        }
    }
    return text;
}

QLabel* plain(QString name, QString text = {}) {
    auto* label = new QLabel;
    label->setObjectName(name);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setText(text);
    return label;
}

QDialog* projectDialog(Workspace& w, QString name, QString title) {
    auto* dialog = new QDialog(&w);
    dialog->setObjectName(name);
    dialog->setWindowTitle(title);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    // Reordering History also resets its model, but leaves the comparison and draft intact.
    QObject::connect(&w, &Workspace::sourceChanging, dialog, &QDialog::reject);
    auto* focus = w.focusWidget();
    if (focus)
        QObject::connect(dialog, &QDialog::finished, focus, [focus, &w] {
            w.activateWindow();
            focus->setFocus();
        });
    return dialog;
}
} // namespace

void Workspace::saveNote() {
    if (largeInFlight) {
        statusBar()->showMessage("Wait for the pending import before starting a note.");
        return;
    }
    if (!project || rows.revision().project != project->id() || !rows.revision().number) {
        statusBar()->showMessage(
            "Open a committed project revision or commit your text pair first.");
        return;
    }
    const auto selected = diff->selection();
    if (!slotA || !slotB || !selected) {
        statusBar()->showMessage(
            "Compare two saved texts and select a row in Ordered lines or a complete value view.");
        return;
    }
    ComparisonNote target;
    target.source = rows.revision();
    target.a = slotA->ordinal;
    target.b = slotB->ordinal;
    target.selection = *selected;
    auto* dialog = projectDialog(*this, "saveNote", "Save comparison snapshot");
    dialog->resize(580, 420);
    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(18, 16, 18, 14);
    layout->setSpacing(12);
    layout->addWidget(plain("noteTarget", context() + "\n" + reference(target)));
    auto* form = new QFormLayout;
    layout->addLayout(form);
    auto field = [&](QString id, QString label) {
        auto* edit = new QLineEdit;
        edit->setObjectName(id);
        form->addRow(label, edit);
        return edit;
    };
    auto* name = field("snapshotName", "&Snapshot name");
    auto* author = field("noteAuthor", "&Author label");
    auto* tags = field("noteTags", "&Tags");
    tags->setPlaceholderText("Optional, separated by commas");
    auto* body = new QPlainTextEdit;
    body->setObjectName("noteBody");
    body->setTabChangesFocus(true);
    body->setPlaceholderText("Optional note about the selected result");
    form->addRow("&Note", body);
    auto* bookmark = new QCheckBox("&Bookmark this snapshot");
    bookmark->setObjectName("noteBookmark");
    layout->addWidget(bookmark);
    auto* message = plain("noteStatus", "Stored in clear text in this project. Saving adds a new "
                                        "result and leaves the sources unchanged.");
    layout->addWidget(message);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    auto* save = buttons->button(QDialogButtonBox::Save);
    auto validate = [=] {
        save->setEnabled(!name->text().trimmed().isEmpty() && !author->text().trimmed().isEmpty());
    };
    connect(name, &QLineEdit::textChanged, dialog, validate);
    connect(author, &QLineEdit::textChanged, dialog, validate);
    validate();
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dialog, [=, this] {
        if (!dialog->isVisible() || !project || project->id() != target.source.project ||
            rows.revision() != target.source || !slotA || !slotB || slotA->ordinal != target.a ||
            slotB->ordinal != target.b || diff->selection() != target.selection) {
            dialog->reject();
            return;
        }
        auto note = target;
        note.name = name->text().trimmed().toStdString();
        note.author = author->text().trimmed().toStdString();
        QStringList labels;
        for (auto tag : tags->text().split(',')) {
            tag = tag.trimmed();
            if (!tag.isEmpty() && !labels.contains(tag))
                labels << tag;
        }
        note.tags = labels.join(", ").toStdString();
        note.note = body->toPlainText().toStdString();
        note.bookmarked = bookmark->isChecked();
        if (note.name.size() > 160 || note.author.size() > 128 || note.tags.size() > 512 ||
            note.note.size() > 8192) {
            message->setText("Shorten the entry. UTF-8 byte limits are 160 for name, 128 for "
                             "author, 512 for tags and 8192 for the note.");
            return;
        }
        try {
            const auto result = project->save_note(note);
            dialog->accept();
            statusBar()->showMessage(QString("Saved result #%1. Open Notebook with %2.")
                                         .arg(result)
                                         .arg(commands.hint("project.notebook")));
        } catch (const mapp::ProjectError&) {
            message->setText("Could not save. Check the project and write access, then try again.");
        }
    });
    dialog->open();
    dialog->activateWindow();
    name->setFocus();
}

void Workspace::notebook() {
    if (!project) {
        statusBar()->showMessage("Open a project to see its notebook.");
        return;
    }
    std::vector<ComparisonNote> notes;
    qint64 latest = 0;
    try {
        notes = project->notes();
        if (const auto key = project->latest())
            latest = key->number;
    } catch (const mapp::ProjectError&) {
        statusBar()->showMessage("Cannot read this project's notebook.");
        return;
    }
    if (notes.empty()) {
        statusBar()->showMessage(
            project->read_only()
                ? "No snapshots in this read-only project."
                : QString("No snapshots in this project. Save a comparison with %1.")
                      .arg(commands.hint("write.snapshot")));
        return;
    }
    auto* dialog = projectDialog(*this, "notebook", "Project notebook");
    dialog->resize(1050, 675);
    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(16, 14, 16, 14);
    auto* columns = new QHBoxLayout;
    columns->setSpacing(18);
    layout->addLayout(columns, 1);
    const auto entries = std::make_shared<const std::vector<ComparisonNote>>(std::move(notes));
    auto* queue = new ReviewQueue(dialog, *project, preferences, context(), entries, latest, edits);
    auto* list = queue->list();
    columns->addWidget(queue, 1);
    auto* panel = new QVBoxLayout;
    panel->setSpacing(10);
    columns->addLayout(panel, 3);
    auto* title = plain("snapshotReference");
    auto font = title->font();
    font.setBold(true);
    title->setFont(font);
    panel->addWidget(title);
    auto* details = new QPlainTextEdit;
    details->setObjectName("savedNote");
    details->setReadOnly(true);
    details->setAccessibleName("Saved name, author, tags and note");
    details->setTabChangesFocus(true);
    auto* citations = new QTabWidget;
    citations->setObjectName("notebookCitations");
    citations->setDocumentMode(true);
    citations->setMaximumHeight(155);
    citations->addTab(details, "Note");
    for (const auto* side : {"A", "B"}) {
        auto* body = new QPlainTextEdit;
        body->setReadOnly(true);
        body->setTabChangesFocus(true);
        body->setTextInteractionFlags(Qt::NoTextInteraction);
        body->setContextMenuPolicy(Qt::NoContextMenu);
        body->setFocusPolicy(Qt::StrongFocus);
        auto fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        fixed.setStyleHint(QFont::Monospace);
        fixed.setFixedPitch(true);
        body->setFont(fixed);
        body->document()->setDocumentMargin(9);
        citations->addTab(body, side);
    }
    for (int i = 0; i < citations->count(); ++i)
        new QShortcut(QKeySequence(QString("Ctrl+%1").arg(i)), dialog, [citations, i] {
            if (citations->isTabEnabled(i)) {
                citations->setCurrentIndex(i);
                citations->currentWidget()->setFocus();
            }
        });
    // Fetch only the requested citation. An undisplayed large body never enters
    // the text editor, and the active History selection stays untouched.
    connect(citations, &QTabWidget::currentChanged, dialog, [=, this](int index) {
        const auto row = list->currentRow();
        if (index <= 0 || !dialog->isVisible() || row < 0 || list->isRowHidden(row))
            return;
        const auto& note = entries->at(size_t(row));
        if (projectId() != note.source.project)
            return;
        auto* body = static_cast<QPlainTextEdit*>(citations->widget(index));
        try {
            const auto source = project->load(note.source);
            const auto ordinal = index == 1 ? note.a : note.b;
            const auto found = std::ranges::find(source.rows, ordinal, &Record::ordinal);
            if (found != source.rows.end() && found->body == mapp::har::BodyState::present) {
                body->setPlainText(QString::fromStdString(found->text));
                return;
            }
        } catch (const mapp::ProjectError&) {
            // Never substitute the same ordinal in a newer revision.
        }
        body->setPlainText("Cited source unavailable.");
    });
    panel->addWidget(citations);
    auto* result = new Comparison;
    result->setObjectName("savedComparison");
    for (bool reverse : {false, true}) {
        auto* shortcut = new QShortcut(QKeySequence(reverse ? "Shift+F6" : "F6"), dialog);
        connect(shortcut, &QShortcut::activated, result, [result, reverse] {
            if (result->isVisible())
                result->focusRegion(reverse);
        });
    }
    panel->addWidget(result, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto* open = buttons->addButton("&Open in comparison tab", QDialogButtonBox::ActionRole);
    open->setObjectName("openSnapshotTab");
    open->setEnabled(false);
    auto* copy = buttons->addButton("&Copy note…", QDialogButtonBox::ActionRole);
    copy->setObjectName("copyNote");
    copy->setFocusPolicy(Qt::StrongFocus);
    copy->setEnabled(false);
    connect(copy, &QPushButton::clicked, dialog, [=, this] {
        const auto row = list->currentRow();
        if (row >= 0 && !list->isRowHidden(row) && dialog->isVisible())
            copyNote(dialog, entries->at(size_t(row)));
    });
    reviewCopyOn(list, [copy] { copy->click(); });
    reviewCopyOn(details, [copy] { copy->click(); });
    connect(open, &QPushButton::clicked, dialog, [=, this] {
        const auto row = list->currentRow();
        if (row < 0 || !dialog->isVisible())
            return;
        const auto& note = entries->at(size_t(row));
        dialog->accept();
        if (projectId() == note.source.project)
            projectTabs->add(&note);
    });
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(list, &QListWidget::currentRowChanged, dialog,
            [=, this](int row) {
                details->clear();
                citations->setCurrentIndex(0);
                for (int i : {1, 2}) {
                    auto* body = static_cast<QPlainTextEdit*>(citations->widget(i));
                    body->clear();
                    const auto side = i == 1 ? "A" : "B";
                    auto text = QString(side);
                    if (row >= 0) {
                        const auto& note = entries->at(size_t(row));
                        text += QString("  #%1  ·  r%2")
                                    .arg(i == 1 ? note.a : note.b)
                                    .arg(note.source.number);
                    }
                    citations->setTabText(i, text);
                    citations->setTabEnabled(i, row >= 0);
                    body->setAccessibleName("Cited source " + text);
                }
                copy->setEnabled(row >= 0);
                open->setEnabled(false);
                result->clear();
                result->hide();
                if (row < 0) {
                    title->setText("No matches. Clear the filter or show all snapshots.");
                    return;
                }
                const auto& note = entries->at(size_t(row));
                if (!project || project->id() != note.source.project) {
                    dialog->reject();
                    return;
                }
                const auto current = diff->selection();
                const bool same = note.source == rows.revision() && slotA && slotB &&
                                  slotA->ordinal == note.a && slotB->ordinal == note.b &&
                                  current == note.selection;
                QString status = same ? "Current selection" : "Earlier result";
                if (note.source.number < latest)
                    status += QString("   ·   Outdated evidence   ·   Latest r%1").arg(latest);
                if (current && current->profile != note.selection.profile)
                    status += "   ·   Active profile " + notebookProfileName(current->profile);
                title->setText(QString("%1   ·   Result #%2\n%3")
                                   .arg(status)
                                   .arg(note.result)
                                   .arg(reference(note)));
                details->setPlainText(QString::fromStdString(note.name) + "   ·   " +
                                      QString::fromStdString(note.author) + "\nTags   " +
                                      QString::fromStdString(note.tags) + "\n\n" +
                                      QString::fromStdString(note.note));
                if (auto problem =
                        mapp::check_profile(note.selection.pin(), mapp::Representation::text,
                                            mapp::Representation::text)) {
                    title->setText(title->text() + "\n" +
                                   QString::fromUtf8(problem->explanation.data()));
                    return;
                }
                try {
                    const auto source = project->load(note.source);
                    auto find = [&](auto ordinal) {
                        return std::find_if(source.rows.begin(), source.rows.end(),
                                            [=](const auto& r) { return r.ordinal == ordinal; });
                    };
                    auto a = find(note.a), b = find(note.b);
                    if (a != source.rows.end() && b != source.rows.end() &&
                        result->preview(*a, *b, note.selection)) {
                        result->show();
                        const auto problem = projectTabs->addProblem();
                        open->setEnabled(problem.isEmpty());
                        if (!problem.isEmpty())
                            title->setText(title->text() + "\n" + problem);
                        return;
                    }
                } catch (const mapp::ProjectError&) {
                    // Keep the original note visible, but never substitute a different revision.
                }
                result->clear();
                title->setText(title->text() + "\nThe saved selection could not be reproduced.");
            });
    list->setCurrentRow(0);
    dialog->open();
    dialog->activateWindow();
    list->setFocus();
}
} // namespace desktop
