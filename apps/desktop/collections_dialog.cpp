#include "collections.hpp"
#include "project_tabs.hpp"
#include "workspace.hpp"
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace desktop {
namespace {
class CollectionDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        QStyledItemDelegate::paint(painter, option, index);
        if (!index.column() && option.state & QStyle::State_Selected)
            painter->fillRect(option.rect.left(), option.rect.top(), 3, option.rect.height(),
                              option.palette.highlightedText());
    }
};

QLabel* label(const QString& text, bool heading = false) {
    auto* out = new QLabel(text);
    out->setTextFormat(Qt::PlainText);
    auto font = out->font();
    font.setBold(heading);
    out->setFont(font);
    return out;
}

QString kindName(CollectionEntry::Kind kind) {
    switch (kind) {
    case CollectionEntry::observation:
        return "Observation";
    case CollectionEntry::comparison:
        return "Comparison";
    case CollectionEntry::note:
        return "Note";
    }
    return {};
}

struct Preview {
    QString description, text;
    std::optional<mapp::ComparisonNote> result;
};

Preview referencePreview(const CollectionEntry& entry, const mapp::Project& project,
                         const Rows& rows) {
    const Preview unavailable{"Source unavailable. The reference is still saved.", {}, {}};
    try {
        if (entry.kind == CollectionEntry::observation) {
            const Identity id{{project.id(), entry.revision}, size_t(entry.number)};
            // Use the immutable active snapshot even if a filter hides this ordinal.
            Snapshot other;
            const auto* record = rows.lookup(id);
            if (id.revision != rows.revision()) {
                other = project.load(id.revision);
                auto found = std::ranges::lower_bound(other.rows, id.ordinal, {}, &Record::ordinal);
                if (found != other.rows.end() && found->ordinal == id.ordinal)
                    record = &*found;
            }
            if (!record)
                return unavailable;
            return {QString::fromStdString(record->route) + "   ·   " + availability(*record),
                    record->body == mapp::har::BodyState::present
                        ? QString::fromStdString(record->text)
                        : QString{},
                    {}};
        }
        auto note = project.note(entry.number);
        if (note.source.number != entry.revision)
            return unavailable;
        const auto pin = note.selection.pin();
        Preview out{QString("A #%1   /   B #%2").arg(note.a).arg(note.b),
                    QString::fromStdString(note.name),
                    {}};
        if (entry.kind == CollectionEntry::note) {
            out.text += QString::fromStdString("   ·   " + note.author + "\n" + note.tags + "\n\n" +
                                               note.note);
        } else {
            out.text += QString("\n\nSaved profile #%1").arg(qint64(pin.id));
            if (!pin.name.empty())
                out.text += QString("   ·   %1 v%2")
                                .arg(QString::fromUtf8(pin.name.data(), qsizetype(pin.name.size())))
                                .arg(pin.version);
        }
        if (auto problem =
                mapp::check_profile(pin, mapp::Representation::text, mapp::Representation::text))
            out.description += "\n" + QString::fromUtf8(problem->explanation.data());
        else
            out.result = std::move(note);
        return out;
    } catch (const mapp::ProjectError&) {
        // A project copy can predate a referenced revision or result.
        return unavailable;
    }
}
} // namespace

void Workspace::showCollections() {
    if (!project)
        return;
    const auto owner = projectId();
    auto store = std::make_shared<CollectionStore>(preferences.collectionPath(owner), *project);
    const auto editable = store->writable();
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("collections");
    dialog->setWindowTitle("Collections");
    dialog->resize(780, 556);
    connect(this, &Workspace::sourceChanging, dialog, &QDialog::reject);
    restoreFocusOnClose(dialog);
    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    auto* top = new QHBoxLayout;
    layout->addLayout(top);
    auto combo = [](QHBoxLayout* line, const char* id, const char* description) {
        auto* box = new QComboBox;
        box->setObjectName(id);
        box->setAccessibleName(description);
        box->setFocusPolicy(Qt::StrongFocus);
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(12);
        line->addWidget(box, 1);
        return box;
    };
    auto button = [](QHBoxLayout* line, const char* id, const char* text) {
        auto* b = new QPushButton(text);
        b->setObjectName(id);
        b->setFocusPolicy(Qt::StrongFocus);
        b->setAutoDefault(false);
        if (line)
            line->addWidget(b);
        return b;
    };
    top->addWidget(label("Collections", true));
    auto* names = combo(top, "collectionNames", "Project collection");
    names->setPlaceholderText("No collections");
    auto* create = button(top, "newCollection", "&New…");
    auto* rename = button(top, "renameCollection", "Rename…");
    auto* drop = button(top, "deleteCollection", "Delete…");
    create->setEnabled(editable);

    auto divider = [layout] {
        auto* line = new QFrame;
        line->setFrameShape(QFrame::HLine);
        line->setForegroundRole(QPalette::Mid);
        layout->addWidget(line);
    };
    divider();
    auto* picker = new QHBoxLayout;
    layout->addLayout(picker);
    picker->addWidget(label("Reference"));
    auto* kind = combo(picker, "collectionKind", "Evidence type");
    for (auto k :
         {CollectionEntry::observation, CollectionEntry::comparison, CollectionEntry::note})
        kind->addItem(kindName(k));
    auto* observations =
        combo(picker, "collectionObservation", "Current History row by source number");
    auto* results = combo(picker, "collectionResult", "Saved notebook result");
    const auto source = rows.revision();
    observations->setPlaceholderText("No committed row");
    if (source.project == owner && source.number > 0) {
        for (int i = 0; i < rows.rowCount(); ++i) {
            if (const auto id = rows.at(i)) {
                observations->addItem(
                    QString("r%1   /   Row #%2").arg(source.number).arg(id->ordinal),
                    qint64(id->ordinal));
                if (id == chosen)
                    observations->setCurrentIndex(observations->count() - 1);
            }
        }
        if (observations->count() && observations->currentIndex() < 0)
            observations->setCurrentIndex(0);
    }
    results->setPlaceholderText("No saved result");
    try {
        for (const auto& note : project->notes())
            results->addItem(
                QString("r%1   /   Result #%2   ·   ").arg(note.source.number).arg(note.result) +
                    QString::fromStdString(note.name),
                qint64(note.result));
        if (results->count())
            results->setCurrentIndex(0);
    } catch (const mapp::ProjectError&) {
        results->setPlaceholderText("Cannot read notebook");
    }
    auto* add = button(picker, "addReference", "&Add to collection");
    auto* table = new QTableWidget(0, 4);
    table->setObjectName("collectionItems");
    table->setAccessibleName("Ordered collection references");
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setTabKeyNavigation(false);
    table->setItemDelegate(new CollectionDelegate(table));
    table->setHorizontalHeaderLabels({"Order", "Kind", "Revision", "Source"});
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    table->horizontalHeader()->setStretchLastSection(true);
    table->horizontalHeader()->setMinimumHeight(table->fontMetrics().height() + 14);
    table->setColumnWidth(0, 86);
    table->setColumnWidth(1, 180);
    table->setColumnWidth(2, 134);
    table->setShowGrid(false);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->hide();
    table->verticalHeader()->setDefaultSectionSize(table->fontMetrics().height() + 12);
    layout->addWidget(table, 3);

    auto* ordering = new QHBoxLayout;
    layout->addLayout(ordering);
    auto* counts = label({}, true);
    ordering->addWidget(counts, 1);
    auto* up = button(ordering, "collectionUp", "Move &up");
    auto* down = button(ordering, "collectionDown", "Move &down");
    auto* remove = button(ordering, "removeReference", "&Remove reference");
    divider();
    auto* detail = new QHBoxLayout;
    layout->addLayout(detail, 2);
    auto* section = new QVBoxLayout;
    detail->addLayout(section, 2);
    auto* title = label({}, true);
    title->setObjectName("collectionTitle");
    title->setWordWrap(true);
    section->addWidget(title);
    auto* description = label({});
    description->setObjectName("collectionDescription");
    description->setWordWrap(true);
    section->addWidget(description);
    section->addStretch();
    auto* open = button(nullptr, "openCollectionResult", "&Open comparison");
    section->addWidget(open, 0, Qt::AlignLeft);
    auto* details = new QPlainTextEdit;
    details->setObjectName("collectionPreview");
    details->setAccessibleName("Reference preview");
    auto fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    fixed.setStyleHint(QFont::Monospace);
    fixed.setFixedPitch(true);
    details->setFont(fixed);
    details->setMaximumHeight(details->fontMetrics().lineSpacing() * 9 + 20);
    details->setReadOnly(true);
    details->setTabChangesFocus(true);
    details->setLineWrapMode(QPlainTextEdit::NoWrap);
    details->document()->setDocumentMargin(10);
    detail->addWidget(details, 3);

    auto* bottom = new QHBoxLayout;
    auto* message = label({});
    message->setObjectName("collectionStatus");
    message->setWordWrap(true);
    bottom->addWidget(message, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    buttons->button(QDialogButtonBox::Close)->setAutoDefault(false);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    bottom->addWidget(buttons);
    layout->addLayout(bottom);
    auto current = [=, this] { return dialog->isVisible() && project && project->id() == owner; };
    auto updatePicker = [=] {
        const auto row = kind->currentIndex() == CollectionEntry::observation;
        observations->setVisible(row);
        results->setVisible(!row);
        add->setEnabled(editable && names->currentIndex() >= 0 &&
                        (row ? observations : results)->currentIndex() >= 0);
    };
    connect(kind, &QComboBox::currentIndexChanged, dialog, updatePicker);
    for (auto* box : {kind, observations, results})
        box->setEnabled(editable);

    auto selected = std::make_shared<std::optional<mapp::ComparisonNote>>();
    auto inspect = [=, this] {
        const int row = table->currentRow();
        selected->reset();
        open->setEnabled(false);
        details->clear();
        remove->setEnabled(editable && row >= 0);
        up->setEnabled(editable && row > 0);
        down->setEnabled(editable && row >= 0 && row + 1 < table->rowCount());
        if (row < 0) {
            title->setText(store->available() ? "No references" : "Collections unavailable");
            description->setText(
                !editable        ? "Nothing to preview."
                : names->count() ? "Choose an observation, comparison or note and press Add."
                                 : "Create a collection to organize evidence from this project.");
            return;
        }
        const auto entry = store->entries().value(names->currentText()).at(row);
        title->setText(QString("%1   /   r%2   ·   #%3")
                           .arg(kindName(entry.kind))
                           .arg(entry.revision)
                           .arg(entry.number));
        auto content = referencePreview(entry, *project, rows);
        if (content.result) {
            const auto problem = projectTabs->addProblem();
            if (!problem.isEmpty())
                content.description += "\n" + problem;
            *selected = std::move(content.result);
            open->setEnabled(problem.isEmpty());
        }
        description->setText(content.description);
        details->setPlainText(content.text);
    };
    details->setTextInteractionFlags(Qt::NoTextInteraction);
    details->setContextMenuPolicy(Qt::NoContextMenu);
    connect(open, &QPushButton::clicked, dialog, [=, this] {
        if (!current() || !*selected)
            return;
        const auto note = **selected;
        dialog->accept();
        if (projectId() == note.source.project)
            projectTabs->add(&note);
    });
    connect(table, &QTableWidget::currentCellChanged, dialog, [=] {
        if (current())
            inspect();
    });

    auto populate = [=](int row) {
        const QSignalBlocker block(table);
        table->setRowCount(0);
        const auto entries = store->entries().value(names->currentText());
        table->setRowCount(int(entries.size()));
        for (int i = 0; i < entries.size(); ++i) {
            const auto& entry = entries[i];
            const auto reference =
                entry.kind == CollectionEntry::observation ? "Row #%1" : "Result #%1";
            int column = 0;
            for (const auto& text :
                 {QString::number(i + 1), kindName(entry.kind), QString("r%1").arg(entry.revision),
                  QString(reference).arg(entry.number)}) {
                auto* cell = new QTableWidgetItem(text);
                if (column != 1)
                    cell->setFont(fixed);
                table->setItem(i, column++, cell);
            }
        }
        counts->setText(
            QString("%1 reference%2").arg(entries.size()).arg(entries.size() == 1 ? "" : "s"));
        if (!entries.isEmpty())
            table->setCurrentCell(std::clamp(row, 0, table->rowCount() - 1), 0);
        drop->setEnabled(editable && names->count());
        rename->setEnabled(editable && names->count());
        updatePicker();
        inspect();
        message->setText(
            !store->available() ? "Cannot read collections. The file is unchanged."
            : editable ? "Changes save locally. Removing a reference keeps the original evidence."
                       : "Read-only project. Collection changes are disabled.");
    };
    auto refresh = [=](const QString& name, int row) {
        const QSignalBlocker block(names);
        names->clear();
        names->addItems(store->entries().keys());
        if (names->count())
            names->setCurrentIndex(std::max(0, names->findText(name)));
        populate(row);
    };
    connect(names, &QComboBox::currentIndexChanged, dialog, [=] { populate(0); });
    auto commit = [=, this](Collections next, const QString& name, int row, const QString& action) {
        if (!current())
            return;
        const auto problem = store->replace(std::move(next), edits, action);
        if (!problem.isEmpty()) {
            message->setText(problem);
            return;
        }
        refresh(name, row);
        if (table->rowCount())
            table->setFocus();
    };

    auto askName = [=](QString prior) {
        auto* prompt = new QInputDialog(dialog);
        prompt->setAttribute(Qt::WA_DeleteOnClose);
        prompt->setWindowTitle(prior.isEmpty() ? "New collection" : "Rename collection");
        prompt->setLabelText("Collection name (1–80 characters)\nNames and references are stored "
                             "locally in plain text.");
        prompt->setTextValue(prior);
        connect(prompt, &QDialog::finished, dialog, [=] {
            if (current())
                dialog->activateWindow();
        });
        connect(prompt, &QInputDialog::textValueSelected, dialog, [=](QString name) {
            name = name.trimmed();
            if (name.isEmpty() || store->entries().contains(name)) {
                message->setText("Choose an unused collection name.");
                return;
            }
            auto next = store->entries();
            next.insert(name, next.take(prior));
            commit(std::move(next), name, prior.isEmpty() ? 0 : table->currentRow(),
                   prior.isEmpty() ? "create collection" : "rename collection");
        });
        prompt->open();
    };
    connect(create, &QPushButton::clicked, dialog, [=] { askName({}); });
    connect(rename, &QPushButton::clicked, dialog, [=] { askName(names->currentText()); });
    connect(drop, &QPushButton::clicked, dialog, [=] {
        auto* box = new QMessageBox(QMessageBox::Question, "Delete collection", {},
                                    QMessageBox::Yes | QMessageBox::Cancel, dialog);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setTextFormat(Qt::PlainText);
        const auto name = names->currentText();
        box->setText(
            QString("Delete “%1” and its references? Original evidence will be kept.").arg(name));
        box->setDefaultButton(QMessageBox::Cancel);
        connect(box, &QMessageBox::finished, dialog, [=](int result) {
            if (result == QMessageBox::Yes) {
                auto next = store->entries();
                next.remove(name);
                commit(std::move(next), {}, 0, "delete collection");
            }
        });
        box->open();
    });
    connect(add, &QPushButton::clicked, dialog, [=, this] {
        if (!current())
            return;
        CollectionEntry entry{static_cast<CollectionEntry::Kind>(kind->currentIndex()),
                              source.number, observations->currentData().toLongLong()};
        if (entry.kind != CollectionEntry::observation) {
            entry.number = results->currentData().toLongLong();
            try {
                entry.revision = project->note(entry.number).source.number;
            } catch (const mapp::ProjectError&) {
                message->setText("Result unavailable. Reopen Collections to refresh the list.");
                return;
            }
        }
        auto next = store->entries();
        const auto name = names->currentText();
        next[name].append(entry);
        commit(std::move(next), name, table->rowCount(), "add collection reference");
    });
    auto move = [=](int delta) {
        const int sourceRow = table->currentRow();
        if (sourceRow < 0 || sourceRow + delta < 0 || sourceRow + delta >= table->rowCount())
            return;
        auto next = store->entries();
        const auto name = names->currentText();
        if (!delta)
            next[name].removeAt(sourceRow);
        else
            next[name].move(sourceRow, sourceRow + delta);
        commit(std::move(next), name, sourceRow + delta,
               delta ? "reorder collection" : "remove collection reference");
    };
    connect(up, &QPushButton::clicked, dialog, [=] { move(-1); });
    connect(down, &QPushButton::clicked, dialog, [=] { move(1); });
    connect(remove, &QPushButton::clicked, dialog, [=] { move(0); });
    new QShortcut(Qt::CTRL | Qt::Key_Up, table, [up] { up->click(); }, Qt::WidgetShortcut);
    new QShortcut(Qt::CTRL | Qt::Key_Down, table, [down] { down->click(); }, Qt::WidgetShortcut);
    refresh({}, 0);
    dialog->open();
    dialog->activateWindow();
    if (names->count())
        names->setFocus();
    else if (editable)
        create->setFocus();
}
} // namespace desktop
