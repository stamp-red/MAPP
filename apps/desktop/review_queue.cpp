#include "review_queue.hpp"
#include "preferences.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPushButton>
#include <QShortcut>
#include <QStyledItemDelegate>
#include <QVBoxLayout>

namespace desktop {
namespace {
class NoteDelegate final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        return QStyledItemDelegate::sizeHint(option, index) + QSize(0, 12);
    }
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        auto body = option;
        body.rect.adjust(7, 0, 0, 0);
        QStyledItemDelegate::paint(painter, body, index);
        if (option.state & QStyle::State_Selected)
            painter->fillRect(option.rect.left(), option.rect.top(), 3, option.rect.height(),
                              option.palette.highlightedText());
        else {
            auto line = option.palette.text().color();
            line.setAlpha(25);
            painter->fillRect(option.rect.left(), option.rect.bottom(), option.rect.width(), 1,
                              line);
        }
    }
};
} // namespace

QString notebookProfileName(mapp::SavedProfile profile) {
    using mapp::SavedProfile;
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

ReviewQueue::ReviewQueue(QWidget* parent, const mapp::Project& project, const Preferences& prefs,
                         const QString& title, Notes saved, qint64 latestRevision,
                         ProjectEdits& history)
    : QWidget(parent), notes(std::move(saved)), latest(latestRevision),
      collections(prefs.collectionPath(project.id()), project),
      reviews(prefs.reviewPath(project.id()), project), edits(history) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(9);
    auto* heading = new QLabel(title);
    heading->setObjectName("notebookProject");
    auto font = heading->font();
    font.setBold(true);
    heading->setFont(font);
    layout->addWidget(heading);

    auto selector = [&](QString id, QString label, QKeySequence key) {
        auto* box = new QComboBox;
        box->setObjectName(id);
        box->setAccessibleName(label);
        box->setToolTip(label + "  ·  " + key.toString(QKeySequence::NativeText));
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(12);
        box->setFocusPolicy(Qt::StrongFocus);
        new QShortcut(key, this, [box] { box->setFocus(); });
        layout->addWidget(box);
        return box;
    };
    collection = selector("noteCollection", "Collection", Qt::CTRL | Qt::Key_G);
    collection->addItem(collections.available() ? "All project notes" : "Collections unavailable");
    collection->addItems(collections.entries().keys());
    collection->setEnabled(collection->count() > 1);
    state = selector("reviewFilter", "Review state", Qt::CTRL | Qt::Key_T);
    state->addItems({"All states", "Open", "Resolved"});
    state->setEnabled(reviews.available());
    search = new QLineEdit;
    search->setObjectName("noteFilter");
    search->setPlaceholderText("Find name, tag or author");
    search->setAccessibleName("Find snapshot by name, tag or author");
    layout->addWidget(search);
    onlyBookmarks = new QCheckBox("&Bookmarks only");
    onlyBookmarks->setObjectName("onlyBookmarks");
    layout->addWidget(onlyBookmarks);
    snapshots = new QListWidget;
    snapshots->setObjectName("snapshots");
    snapshots->setAccessibleName("Comparison snapshots, newest first");
    snapshots->setItemDelegate(new NoteDelegate(snapshots));
    snapshots->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    snapshots->setTextElideMode(Qt::ElideRight);
    layout->addWidget(snapshots, 1);
    new QShortcut(Qt::CTRL | Qt::Key_L, this, [this] { snapshots->setFocus(); });
    for (const auto& note : *notes) {
        auto* item = new QListWidgetItem(snapshots);
        item->setData(Qt::UserRole,
                      QString::fromStdString(note.name + "\n" + note.author + "\n" + note.tags));
        describe(snapshots->count() - 1);
    }
    count = new QLabel;
    count->setObjectName("reviewCount");
    count->setText(QString("%1 of %1 shown").arg(snapshots->count()));
    layout->addWidget(count);
    toggle = new QPushButton;
    toggle->setObjectName("toggleReview");
    toggle->setFocusPolicy(Qt::StrongFocus);
    toggle->setAutoDefault(false);
    layout->addWidget(toggle);
    message = new QLabel;
    message->setObjectName("reviewStatus");
    message->setWordWrap(true);
    message->setText(!reviews.available() ? "Cannot read review states. The file is unchanged."
                     : reviews.writable() ? "Review states save locally."
                                          : "Read-only project.");
    layout->addWidget(message);
    connect(search, &QLineEdit::textChanged, this, [this] { filter(); });
    connect(onlyBookmarks, &QCheckBox::toggled, this, [this] { filter(); });
    for (auto* box : {collection, state})
        connect(box, &QComboBox::currentIndexChanged, this, [this] { filter(); });
    connect(snapshots, &QListWidget::currentRowChanged, this, &ReviewQueue::updateToggle);
    connect(toggle, &QPushButton::clicked, this, &ReviewQueue::changeState);
    auto* change = new QShortcut(Qt::CTRL | Qt::Key_R, this, [this] { toggle->click(); });
    change->setAutoRepeat(false);
    // The notebook connects its preview before selecting the first row.
    updateToggle();
}

void ReviewQueue::describe(int row) {
    const auto& note = notes->at(size_t(row));
    const auto status = !reviews.available()     ? "Unavailable"
                        : reviews.resolved(note) ? "Resolved"
                                                 : "Open";
    auto text = QString("#%1   ").arg(note.result) + QString::fromStdString(note.name).simplified();
    text += QString("\nr%1   ·   %2").arg(note.source.number).arg(status);
    if (note.source.number < latest)
        text += "   ·   Outdated";
    text += "\n" + notebookProfileName(note.selection.profile);
    if (note.bookmarked)
        text += "   ·   Bookmarked";
    snapshots->item(row)->setText(text);
    snapshots->item(row)->setToolTip(text.toHtmlEscaped());
}

void ReviewQueue::filter(int preferred) {
    // A comparison reference isn't a note. Multiple references to the same note
    // share one state, and an unavailable revision must not match by result alone.
    std::set<ReviewKey> included;
    const bool grouped = collection->currentIndex() > 0;
    if (grouped)
        for (const auto& entry : collections.entries().value(collection->currentText()))
            if (entry.kind == CollectionEntry::note)
                included.emplace(entry.revision, entry.number);
    int first = -1, visible = 0;
    const auto query = search->text().trimmed();
    for (int i = 0; i < snapshots->count(); ++i) {
        const auto& note = notes->at(size_t(i));
        auto* item = snapshots->item(i);
        const bool match =
            (!grouped || included.contains({note.source.number, note.result})) &&
            (!state->currentIndex() || state->currentIndex() == (reviews.resolved(note) ? 2 : 1)) &&
            (!onlyBookmarks->isChecked() || note.bookmarked) &&
            item->data(Qt::UserRole).toString().contains(query, Qt::CaseInsensitive);
        item->setHidden(!match);
        if (match) {
            ++visible;
            if (first < 0 || preferred == i)
                first = i;
        }
    }
    snapshots->setCurrentRow(first);
    count->setText(QString("%1 of %2 shown").arg(visible).arg(snapshots->count()));
    updateToggle();
}

void ReviewQueue::updateToggle() {
    const int row = snapshots->currentRow();
    const bool active = row >= 0 && !snapshots->isRowHidden(row);
    toggle->setEnabled(active && reviews.writable());
    toggle->setText(active && reviews.resolved(notes->at(size_t(row))) ? "Reopen   ·   Ctrl+R"
                                                                       : "Resolve   ·   Ctrl+R");
}

void ReviewQueue::changeState() {
    const auto row = snapshots->currentRow();
    if (!isVisible() || row < 0 || snapshots->isRowHidden(row))
        return;
    const auto& note = notes->at(size_t(row));
    const bool resolve = !reviews.resolved(note);
    if (!reviews.setResolved(note, resolve, edits)) {
        message->setText("Cannot save. Reopen the notebook to check for changes.");
        return;
    }
    describe(row);
    filter(row);
    message->setText(
        QString("%1 #%2 locally.").arg(resolve ? "Resolved" : "Reopened").arg(note.result));
    snapshots->setFocus();
}
} // namespace desktop
