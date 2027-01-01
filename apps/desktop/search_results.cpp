#include "search_results.hpp"
#include "clipboard.hpp"
#include "mapp/search_fields.hpp"
#include <QFontDatabase>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QShortcut>
#include <QStyledItemDelegate>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace desktop {
namespace {
class ResultDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        return QStyledItemDelegate::sizeHint(option, index) + QSize(0, 6);
    }
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        QStyledItemDelegate::paint(painter, option, index);
        if (index.column() == 0 && (option.state & QStyle::State_Selected))
            painter->fillRect(option.rect.left(), option.rect.top(), 2, option.rect.height(),
                              option.palette.highlightedText());
    }
};
} // namespace

SearchResults::SearchResults(const mapp::Project* project,
                             std::shared_ptr<const mapp::har::Snapshot> source, qint64 revision)
    : project(project), source(std::move(source)), revision(revision), list(new QTreeWidget),
      preview(new QPlainTextEdit), toggle(new QPushButton), location(new QLabel) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    list->setAccessibleName("Matches by source and record");
    list->setHeaderLabels({"Source", "Record", "Matches"});
    list->setRootIsDecorated(false);
    list->setUniformRowHeights(true);
    list->setAlternatingRowColors(true);
    list->setItemDelegate(new ResultDelegate(list));
    list->header()->setStretchLastSection(false);
    list->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    list->header()->setMinimumHeight(list->fontMetrics().height() + 8);
    list->headerItem()->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
    layout->addWidget(list, 1);

    auto* bar = new QHBoxLayout;
    layout->addLayout(bar);
    location->setObjectName("searchLocation");
    location->setTextFormat(Qt::PlainText);
    location->setWordWrap(true);
    auto font = location->font();
    font.setBold(true);
    list->header()->setFont(font);
    location->setFont(font);
    bar->addWidget(location, 1);
    auto* previous = new QPushButton("Previous  ⇧F3");
    auto* next = new QPushButton("Next  F3");
    for (auto* button : {previous, next, toggle}) {
        button->setAutoDefault(false);
        button->setFocusPolicy(Qt::StrongFocus);
        bar->addWidget(button);
    }

    preview->setObjectName("searchSource");
    preview->setReadOnly(true);
    preview->setTabChangesFocus(true);
    auto fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    fixed.setStyleHint(QFont::Monospace);
    fixed.setFixedPitch(true);
    preview->setFont(fixed);
    preview->document()->setDocumentMargin(10);
    preview->setLineWrapMode(QPlainTextEdit::NoWrap);
    layout->addWidget(preview, 1);

    connect(list, &QTreeWidget::currentItemChanged, this, [this] {
        fields.clear();
        if (preview->isVisible())
            open();
    });
    connect(list, &QTreeWidget::itemActivated, this, &SearchResults::open);
    for (auto key : {Qt::Key_Return, Qt::Key_Enter})
        new QShortcut(key, list, [this] { open(); }, Qt::WidgetShortcut);
    connect(toggle, &QPushButton::clicked, this,
            [this] { preview->isVisible() ? back() : open(); });
    connect(previous, &QPushButton::clicked, this, [this] { step(false); });
    connect(next, &QPushButton::clicked, this, [this] { step(true); });
    new QShortcut(Qt::SHIFT | Qt::Key_F3, this, [previous] { previous->click(); });
    new QShortcut(Qt::Key_F3, this, [next] { next->click(); });
    new QShortcut(Qt::Key_Escape, preview, [this] { back(); });
    clear();
}

void SearchResults::reviewSelectionOn(Workspace* owner, QDialog* dialog) {
    reviewCopyOn(preview, [this, owner, dialog] {
        const auto row = list->currentIndex().row();
        if (row >= 0 && preview->isVisible())
            reviewSearchSelection(owner, dialog, preview->textCursor().selectedText(),
                                  hits.at(size_t(row)).note != 0);
    });
}

void SearchResults::clear() {
    preview->hide();
    preview->clear();
    preview->setAccessibleName({});
    list->clear();
    fields.clear();
    hits.clear();
    matcher = {};
    location->clear();
    toggle->setText("Open result  ↵");
    setEnabled(false);
}

void SearchResults::append(qint64 number, size_t ordinal, qint64 note, quint64 count,
                           const QStringMatcher& query) {
    const auto origin = number ? QString("r%1").arg(number) : QString("Session");
    const auto item = note ? QString("Note #%1").arg(note) : QString("Row #%1").arg(ordinal);
    hits.push_back({number, ordinal, note, count});
    auto* row = new QTreeWidgetItem(list, {origin, item, QString::number(count)});
    row->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
    row->setFont(2, preview->font());
    if (hits.size() == 1) {
        matcher = query;
        setEnabled(true);
        list->setCurrentItem(row);
    }
}

// Read only the chosen record's searchable fields. A History filter, sort or page
// cannot change its ordinal. Never retain views into the scan's temporary revision.
void SearchResults::load(const Hit& hit) {
    auto collect = [this](const std::string& field) {
        fields.push_back(QString::fromUtf8(field.data(), qsizetype(field.size())));
    };
    if (hit.note) {
        const auto note = project->note(hit.note);
        if (note.source.number == hit.revision)
            mapp::for_each_search_field(note, collect);
    } else {
        const auto read = [&](const mapp::har::Snapshot& snapshot) {
            const auto row =
                std::ranges::find(snapshot.rows, hit.ordinal, &mapp::har::Record::ordinal);
            if (row != snapshot.rows.end())
                mapp::for_each_search_field(*row, collect);
        };
        if (hit.revision == revision && source)
            read(*source);
        else if (project)
            read(project->load({project->id(), hit.revision}));
    }
}

void SearchResults::open() {
    auto* row = list->currentItem();
    if (!row)
        return;
    if (preview->isHidden()) {
        savedScroll = {list->horizontalScrollBar()->value(), list->verticalScrollBar()->value()};
        savedIndex = list->currentIndex().row();
        toggle->setText("Back to results  Esc");
        preview->show();
        layout()->activate();
    }
    preview->clear();
    preview->setFocus();
    list->scrollToItem(row);
    const auto& hit = hits[list->currentIndex().row()];
    const auto identity = row->text(0) + "  ·  " + row->text(1);
    try {
        if (fields.empty())
            load(hit);
    } catch (const mapp::ProjectError&) {
        fields.clear();
    }

    // Keep an occurrence number, not an array of offsets per match. Use the
    // scanner's exact literal, case mode and non-overlapping stride.
    auto skip = hit.occurrence;
    const auto length = matcher.pattern().size();
    for (qsizetype i = 0; i < fields.size(); ++i) {
        const auto& field = fields.at(i);
        qsizetype start = 0;
        while ((start = matcher.indexIn(field, start)) >= 0) {
            if (skip) {
                --skip;
                start += length;
                continue;
            }
            location->setText(identity + QString("  ·  Field %1  ·  Match %2 of %3")
                                             .arg(i + 1)
                                             .arg(hit.occurrence + 1)
                                             .arg(hit.count));
            preview->setAccessibleName(location->text());
            // CRLF is normalized on insertion. Measure in document positions.
            QTextCursor cursor(preview->document());
            cursor.insertText(field.left(start));
            const int begin = cursor.position();
            cursor.insertText(field.mid(start, length));
            const int end = cursor.position();
            cursor.insertText(field.mid(start + length));
            cursor.setPosition(begin);
            cursor.setPosition(end, QTextCursor::KeepAnchor);
            preview->setTextCursor(cursor);
            preview->centerCursor();
            return;
        }
    }
    location->setText(identity + "  ·  Source unavailable");
    preview->setAccessibleName(location->text());
}

void SearchResults::step(bool forward) {
    const auto index = list->currentIndex().row();
    if (index < 0)
        return;
    auto& hit = hits[index];
    if (preview->isVisible() && (forward ? hit.occurrence + 1 == hit.count : hit.occurrence == 0)) {
        const int size = list->topLevelItemCount();
        const int next = (index + (forward ? 1 : size - 1)) % size;
        hits[next].occurrence = forward ? 0 : hits[next].count - 1;
        if (next != index) {
            list->setCurrentItem(list->topLevelItem(next));
            return; // currentItemChanged opens the new record.
        }
    } else if (preview->isVisible()) {
        if (forward)
            ++hit.occurrence;
        else
            --hit.occurrence;
    }
    open();
}

void SearchResults::back() {
    preview->hide();
    toggle->setText("Open result  ↵");
    location->clear();
    layout()->activate();
    list->setFocus();
    list->horizontalScrollBar()->setValue(savedScroll.x());
    list->verticalScrollBar()->setValue(savedScroll.y());
    if (list->currentIndex().row() != savedIndex)
        list->scrollToItem(list->currentItem());
}
} // namespace desktop
