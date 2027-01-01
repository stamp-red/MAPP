#include "clipboard.hpp"
#include "project_tabs.hpp"
#include "workspace.hpp"
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QStatusBar>
#include <QTableView>
#include <QVBoxLayout>
#include <algorithm>

namespace desktop {
namespace {
using mapp::ComparisonNote;
using mapp::SavedProfile;

QString profileName(SavedProfile profile) {
    switch (profile) {
    case SavedProfile::lines_v1:
        return "Lines v1";
    case SavedProfile::preserved_v1:
        return "Preserved text v1";
    case SavedProfile::distinct_v1:
        return "Distinct values v1";
    case SavedProfile::json_v1:
        return "JSON values v1";
    default:
        return QString("Unsupported notebook profile #%1").arg(static_cast<qint64>(profile));
    }
}

QString reference(const ComparisonNote& n) {
    auto text = QString("Source r%1   ·   A #%2 / B #%3   ·   %4")
                    .arg(n.source.number)
                    .arg(n.a)
                    .arg(n.b)
                    .arg(profileName(n.selection.profile));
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
    try {
        notes = project->notes();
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
    auto* side = new QVBoxLayout;
    columns->addLayout(side, 1);
    side->setSpacing(10);
    auto* heading = plain("notebookProject", context());
    auto headingFont = heading->font();
    headingFont.setBold(true);
    heading->setFont(headingFont);
    side->addWidget(heading);
    auto* search = new QLineEdit;
    search->setObjectName("noteFilter");
    search->setPlaceholderText("Find name, tag or author");
    search->setAccessibleName("Find snapshot by name, tag or author");
    side->addWidget(search);
    auto* only = new QCheckBox("&Bookmarks only");
    only->setObjectName("onlyBookmarks");
    side->addWidget(only);
    auto* list = new QListWidget;
    list->setObjectName("snapshots");
    list->setAccessibleName("Comparison snapshots, newest first");
    list->setSpacing(3);
    side->addWidget(list, 1);
    for (const auto& note : notes) {
        QString text = QString("#%1   ").arg(note.result) + QString::fromStdString(note.name) +
                       "\n" + profileName(note.selection.profile);
        if (note.bookmarked)
            text += "   ·   Bookmarked";
        auto* item = new QListWidgetItem(text, list);
        item->setData(Qt::UserRole, note.bookmarked);
        item->setData(Qt::UserRole + 1,
                      QString::fromStdString(note.name + "\n" + note.author + "\n" + note.tags));
        item->setToolTip(text.toHtmlEscaped());
    }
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
    details->setMaximumHeight(135);
    panel->addWidget(details);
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
    const auto entries = std::make_shared<const std::vector<ComparisonNote>>(std::move(notes));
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
                if (current && current->profile != note.selection.profile)
                    status += "   ·   Active profile " + profileName(current->profile);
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
    auto filterNotes = [=] {
        int first = -1;
        for (int i = 0; i < list->count(); ++i) {
            auto* item = list->item(i);
            const bool match = (!only->isChecked() || item->data(Qt::UserRole).toBool()) &&
                               item->data(Qt::UserRole + 1)
                                   .toString()
                                   .contains(search->text().trimmed(), Qt::CaseInsensitive);
            item->setHidden(!match);
            if (match && first < 0)
                first = i;
        }
        list->setCurrentRow(first);
    };
    connect(search, &QLineEdit::textChanged, dialog, filterNotes);
    connect(only, &QCheckBox::toggled, dialog, filterNotes);
    list->setCurrentRow(0);
    dialog->open();
    dialog->activateWindow();
    list->setFocus();
}
} // namespace desktop
