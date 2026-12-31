#include "mapp/search_fields.hpp"
#include "saved_search.hpp"
#include "workspace.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QFrame>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStatusBar>
#include <QStringMatcher>
#include <QTableView>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace desktop {
namespace {
enum Scope { selection, snapshot, project, pinned };
constexpr int listLimit = 200;

// All SQLite calls stay on the owning thread. Only this scan owns the loaded
// project revision or notebook result backing its current field views.
struct Scan {
    QStringMatcher matcher;
    std::shared_ptr<const Snapshot> source;
    std::span<const Record> rows;
    mapp::TextSources saved;
    std::optional<SearchFilter> filter;
    std::size_t pinnedOrdinal = 0;
    std::size_t nextRevision = 0, nextNote = 0;
    std::optional<mapp::ComparisonNote> note;
    qint64 revision = 0;
    std::size_t ordinal = 0;
    std::vector<std::string_view> fields;
    QString text;
    qsizetype offset = 0;
    quint64 occurrences = 0, matches = 0, hits = 0;

    // One transition per step, including empty revisions. Search each field
    // independently and yield during long runs of repeated matches.
    bool step(const mapp::Project* file, QTreeWidget* results) {
        if (!text.isEmpty()) {
            const auto length = matcher.pattern().size();
            for (int i = 0; i < 1024; ++i) {
                const auto found = matcher.indexIn(text, offset);
                if (found < 0) {
                    text.clear();
                    break;
                }
                ++occurrences;
                offset = found + length;
            }
            return true;
        }
        if (!fields.empty()) {
            const auto field = fields.back();
            fields.pop_back();
            text = QString::fromUtf8(field.data(), qsizetype(field.size()));
            offset = 0;
            return true;
        }
        if (occurrences) {
            matches += occurrences;
            ++hits;
            if (hits <= listLimit) {
                const auto origin = revision ? QString("r%1").arg(revision) : QString("Session");
                const auto item =
                    note ? QString("Note #%1").arg(note->result) : QString("Row #%1").arg(ordinal);
                new QTreeWidgetItem(results, {origin, item, QString::number(occurrences)});
            }
            occurrences = 0;
        }
        auto collect = [this](const std::string& field) {
            if (!field.empty())
                fields.emplace_back(field);
        };
        if (!rows.empty()) {
            ordinal = rows.front().ordinal;
            if (!filter || filter->rules.matches(rows.front(), source->policy == "desktop-pair-v1",
                                                 filter->route))
                mapp::for_each_search_field(rows.front(), collect);
            rows = rows.subspan(1);
        } else if (nextRevision < saved.revisions.size()) {
            const auto& key = saved.revisions[nextRevision++];
            revision = key.number;
            source.reset();
            source = std::make_shared<const Snapshot>(file->load(key));
            rows = source->rows;
            if (pinnedOrdinal) {
                const auto found = std::ranges::find(rows, pinnedOrdinal, &Record::ordinal);
                if (found == rows.end())
                    throw mapp::ProjectError{};
                rows = {&*found, 1};
            }
        } else if (nextNote < saved.results.size()) {
            note = file->note(saved.results[nextNote++]);
            revision = note->source.number;
            mapp::for_each_search_field(*note, collect);
        } else {
            return false;
        }
        return true;
    }
};

class TextSearch final : public QDialog {
    QLineEdit* term = new QLineEdit;
    QComboBox* scope = new QComboBox;
    QCheckBox* matchCase = new QCheckBox("Match &case");
    QCheckBox* useFilter = new QCheckBox;
    SearchFilter liveFilter, activeFilter;
    SavedSearchBar* savedBar = nullptr;
    QLabel* status = new QLabel;
    QTreeWidget* results = new QTreeWidget;
    QPushButton* search;
    QPushButton* cancel;
    const mapp::Project* file;
    std::shared_ptr<const Snapshot> source;
    qint64 revision;
    const Record* selected;
    std::optional<Scan> scan;
    quint64 generation = 0;

    void reset() {
        ++generation;
        scan.reset();
        cancel->setEnabled(false);
        search->setEnabled(!term->text().isEmpty());
        results->clear();
        status->setText("Enter literal text and press Return to search.");
    }

    void report(QString state, bool finished) {
        QString summary = QString("%1    ·    %2 %3 in %4 %5")
                              .arg(state)
                              .arg(scan->matches)
                              .arg(scan->matches == 1 ? "match" : "matches")
                              .arg(scan->hits)
                              .arg(scan->hits == 1 ? "record" : "records");
        if (scan->hits > listLimit)
            summary += QString("    ·    Showing first %1").arg(listLimit);
        status->setText(summary);
        if (finished) {
            ++generation;
            scan.reset();
            cancel->setEnabled(false);
            search->setEnabled(true);
        }
    }

    void advance() {
        QElapsedTimer clock;
        clock.start();
        try {
            for (int i = 0; i < 512 && clock.elapsed() < 8; ++i) {
                if (!scan->step(file, results)) {
                    report("Complete", true);
                    return;
                }
            }
        } catch (const mapp::ProjectError&) {
            report(scope->currentData().toInt() == pinned
                       ? "Incomplete · Pinned source unavailable. Choose Project to search current "
                         "sources"
                       : "Incomplete · Cannot read a saved source",
                   true);
            return;
        }
        report("Incomplete · Searching", false);
        QTimer::singleShot(0, this, [this, ticket = generation] {
            if (ticket == generation && scan)
                advance();
        });
    }

    std::optional<SavedSearch> capture() const {
        if (!isVisible() || term->text().isEmpty())
            return {};
        SavedSearch item;
        const int target = scope->currentData().toInt();
        if (target == pinned) {
            item = *savedBar->current();
        } else if (target == project) {
            try {
                item.sources = file->text_sources();
            } catch (const mapp::ProjectError&) {
                return {};
            }
        } else {
            if (!revision)
                return {};
            item.sources.revisions.push_back({file->id(), revision});
            item.target = target == selection ? SavedSearch::selection : SavedSearch::snapshot;
            if (target == selection)
                item.ordinal = selected->ordinal;
        }
        item.term = term->text();
        item.matchCase = matchCase->isChecked();
        item.filter.reset();
        if (useFilter->isChecked())
            item.filter = activeFilter;
        return item;
    }

    void choose(const SavedSearch* saved) {
        scope->removeItem(scope->findData(pinned));
        if (saved) {
            scope->addItem(saved->scopeLabel(), pinned);
            scope->setCurrentIndex(scope->findData(pinned));
        } else {
            scope->setCurrentIndex(std::max(0, scope->findData(snapshot)));
        }
        term->setText(saved ? saved->term : QString{});
        matchCase->setChecked(saved && saved->matchCase);
        activeFilter = saved && saved->filter ? *saved->filter : liveFilter;
        const auto description = activeFilter.summary();
        useFilter->setText(useFilter->fontMetrics()
                               .elidedText(description, Qt::ElideRight, 600)
                               .replace("&", "&&"));
        useFilter->setAccessibleDescription(description);
        useFilter->setToolTip("<qt>" + description.toHtmlEscaped() + "</qt>");
        useFilter->setVisible(!activeFilter.route.isEmpty() || !activeFilter.rules.groups.empty());
        useFilter->setChecked(saved && saved->filter);
        reset();
    }

    void start() {
        if (term->text().isEmpty() || !isVisible())
            return;
        reset();
        scan.emplace();
        scan->matcher = QStringMatcher(term->text(), matchCase->isChecked() ? Qt::CaseSensitive
                                                                            : Qt::CaseInsensitive);
        if (useFilter->isChecked())
            scan->filter = activeFilter;
        if (scope->currentData().toInt() == pinned) {
            const auto* saved = savedBar->current();
            scan->saved = saved->sources;
            scan->pinnedOrdinal = saved->ordinal;
        } else if (scope->currentData().toInt() == project) {
            try {
                scan->saved = file->text_sources();
            } catch (const mapp::ProjectError&) {
                report("Incomplete · Cannot list saved sources", true);
                return;
            }
        } else {
            scan->source = source;
            scan->revision = revision;
            if (scope->currentData().toInt() == selection)
                scan->rows = {selected, 1};
            else
                scan->rows = source->rows;
        }
        if (scan->filter)
            scan->saved.results.clear(); // Notebook entries have no History row to filter.
        search->setEnabled(false);
        cancel->setEnabled(true);
        advance();
    }

  public:
    TextSearch(Workspace* owner, const Rows& history, const Record* row, const mapp::Project* db,
               const QString& storage, SearchFilter filter)
        : QDialog(owner), liveFilter(std::move(filter)), file(db), source(history.sharedSnapshot()),
          revision(file && history.revision().project == file->id() ? history.revision().number
                                                                    : 0),
          selected(row) {
        setObjectName("textSearch");
        setWindowTitle("Search text");
        setAttribute(Qt::WA_DeleteOnClose);
        resize(740, 448);
        auto* layout = new QVBoxLayout(this);
        auto* form = new QHBoxLayout;
        layout->addLayout(form);
        auto* findLabel = new QLabel("&Find");
        findLabel->setBuddy(term);
        form->addWidget(findLabel);
        term->setPlaceholderText("Literal text");
        term->setAccessibleName("Find");
        form->addWidget(term, 1);
        form->addWidget(matchCase);
        auto* scopeLabel = new QLabel("Sc&ope");
        scopeLabel->setBuddy(scope);
        form->addWidget(scopeLabel);
        scope->setAccessibleName("Scope");
        form->addWidget(scope);
        useFilter->setObjectName("searchFilter");
        layout->addWidget(useFilter);
        if (file) {
            auto* divider = new QFrame;
            divider->setFrameShape(QFrame::HLine);
            divider->setForegroundRole(QPalette::Mid);
            layout->insertWidget(0, divider);
            savedBar = new SavedSearchBar(storage, *file);
            savedBar->capture = [this] { return capture(); };
            savedBar->select = [this](const SavedSearch* saved) { choose(saved); };
            layout->insertWidget(0, savedBar);
        }
        if (selected)
            scope->addItem(QString("Selection · History row #%1").arg(row->ordinal), selection);
        if (source && !source->rows.empty())
            scope->addItem(revision ? QString("Snapshot · r%1").arg(revision)
                                    : "Snapshot · current session",
                           snapshot);
        if (file)
            scope->addItem("Project · all saved revisions and notes", project);
        status->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        status->setWordWrap(true);
        status->setTextFormat(Qt::PlainText);
        status->setObjectName("searchStatus");
        layout->addWidget(status);
        results->setAccessibleName("Matches by source and record");
        results->setHeaderLabels({"Source", "Record", "Matches"});
        results->setRootIsDecorated(false);
        results->setUniformRowHeights(true);
        results->header()->setSectionResizeMode(QHeaderView::Stretch);
        layout->addWidget(results, 1);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        search = buttons->addButton("&Search", QDialogButtonBox::ActionRole);
        search->setFocusPolicy(Qt::StrongFocus);
        cancel = buttons->addButton("Cancel search", QDialogButtonBox::ActionRole);
        cancel->setObjectName("cancelSearch");
        cancel->setFocusPolicy(Qt::StrongFocus);
        for (auto* button : buttons->findChildren<QPushButton*>())
            button->setAutoDefault(false);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(search, &QPushButton::clicked, this, &TextSearch::start);
        connect(term, &QLineEdit::returnPressed, search, &QPushButton::click);
        connect(cancel, &QPushButton::clicked, this, [this] {
            if (scan)
                report("Incomplete · Canceled", true);
        });
        connect(term, &QLineEdit::textChanged, this, &TextSearch::reset);
        connect(scope, &QComboBox::currentIndexChanged, this, &TextSearch::reset);
        connect(matchCase, &QCheckBox::toggled, this, &TextSearch::reset);
        connect(useFilter, &QCheckBox::toggled, this, &TextSearch::reset);
        connect(this, &QDialog::finished, this, &TextSearch::reset);
        connect(owner, &Workspace::sourceChanging, this, &QDialog::reject);
        choose(nullptr);
        term->setFocus();
    }
};
} // namespace

void Workspace::searchText() {
    if (!project && (!rows.hasSource() || rows.snapshot().rows.empty())) {
        statusBar()->showMessage("Open a source or a saved project before searching.");
        return;
    }
    const auto id = rows.at(history->currentIndex().row());
    auto* dialog = new TextSearch(this, rows, id ? rows.lookup(*id) : nullptr, project.get(),
                                  preferences.searchPath(projectId()), {filter->text(), rules});
    restoreFocusOnClose(dialog);
    dialog->open();
    dialog->activateWindow();
}
} // namespace desktop
