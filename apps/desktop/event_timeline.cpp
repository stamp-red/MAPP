#include "mapp/import_revision.hpp"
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
#include <QSignalBlocker>
#include <QStatusBar>
#include <QStyledItemDelegate>
#include <QTableView>
#include <QVBoxLayout>
#include <algorithm>

namespace desktop {
namespace {
using namespace mapp::events;
using mapp::har::Instant;
using mapp::har::StartTime;

QString streamName(const Stream& stream) {
    return (stream.protocol == Protocol::websocket ? "WebSocket   /   " : "SSE   /   ") +
           QString::fromStdString(stream.label);
}

QString direction(const Event& event) {
    return event.direction == Direction::sent ? "Sent" : "Received";
}

QString payload(const Event& event) {
    using State = mapp::har::BodyState;
    switch (event.data) {
    case State::present:
        return event.text.empty() ? QString("Empty") : QString("%1 B").arg(event.text.size());
    case State::removed:
        return "Withheld";
    case State::unsupported:
        return "Encoded";
    case State::truncated:
        return "Truncated";
    case State::unavailable:
        return "Unavailable";
    }
    return {};
}

QString stamp(const std::optional<StartTime>& time) {
    return time ? QString::fromStdString(time->source) : QString("Missing");
}

constexpr int axis = 4;
enum ChartRole { StartFraction = Qt::UserRole, EndFraction, Sent };
class EventRows final : public QAbstractTableModel {
  public:
    using QAbstractTableModel::QAbstractTableModel;
    void replace(Transcript source, QComboBox* streams) {
        beginResetModel();
        visible.clear();
        origin.reset();
        span = 0;
        transcript = std::move(source);
        streams->clear();
        groups.clear();
        for (auto& [stream, ordinals] : transcript.groups()) {
            streams->addItem(streamName(stream));
            groups.push_back(std::move(ordinals));
        }
        endResetModel();
    }

    const mapp::events::Record* record(size_t ordinal) const {
        return ordinal && ordinal <= transcript.records.size() ? &transcript.records[ordinal - 1]
                                                               : nullptr;
    }
    const Event& itemAt(int row) const {
        return *visible.at(size_t(row));
    }
    // Both chart and table use this exact projection, including the missing-time rows.
    int select(int group, int filter, bool chronological, size_t preferred, QLabel* counts) {
        beginResetModel();
        visible.clear();
        origin.reset();
        Instant last{};
        int sent = 0, missing = 0;
        if (group >= 0) {
            for (auto ordinal : groups.at(size_t(group))) {
                const auto& item = std::get<Event>(*record(ordinal));
                if (filter && filter != int(item.direction) + 1)
                    continue;
                visible.push_back(&item);
                sent += item.direction == Direction::sent;
                if (!item.at) {
                    ++missing;
                    continue;
                }
                const auto start = item.at->utc;
                const auto end = item.end ? item.end->utc : start;
                last = origin ? std::max(last, end) : end;
                origin = std::min(origin.value_or(start), start);
            }
        }
        span = origin ? elapsedMs(*origin, last) : 0;
        if (chronological) {
            std::stable_sort(visible.begin(), visible.end(), [](const Event* a, const Event* b) {
                return a->at && (!b->at || a->at->utc < b->at->utc);
            });
        }
        endResetModel();
        counts->setText(
            QString(
                "%1 event%2     ·     %3 sent     ·     %4 received     ·     %5 missing start%6")
                .arg(rowCount())
                .arg(rowCount() == 1 ? "" : "s")
                .arg(sent)
                .arg(rowCount() - sent)
                .arg(missing)
                .arg(missing == 1 ? "" : "s"));
        const auto found = std::ranges::find(visible, preferred, &Event::ordinal);
        return found == visible.end() ? 0 : int(found - visible.begin());
    }

    int rowCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : int(visible.size());
    }
    int columnCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : axis + 1;
    }
    QVariant headerData(int column, Qt::Orientation orientation, int role) const override {
        if (column == axis && orientation == Qt::Horizontal && role == Qt::UserRole)
            return span;
        if (role != Qt::DisplayRole || orientation != Qt::Horizontal)
            return {};
        if (column == axis)
            return !origin ? QString("No recorded starts")
                           : QString("Timeline     0 – %1 ms").arg(QString::number(span, 'g', 12));
        static const QStringList headers{"Source", "Direction", "Observed", "Payload"};
        return headers.value(column);
    }

    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid())
            return {};
        if (index.column() == 0 && role == Qt::TextAlignmentRole)
            return int(Qt::AlignCenter);
        const auto& item = itemAt(index.row());
        if (index.column() == axis) {
            if (role == Sent)
                return item.direction == Direction::sent;
            if (role == StartFraction && item.at)
                return position(*item.at);
            if (role == EndFraction && item.at && item.end)
                return position(*item.end);
        }
        if (role != Qt::DisplayRole && role != Qt::AccessibleTextRole && role != Qt::ToolTipRole)
            return {};
        switch (index.column()) {
        case 0:
            return QString::number(item.ordinal);
        case 1:
            return direction(item);
        case 2:
            return stamp(item.at);
        case 3:
            return payload(item);
        case axis:
            if (role == Qt::DisplayRole)
                return item.at ? QString{} : QString("Missing start");
            return QString("#%1   %2   Start %3   End %4")
                .arg(item.ordinal)
                .arg(direction(item), stamp(item.at), stamp(item.end));
        default:
            return {};
        }
    }

  private:
    double position(const StartTime& time) const {
        return span > 0 ? elapsedMs(*origin, time.utc) / span : 0;
    }

    Transcript transcript;
    std::vector<std::vector<size_t>> groups;
    std::vector<const Event*> visible;
    std::optional<Instant> origin;
    double span = 0;
};

class EventHeader final : public QHeaderView {
  public:
    using QHeaderView::QHeaderView;
    void paintSection(QPainter* painter, const QRect& rect, int section) const override {
        const auto span = model()->headerData(section, Qt::Horizontal, Qt::UserRole).toDouble();
        if (section != axis || span <= 0 || rect.width() < 150) {
            QHeaderView::paintSection(painter, rect, section);
            return;
        }
        QStyleOptionHeader option;
        initStyleOption(&option);
        initStyleOptionForIndex(&option, section);
        option.rect = rect;
        option.text.clear();
        painter->save();
        painter->setClipRect(rect, Qt::IntersectClip);
        style()->drawControl(QStyle::CE_Header, &option, painter, this);
        painter->setPen(option.palette.buttonText().color());
        const auto scale = rect.adjusted(12, 0, -12, 0);
        int right = scale.left();
        const auto label = [=](int tick) {
            return QString::number(span * tick / 4, 'g', 6) + " ms";
        };
        const int boundary = scale.right() - fontMetrics().horizontalAdvance(label(4));
        for (int tick = 0; tick <= 4; ++tick) {
            const auto text = label(tick);
            const auto width = fontMetrics().horizontalAdvance(text);
            const int position = scale.left() + qRound(scale.width() * tick / 4.0);
            const int x = tick == 0 ? position : tick == 4 ? boundary : position - width / 2;
            if (x >= right && (tick == 4 || x + width + 8 < boundary)) {
                painter->drawText(QRect(x, scale.top(), width + 1, scale.height()),
                                  Qt::AlignVCenter | Qt::AlignLeft, text);
                right = x + width + 8;
            }
        }
        painter->restore();
    }
};

class EventDelegate final : public QStyledItemDelegate {
  public:
    explicit EventDelegate(QTableView* view) : QStyledItemDelegate(view) {}
    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        QStyledItemDelegate::paint(painter, option, index);
        const bool selected = option.state & QStyle::State_Selected;
        const auto ink = selected ? option.palette.highlightedText() : option.palette.text();
        const auto cell = option.rect;
        if (selected && index.column() == 0)
            painter->fillRect(cell.x(), cell.y(), 3, cell.height(), ink);
        if (index.column() != axis)
            return;
        const auto startFraction = index.data(StartFraction);
        if (!startFraction.isValid() || cell.width() < 32)
            return;
        painter->save();
        painter->setClipRect(cell, Qt::IntersectClip);
        const auto axisRect = cell.adjusted(12, 0, -12, 0);
        auto x = [&](double position) {
            return axisRect.left() + qRound(axisRect.width() * position);
        };
        painter->setOpacity(0.13);
        for (int tick = 0; tick <= 4; ++tick)
            painter->fillRect(x(tick / 4.0), cell.top(), 1, cell.height(), ink);
        const int start = x(startFraction.toDouble()), y = cell.center().y();
        if (const auto finish = index.data(EndFraction); finish.isValid()) {
            const int end = x(finish.toDouble());
            painter->setOpacity(0.35);
            painter->fillRect(start, y - 4, std::max(1, end - start), 9, ink);
        }
        painter->setOpacity(1);
        painter->setRenderHint(QPainter::Antialiasing);
        const int d = index.data(Sent).toBool() ? 1 : -1;
        painter->setBrush(ink);
        painter->setPen(Qt::NoPen);
        painter->drawPolygon(
            QPolygon{{start - 4 * d, y - 6}, {start + 5 * d, y}, {start - 4 * d, y + 6}});
        painter->restore();
    }
};

QLabel* heading(QString text) {
    auto* label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    auto font = label->font();
    font.setBold(true);
    label->setFont(font);
    return label;
}
} // namespace

void Workspace::showEvents() {
    if (!project)
        return;
    std::vector<mapp::EventRevision> revisions;
    try {
        revisions = project->event_revisions();
    } catch (const mapp::ProjectError&) {
        statusBar()->showMessage("Cannot read saved event revisions.");
        return;
    }
    if (revisions.empty()) {
        statusBar()->showMessage("This project has no saved event transcripts.");
        return;
    }

    auto* dialog = new QDialog(this);
    dialog->setObjectName("eventTimeline");
    dialog->setWindowTitle("Event conversations");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(1000, 582);
    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(15, 13, 15, 13);
    layout->setSpacing(10);
    auto* controls = new QHBoxLayout;
    layout->addLayout(controls);
    controls->addWidget(heading("Transcript"));
    auto box = [&](const char* name, const char* label) {
        auto* combo = new QComboBox;
        combo->setObjectName(name);
        combo->setAccessibleName(label);
        combo->setFocusPolicy(Qt::StrongFocus);
        controls->addWidget(combo);
        return combo;
    };
    auto* revision = box("eventRevision", "Saved event revision");
    for (const auto& key : revisions)
        revision->addItem(QString("r%1").arg(key.number), qint64(key.number));
    revision->setCurrentIndex(revision->count() - 1);
    auto* stream = box("eventStream", "Protocol and stream");
    stream->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    stream->setMinimumContentsLength(16);
    controls->setStretchFactor(stream, 1);
    auto* filter = box("eventDirection", "Direction from the application");
    filter->addItems({"Both directions", "Sent", "Received"});
    auto* order = box("eventOrder", "Event order");
    order->addItems({"Source order", "Time order"});
    auto* ordinal = new QLineEdit;
    ordinal->setObjectName("eventOrdinal");
    ordinal->setAccessibleName("Jump to source ordinal");
    ordinal->setPlaceholderText("Source #");
    ordinal->setFixedWidth(ordinal->fontMetrics().horizontalAdvance(ordinal->placeholderText()) +
                           26);
    controls->addWidget(ordinal);
    auto* go = new QPushButton("&Go");
    go->setAutoDefault(false);
    go->setFocusPolicy(Qt::StrongFocus);
    controls->addWidget(go);

    auto* model = new EventRows(dialog);
    auto* table = new QTableView;
    table->setObjectName("eventRows");
    table->setAccessibleName("Events and timeline by source ordinal");
    table->setHorizontalHeader(new EventHeader(Qt::Horizontal, table));
    table->setModel(model);
    table->setItemDelegate(new EventDelegate(table));
    table->setTabKeyNavigation(false);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setShowGrid(false);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->hide();
    auto fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    fixed.setStyleHint(QFont::Monospace);
    fixed.setFixedPitch(true);
    table->setFont(fixed);
    table->verticalHeader()->setDefaultSectionSize(table->fontMetrics().height() + 14);
    auto* header = table->horizontalHeader();
    auto font = dialog->font();
    font.setBold(true);
    header->setFont(font);
    header->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    header->setMinimumHeight(header->fontMetrics().height() + 14);
    header->setStretchLastSection(true);
    table->setColumnWidth(0, 68);
    table->setColumnWidth(1, 120);
    table->setColumnWidth(
        2, table->fontMetrics().horizontalAdvance("2026-01-02T10:00:03.123456789+01:00") + 16);
    table->setColumnWidth(3, 124);
    table->setColumnWidth(axis, 250);
    layout->addWidget(table, 3);

    auto* strip = new QHBoxLayout;
    auto* counts = new QLabel;
    counts->setObjectName("eventCounts");
    strip->addWidget(counts, 1);
    strip->addWidget(new QLabel("▶ Sent     ◀ Received     ▬ Recorded span"));
    layout->addLayout(strip);
    auto* divider = new QFrame;
    divider->setFrameShape(QFrame::HLine);
    layout->addWidget(divider);

    auto* detail = new QHBoxLayout;
    layout->addLayout(detail, 2);
    auto* metadata = new QVBoxLayout;
    detail->addLayout(metadata, 2);
    auto* selected = heading({});
    selected->setObjectName("eventSelected");
    metadata->addWidget(selected);
    auto* times = new QLabel;
    times->setObjectName("eventTimes");
    times->setTextFormat(Qt::PlainText);
    times->setFont(fixed);
    times->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    metadata->addWidget(times, 1);
    auto* right = new QVBoxLayout;
    detail->addLayout(right, 3);
    auto* state = heading({});
    state->setObjectName("eventPayloadState");
    right->addWidget(state);
    auto* preview = new QPlainTextEdit;
    preview->setObjectName("eventPayload");
    preview->setFont(fixed);
    preview->setReadOnly(true);
    preview->setTabChangesFocus(true);
    preview->setLineWrapMode(QPlainTextEdit::NoWrap);
    preview->document()->setDocumentMargin(10);
    right->addWidget(preview);
    auto* footer = new QHBoxLayout;
    layout->addLayout(footer);
    auto* message = new QLabel;
    message->setObjectName("eventMessage");
    message->setTextFormat(Qt::PlainText);
    message->setWordWrap(true);
    footer->addWidget(message, 1);
    auto* close = new QDialogButtonBox(QDialogButtonBox::Close);
    close->button(QDialogButtonBox::Close)->setAutoDefault(false);
    close->button(QDialogButtonBox::Close)->setFocusPolicy(Qt::StrongFocus);
    connect(close, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    footer->addWidget(close);

    connect(table->selectionModel(), &QItemSelectionModel::currentRowChanged, dialog,
            [=](const QModelIndex& current) {
                if (!current.isValid())
                    return;
                const auto& item = model->itemAt(current.row());
                selected->setText(
                    QString("Event #%1    /    %2").arg(item.ordinal).arg(direction(item)));
                times->setText("Start   " + stamp(item.at) + "\nEnd     " + stamp(item.end));
                state->setText("Payload    /    " + payload(item));
                preview->setAccessibleName(state->text());
                preview->setPlainText(QString::fromStdString(item.text));
            });

    auto refresh = [=](size_t preferred = 0) {
        stream->setToolTip(stream->currentText());
        const auto row = model->select(stream->currentIndex(), filter->currentIndex(),
                                       order->currentIndex() == 1, preferred, counts);
        message->setText("Ctrl+G   Jump to source number      /      ↑ ↓   Select event      /     "
                         " Esc   Return to History");
        if (model->rowCount()) {
            table->setCurrentIndex(model->index(row, 0));
        } else {
            selected->setText("No event selected");
            times->clear();
            state->setText("Payload");
            preview->setAccessibleName("Payload");
            preview->clear();
            message->setText(stream->count()
                                 ? "No events in this direction. Choose Both directions."
                                 : "No approved events in this transcript.");
        }
    };
    const auto owner = project->id();
    auto load = [=, this] {
        if (!project || project->id() != owner) {
            dialog->reject();
            return;
        }
        const QSignalBlocker blockStream(stream), blockFilter(filter);
        filter->setCurrentIndex(0);
        ordinal->clear();
        try {
            model->replace(project->load_events({owner, revision->currentData().toLongLong()}),
                           stream);
            refresh();
        } catch (const mapp::ProjectError&) {
            model->replace({}, stream);
            refresh();
            message->setText("Cannot read this saved event revision.");
        }
    };
    connect(revision, &QComboBox::currentIndexChanged, dialog, load);
    connect(stream, &QComboBox::currentIndexChanged, dialog, [=] {
        const QSignalBlocker block(filter);
        filter->setCurrentIndex(0);
        refresh();
    });
    for (auto* control : {order, filter})
        connect(control, &QComboBox::currentIndexChanged, dialog, [=] {
            auto current = table->currentIndex();
            refresh(current.isValid() ? model->itemAt(current.row()).ordinal : 0);
        });
    new QShortcut(Qt::CTRL | Qt::Key_G, dialog, [ordinal] {
        ordinal->setFocus();
        ordinal->selectAll();
    });
    connect(ordinal, &QLineEdit::returnPressed, go, &QPushButton::click);
    connect(go, &QPushButton::clicked, dialog, [=] {
        const auto number = ordinal->text().toULongLong();
        const auto* record = model->record(number);
        if (!record) {
            message->setText("Enter a source number from this transcript.");
            return;
        }
        if (const auto* skip = std::get_if<mapp::har::Rejection>(record)) {
            const auto code = mapp::reason_code(skip->reason);
            message->setText(QString("Source #%1 was skipped   ·   %2")
                                 .arg(number)
                                 .arg(QString::fromLatin1(code.data(), qsizetype(code.size()))));
            return;
        }
        const auto& item = std::get<Event>(*record);
        const QSignalBlocker blockStream(stream), blockFilter(filter);
        stream->setCurrentText(streamName(item.stream));
        if (filter->currentIndex() != int(item.direction) + 1)
            filter->setCurrentIndex(0);
        refresh(number);
        ordinal->clear();
        table->setFocus();
    });
    load();
    connect(this, &Workspace::sourceChanging, dialog, &QDialog::reject);
    restoreFocusOnClose(dialog);
    dialog->open();
    dialog->activateWindow();
    table->setFocus();
}
} // namespace desktop
