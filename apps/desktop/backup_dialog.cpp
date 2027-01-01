#include "backup.hpp"
#include "workspace.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStatusBar>
#include <QVBoxLayout>

namespace desktop {
void Workspace::backupDialog(bool restoring) {
    std::vector<mapp::Revision> revisions;
    if (!restoring) {
        if (!project)
            return;
        try {
            revisions = project->revisions();
        } catch (const mapp::ProjectError&) {
            statusBar()->showMessage("Cannot read the committed revision list.");
            return;
        }
        if (revisions.empty()) {
            statusBar()->showMessage("Commit an observation revision before making a backup.");
            return;
        }
    }

    auto* dialog = new QDialog(this);
    dialog->setObjectName("revisionBackup");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(restoring ? "Validate or restore backup" : "Back up revision");
    dialog->resize(580, 296);
    auto* layout = new QVBoxLayout(dialog);
    auto label = [layout](const QString& text, bool strong = false) {
        auto* item = new QLabel(text);
        item->setWordWrap(true);
        item->setTextFormat(Qt::PlainText);
        auto font = item->font();
        font.setBold(strong);
        item->setFont(font);
        layout->addWidget(item);
        return item;
    };
    label(restoring ? "Local backup   /   Restore to a new project"
                    : context() + "   /   Local backup",
          true);
    auto* divider = new QFrame;
    divider->setFrameShape(QFrame::HLine);
    layout->addWidget(divider);
    label(restoring ? "Choose a trusted MAPP backup and check it for damage. Restore keeps the "
                      "saved numbers and assigns a new project ID."
                    : "This private recovery file includes filtered rows, approved bytes and "
                      "notebook text. Keep it separate from portable evidence.");
    auto* line = new QHBoxLayout;
    layout->addLayout(line);
    auto* caption = new QLabel(restoring ? "&Backup path" : "&Revision");
    line->addWidget(caption);
    auto* summary = label("", true);
    summary->setObjectName("backupSummary");
    summary->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    summary->setAutoFillBackground(true);
    summary->setBackgroundRole(QPalette::Base);
    summary->setForegroundRole(QPalette::Text);
    summary->setMargin(12);
    label("Excludes other revisions, drafts, event transcripts, live history, settings, saved "
          "searches, collections and note review states.");
    layout->addStretch();
    auto* destination = new QLineEdit;
    destination->setObjectName("backupDestination");
    auto* target = new QLabel(restoring ? "New &project" : "New &backup");
    target->setBuddy(destination);
    destination->setPlaceholderText(restoring ? "Full local path ending in .mapp or .db"
                                              : "Full local path ending in .mapp-backup");
    auto* output = new QHBoxLayout;
    output->addWidget(target);
    output->addWidget(destination, 1);
    layout->addLayout(output);
    auto* warning = new QCheckBox("I will protect this unencrypted local copy");
    warning->setFocusPolicy(Qt::StrongFocus);
    warning->setObjectName("privateBackup");
    layout->addWidget(warning);
    auto* error = label("");
    error->setObjectName("backupError");
    error->hide();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto* save = buttons->addButton(restoring ? "&Restore copy" : "&Save backup",
                                    QDialogButtonBox::AcceptRole);
    save->setAutoDefault(false);
    save->setFocusPolicy(Qt::StrongFocus);
    save->setObjectName("confirmBackup");
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    layout->addWidget(buttons);
    auto data = std::make_shared<std::optional<mapp::RevisionBackup>>();
    auto enable = [=] {
        save->setEnabled(*data && warning->isChecked() && !destination->text().isEmpty());
        error->hide();
    };
    auto preview = [=](const QString& empty) {
        warning->setChecked(false);
        warning->setEnabled(data->has_value());
        enable();
        if (!*data) {
            summary->setText(empty);
            return;
        }
        const auto& item = **data;
        summary->setText(
            (restoring ? "Validated   ·   " : "") +
            QString("r%1   ·   %2 rows   ·   %3 skipped   ·   %4 evicted   ·   %5 notes")
                .arg(item.number())
                .arg(item.admitted())
                .arg(item.skipped())
                .arg(item.evicted())
                .arg(item.results()));
    };
    connect(destination, &QLineEdit::textChanged, dialog, enable);
    connect(warning, &QCheckBox::toggled, dialog, enable);
    if (restoring) {
        auto* source = new QLineEdit;
        source->setObjectName("backupSource");
        source->setPlaceholderText("Full local path to a .mapp-backup file");
        caption->setBuddy(source);
        line->addWidget(source, 1);
        auto* validate = new QPushButton("&Validate");
        validate->setFocusPolicy(Qt::StrongFocus);
        validate->setObjectName("validateBackup");
        line->addWidget(validate);
        auto clear = [=] {
            data->reset();
            preview("Validate a backup to review its contents before restoring.");
        };
        connect(source, &QLineEdit::textChanged, dialog, clear);
        connect(validate, &QPushButton::clicked, dialog, [=] {
            *data = validateBackup(source->text());
            preview("Cannot validate this file. Check its location, version and integrity.");
        });
        clear();
        QWidget::setTabOrder(source, validate);
        QWidget::setTabOrder(validate, destination);
        source->setFocus();
    } else {
        auto* choices = new QComboBox;
        choices->setFocusPolicy(Qt::StrongFocus);
        choices->setObjectName("backupRevision");
        caption->setBuddy(choices);
        line->addWidget(choices, 1);
        for (auto i = revisions.rbegin(); i != revisions.rend(); ++i) {
            choices->addItem(QString("Committed r%1").arg(i->number), qlonglong(i->number));
            if (*i == rows.revision())
                choices->setCurrentIndex(choices->count() - 1);
        }
        auto select = [=, this] {
            data->reset();
            try {
                if (project)
                    *data = project->backup({project->id(), choices->currentData().toLongLong()});
            } catch (const mapp::ProjectError&) {
            }
            preview("Cannot load this revision. Try a different one.");
        };
        connect(choices, &QComboBox::currentIndexChanged, dialog, select);
        select();
        QWidget::setTabOrder(choices, destination);
        choices->setFocus();
    }
    connect(buttons, &QDialogButtonBox::accepted, dialog, [=, this] {
        if (!dialog->isVisible() || !save->isEnabled() || !*data)
            return;
        const auto path = destination->text();
        if (!(restoring ? restoreBackup(**data, preferences, path)
                        : saveBackup(**data, preferences, path))) {
            error->setText(
                "Could not save. Check the suffix, free space and access. Choose an "
                "unused path outside settings on a local disk that supports hard links.");
            error->show();
            return;
        }
        dialog->accept();
        statusBar()->showMessage(restoring
                                     ? "Restored a new project. Use Open project to inspect it."
                                     : "Saved a private revision backup.");
    });
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(this, &Workspace::sourceChanging, dialog, &QDialog::reject);
    restoreFocusOnClose(dialog);
    dialog->open();
}
} // namespace desktop
