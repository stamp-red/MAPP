#include "mapp/bytes.hpp"
#include "workspace.hpp"

#include <QAccessible>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace desktop {
namespace {
QString address(int offset) {
    return "0x" + QString::number(offset, 16).rightJustified(8, '0').toUpper();
}

QString source(const Record& r) {
    using enum mapp::har::BodyRepresentation;
    switch (r.representation()) {
    case preserved_bytes:
        return QString("%1 preserved bytes").arg(r.original_bytes()->size());
    case exported_text:
        return "text only";
    case derived_display:
        return "derived display only";
    default:
        return r.body == mapp::har::BodyState::present ? "unsupported representation"
                                                       : availability(r);
    }
}

struct Octet {
    QString hex, text;
};

Octet at(const std::string& data, int offset) {
    if (offset == int(data.size()))
        return {"END", "End of input"};
    if (offset > int(data.size()))
        return {"—", "Past end"};
    const auto byte = static_cast<unsigned char>(data[size_t(offset)]);
    QString text = byte == 32 ? "Space" : byte > 32 && byte < 127 ? QString(QChar(byte)) : "·";
    return {QString::number(byte, 16).rightJustified(2, '0').toUpper(), text};
}

class BytePane final : public QTableWidget {
    QItemSelectionModel::SelectionFlags selectionCommand(const QModelIndex& index,
                                                         const QEvent*) const override {
        // A cursor always denotes one offset, including on a second or modified click.
        return index.isValid() ? QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows
                               : QItemSelectionModel::NoUpdate;
    }
};

class ByteDialog final : public QDialog {
    static constexpr int pageSize = 256;
    std::string a, b;
    std::vector<mapp::ByteSpan> changes;
    int end = 0, offset = 0, first = -1;
    QTableWidget *left = nullptr, *right = nullptr;
    QPushButton *previous, *next, *pageUp, *pageDown;
    QLabel* page;
    QLineEdit* detail;

    int pageOf(int n) const {
        // Include the final marker on the last data page, even at an exact boundary.
        return std::min(n, std::max(0, end - 1)) / pageSize;
    }

    QString state(int n) const {
        if (n == end)
            return "End";
        if (n >= int(a.size()))
            return "B only";
        if (n >= int(b.size()))
            return "A only";
        return a[size_t(n)] == b[size_t(n)] ? "Equal" : "Changed";
    }

    QTableWidget* pane(QString name, QString id) {
        auto* table = new BytePane;
        table->setObjectName(id);
        table->setAccessibleName(name);
        table->setColumnCount(4);
        table->setHorizontalHeaderLabels({"Offset", "Hex", "Text", "State"});
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setTabKeyNavigation(false);
        table->setShowGrid(false);
        table->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        table->verticalHeader()->hide();
        table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Fixed);
        table->setColumnWidth(0, table->fontMetrics().horizontalAdvance("0x00000000") + 24);
        table->setColumnWidth(1, table->fontMetrics().horizontalAdvance("END") + 28);
        table->setColumnWidth(2, table->fontMetrics().horizontalAdvance("End of input") + 18);
        table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
        table->installEventFilter(this);
        connect(table, &QTableWidget::currentCellChanged, this, [this](int row) {
            if (row >= 0)
                select(first + row);
        });
        return table;
    }

    void fill(QTableWidget* table, const std::string& data) {
        // Reuse the model indexes so accessible cells follow the new page.
        int count = pageOf(end) == pageOf(first) ? end - first + 1 : pageSize;
        const bool changedSize = table->rowCount() != count;
        table->setRowCount(count);
        for (int row = 0; row < count; ++row) {
            int n = first + row;
            auto [hex, text] = at(data, n);
            const auto status = state(n);
            int column = 0;
            for (const auto& cell : {address(n), hex, text, status}) {
                auto* item = new QTableWidgetItem(cell);
                item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
                if (status != "Equal") {
                    auto font = table->font();
                    font.setBold(true);
                    item->setFont(font);
                    item->setBackground(palette().alternateBase());
                }
                table->setItem(row, column++, item);
            }
        }
        // A short last page can remove cells that later reappear at the same row.
        // Discard cached accessible indexes when the page geometry changes.
        if (changedSize) {
            auto* api = QAccessible::queryAccessibleInterface(table);
            if (api && api->tableInterface()) {
                QAccessibleTableModelChangeEvent reset(
                    table, QAccessibleTableModelChangeEvent::ModelReset);
                api->tableInterface()->modelChange(&reset);
            }
        }
    }

    void select(int n) {
        offset = std::clamp(n, 0, end);
        const QSignalBlocker blockA(left), blockB(right);
        const int index = pageOf(offset);
        if (first != index * pageSize) {
            first = index * pageSize;
            fill(left, a);
            fill(right, b);
            page->setText(QString("Page %1 of %2").arg(index + 1).arg(pageOf(end) + 1));
        }
        for (auto* table : {left, right}) {
            if (table->currentRow() != offset - first)
                table->setCurrentCell(offset - first, 0);
            table->scrollToItem(table->currentItem(), QAbstractItemView::EnsureVisible);
        }
        pageUp->setEnabled(index > 0);
        pageDown->setEnabled(index < pageOf(end));
        previous->setEnabled(!changes.empty() && changes.front().begin < size_t(offset));
        next->setEnabled(!changes.empty() && size_t(offset) < changes.back().begin);
        auto describe = [](const Octet& value) {
            return value.hex + " (" + (value.text == "·" ? "non-printable" : value.text) + ")";
        };
        detail->setText(QString("Offset %1  ·  %2  ·  %3  ·  A %4  ·  B %5")
                            .arg(offset)
                            .arg(address(offset), state(offset), describe(at(a, offset)),
                                 describe(at(b, offset))));
        detail->setCursorPosition(0);
    }

    void jump(bool forward) {
        const auto byStart = [](const mapp::ByteSpan& span, size_t n) { return span.begin < n; };
        auto i = std::lower_bound(changes.begin(), changes.end(),
                                  size_t(offset) + (forward ? 1 : 0), byStart);
        if (forward && i != changes.end())
            select(int(i->begin));
        if (!forward && i != changes.begin())
            select(int(std::prev(i)->begin));
    }

    void changePage(int direction) {
        const int target = first + direction * pageSize;
        if (target >= 0 && target < end)
            select(target + std::min(offset - first, pageSize - 1));
    }

    bool eventFilter(QObject* object, QEvent* event) override {
        if ((object == left || object == right) && event->type() == QEvent::KeyPress) {
            auto* key = static_cast<QKeyEvent*>(event);
            if (key->modifiers() == Qt::NoModifier) {
                switch (key->key()) {
                case Qt::Key_Up:
                    select(offset - 1);
                    return true;
                case Qt::Key_Down:
                    select(offset + 1);
                    return true;
                case Qt::Key_PageUp:
                    changePage(-1);
                    return true;
                case Qt::Key_PageDown:
                    changePage(1);
                    return true;
                case Qt::Key_Home:
                    select(0);
                    return true;
                case Qt::Key_End:
                    select(end);
                    return true;
                }
            }
        }
        return QDialog::eventFilter(object, event);
    }

  public:
    ByteDialog(QWidget* parent, const Record& x, const Record& y, qint64 revision)
        : QDialog(parent) {
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle("Compare preserved bytes");
        auto* layout = new QVBoxLayout(this);
        auto* summary = new QLabel;
        summary->setObjectName("byteSummary");
        auto font = summary->font();
        font.setBold(true);
        summary->setFont(font);
        layout->addWidget(summary);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        const auto leftBytes = x.original_bytes(), rightBytes = y.original_bytes();
        auto result = mapp::compare_bytes({leftBytes}, {rightBytes});
        const auto origin = QString("r%1    ·    A #%2   %3    /    B #%4   %5")
                                .arg(revision)
                                .arg(x.ordinal)
                                .arg(source(x))
                                .arg(y.ordinal)
                                .arg(source(y));
        auto* sources = new QLabel(origin);
        sources->setObjectName("byteSources");
        layout->addWidget(sources);
        if (!std::holds_alternative<mapp::Decision>(result.outcome)) {
            summary->setText("Incomplete   ·   Preserved bytes v1");
            auto* why = new QLabel(
                !leftBytes || !rightBytes
                    ? "Both records need approved original bytes. Display text cannot supply them."
                    : "The comparison limit is 1,048,576 offsets. No bytes were compared.");
            why->setObjectName("byteReason");
            why->setWordWrap(true);
            layout->addWidget(why);
            resize(600, 150);
            layout->addWidget(buttons);
            return;
        }
        // The completed comparison bounds both copies. Never retain borrowed record views.
        a.assign(*leftBytes);
        b.assign(*rightBytes);
        end = int(std::max(a.size(), b.size()));
        changes = std::move(result.spans);
        summary->setText(
            changes.empty() ? "Agree   ·   Preserved bytes v1"
                            : QString("Different   ·   %1 changed range%2   ·   Preserved bytes v1")
                                  .arg(changes.size())
                                  .arg(changes.size() == 1 ? "" : "s"));
        auto* toolbar = new QHBoxLayout;
        layout->addLayout(toolbar);
        auto button = [&](QString name, auto fn) {
            auto* control = new QPushButton(name);
            control->setAutoDefault(false);
            auto colors = control->palette();
            if (colors.color(QPalette::Disabled, QPalette::ButtonText) ==
                colors.color(QPalette::Active, QPalette::ButtonText)) {
                colors.setColor(QPalette::Disabled, QPalette::ButtonText,
                                colors.color(QPalette::PlaceholderText));
                control->setPalette(colors);
            }
            connect(control, &QPushButton::clicked, this, fn);
            toolbar->addWidget(control);
            return control;
        };
        previous = button("Previous change   Shift+F7", [this] { jump(false); });
        next = button("Next change   F7", [this] { jump(true); });
        new QShortcut(QKeySequence("F7"), this, [this] { jump(true); });
        new QShortcut(QKeySequence("Shift+F7"), this, [this] { jump(false); });
        toolbar->addStretch();
        pageUp = button("Previous page", [this] { changePage(-1); });
        page = new QLabel;
        page->setObjectName("bytePage");
        toolbar->addWidget(page);
        pageDown = button("Next page", [this] { changePage(1); });
        auto* panes = new QHBoxLayout;
        layout->addLayout(panes, 1);
        left = pane("A preserved bytes", "byteA");
        right = pane("B preserved bytes", "byteB");
        for (auto* table : {left, right}) {
            auto* column = new QVBoxLayout;
            column->addWidget(new QLabel(table->accessibleName()));
            column->addWidget(table);
            panes->addLayout(column, 1);
            auto* other = table == left ? right : left;
            connect(table->verticalScrollBar(), &QScrollBar::valueChanged,
                    other->verticalScrollBar(), &QScrollBar::setValue);
        }
        detail = new QLineEdit;
        detail->setObjectName("byteDetail");
        detail->setAccessibleName("Selected offset and both values");
        detail->setReadOnly(true);
        layout->addWidget(detail);
        auto* hint =
            new QLabel("Up / Down   One byte     ·     Page Up / Down   256 bytes     ·     "
                       "Home / End   Start / end     ·     A dot (·) marks non-printable ASCII or "
                       "non-ASCII bytes.");
        hint->setWordWrap(true);
        layout->addWidget(hint);
        layout->addWidget(buttons);
        resize(960, 670);
        select(0);
        left->setFocus();
    }
};
} // namespace

void Workspace::compareBytes() {
    const auto* a = slotA ? rows.lookup(*slotA) : nullptr;
    const auto* b = slotB ? rows.lookup(*slotB) : nullptr;
    if (!a || !b) {
        statusBar()->showMessage("Assign both A and B to compare preserved bytes.");
        return;
    }
    QPointer<QWidget> restore = focusWidget();
    auto* dialog = new ByteDialog(this, *a, *b, rows.revision().number);
    connect(&rows, &QAbstractItemModel::modelAboutToBeReset, dialog, [dialog] {
        dialog->hide();
        dialog->deleteLater();
    });
    connect(dialog, &QDialog::finished, this, [this, restore] {
        activateWindow();
        if (restore && restore->isVisible())
            restore->setFocus();
    });
    dialog->open();
    dialog->activateWindow();
}
} // namespace desktop
