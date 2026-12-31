#include "workspace.hpp"
#include <QAccessible>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QShortcut>
#include <QStatusBar>
#include <QTableView>
#include <QVBoxLayout>

namespace desktop {
namespace {
// A fold is a projection of contiguous comparison rows. The model's own line numbers
// already account for gaps, swapped sides and alternate alignments.
class ReadingRows final : public QAbstractTableModel {
    struct Span {
        int first, last;
    };
    QVector<Span> visible;
    const QAbstractItemModel& source;
    QString cell(int row, int column) const {
        return source.index(row, column).data().toString();
    }
    bool unchanged(int row) const {
        return !cell(row, 0).isEmpty() && !cell(row, 3).isEmpty();
    }
    QString position(Span span, int column) const {
        const auto side = column == 0 ? QString("A ") : QString("B ");
        const auto n = cell(span.first, column);
        if (span.last != span.first)
            return side + "lines " + n + " to " + cell(span.last, column);
        return side + (n.isEmpty() ? QString("gap") : "line " + n);
    }

  public:
    ReadingRows(const QAbstractItemModel& model, QObject* parent)
        : QAbstractTableModel(parent), source(model) {}
    int rebuild(bool fold, int anchor) {
        beginResetModel();
        visible.clear();
        int current = 0;
        for (int first = 0; first < source.rowCount();) {
            int last = first;
            if (fold && unchanged(first))
                while (last + 1 < source.rowCount() && unchanged(last + 1))
                    ++last;
            if (first <= anchor && anchor <= last)
                current = int(visible.size());
            visible.push_back({first, last});
            first = last + 1;
        }
        endResetModel();
        return current;
    }
    int rowCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : int(visible.size());
    }
    int columnCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : 1;
    }
    int anchor(int row, int previous) const {
        const auto span = visible.at(row);
        return previous >= span.first && previous <= span.last ? previous : span.first;
    }
    QString detail(int row) const {
        const auto span = visible.at(row);
        if (span.first != span.last)
            return data(index(row, 0), Qt::AccessibleTextRole).toString() +
                   "\nTurn off Fold unchanged lines to read this block.";
        return position(span, 0) + "\n" + cell(span.first, 1) + "\n\n" + position(span, 3) + "\n" +
               cell(span.first, 4);
    }
    QVariant data(const QModelIndex& i, int role) const override {
        if (!i.isValid() || (role != Qt::DisplayRole && role != Qt::AccessibleTextRole))
            return {};
        const auto span = visible.at(i.row());
        const auto state =
            span.last == span.first
                ? cell(span.first, 2)
                : QString("Folded %1 unchanged lines").arg(span.last - span.first + 1);
        return QStringList{position(span, 0), position(span, 3), state}.join(
            role == Qt::DisplayRole ? "\n" : ". ");
    }
};
} // namespace

void Workspace::readingView() {
    auto* source = diff->table->model();
    const bool lines = diff->table->isVisible();
    if (!slotA || !slotB || (lines ? !source->rowCount() : !diff->selection())) {
        statusBar()->showMessage(
            "Compare two available texts and choose a supported profile with content.");
        return;
    }
    auto* dialog = new QDialog(this);
    dialog->setObjectName("readingView");
    dialog->setWindowTitle("Linear reading view");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(480, 610);
    auto* layout = new QVBoxLayout(dialog);
    auto* context = new QLabel(QString("Source r%1   ·   A #%2 / B #%3")
                                   .arg(rows.revision().number)
                                   .arg(slotA->ordinal)
                                   .arg(slotB->ordinal));
    context->setWordWrap(true);
    layout->addWidget(context);
    auto* controls = new QHBoxLayout;
    auto* zoomLevel = new QComboBox;
    zoomLevel->setObjectName("readingZoom");
    zoomLevel->setAccessibleName("Reading zoom");
    for (int percent = 100; percent <= 200; percent += 25)
        zoomLevel->addItem(QString::number(percent) + "%", percent);
    zoomLevel->setCurrentIndex((magnification - 100) / 25);
    controls->addWidget(zoomLevel);
    auto* fold = new QCheckBox("&Fold unchanged lines");
    fold->setObjectName("foldLines");
    fold->setVisible(lines);
    controls->addWidget(fold);
    controls->addStretch();
    layout->addLayout(controls);
    auto* table = new QTableView;
    table->setObjectName("readingRows");
    table->setAccessibleName("Comparison in source order");
    table->verticalHeader()->hide();
    table->horizontalHeader()->hide();
    table->horizontalHeader()->setStretchLastSection(true);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setTabKeyNavigation(false);
    table->setVisible(lines);
    layout->addWidget(table, 1);
    auto* model = new ReadingRows(*source, table);
    table->setModel(model);
    auto* detail = new QPlainTextEdit;
    detail->setObjectName("readingDetail");
    detail->setAccessibleName("A then B, selected text");
    detail->setReadOnly(true);
    detail->setTabChangesFocus(true);
    detail->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    layout->addWidget(detail, 1);
    if (lines) {
        const int initial = qMax(0, diff->table->currentIndex().row());
        auto rebuild = [=, anchor = initial](bool folded) mutable {
            if (table->currentIndex().isValid())
                anchor = model->anchor(table->currentIndex().row(), anchor);
            const auto row = model->rebuild(folded, anchor);
            // With an inactive platform bridge Qt skips cache invalidation for interfaces
            // that were already queried. Discard cells tied to the old model indexes.
            if (!QAccessible::isActive()) {
                if (auto* api = QAccessible::queryAccessibleInterface(table);
                    api && api->tableInterface()) {
                    QAccessibleTableModelChangeEvent reset(
                        table, QAccessibleTableModelChangeEvent::ModelReset);
                    api->tableInterface()->modelChange(&reset);
                }
            }
            table->setCurrentIndex(model->index(row, 0));
        };
        connect(table->selectionModel(), &QItemSelectionModel::currentRowChanged, dialog,
                [=](const QModelIndex& current) {
                    if (!current.isValid())
                        return;
                    detail->setPlainText(model->detail(current.row()));
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
                    if (dialog->isVisible()) {
                        QAccessibleAnnouncementEvent announcement(
                            table, current.data(Qt::AccessibleTextRole).toString());
                        QAccessible::updateAccessibility(&announcement);
                    }
#endif
                });
        connect(fold, &QCheckBox::toggled, dialog, rebuild);
        rebuild(false);
    } else {
        const auto text = [this](const char* name) {
            return diff->findChild<QPlainTextEdit*>(name)->toPlainText();
        };
        detail->setPlainText("A · Before\n" + text("profileA") + "\n\nB · After\n" +
                             text("profileB"));
    }
    auto resizeText = [=] {
        auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        font.setPointSizeF(QFontInfo(font).pointSizeF() * zoomLevel->currentData().toInt() / 100.);
        detail->setFont(font);
        auto ui = dialog->font();
        ui.setPointSizeF(QFontInfo(ui).pointSizeF() * zoomLevel->currentData().toInt() / 100.);
        table->setFont(ui);
        table->verticalHeader()->setDefaultSectionSize(3 * table->fontMetrics().lineSpacing() + 16);
        if (table->currentIndex().isValid())
            table->scrollTo(table->currentIndex());
    };
    connect(zoomLevel, &QComboBox::currentIndexChanged, dialog, resizeText);
    auto shortcut = [=](const QString& sequence, int step) {
        auto* key = new QShortcut(QKeySequence(sequence), dialog);
        connect(key, &QShortcut::activated, dialog, [=] {
            zoomLevel->setCurrentIndex(step ? qBound(0, zoomLevel->currentIndex() + step, 4) : 0);
        });
    };
    shortcut("Ctrl++", 1);
    shortcut("Ctrl+=", 1);
    shortcut("Ctrl+-", -1);
    shortcut("Ctrl+0", 0);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    layout->addWidget(buttons);
    connect(source, &QAbstractItemModel::modelAboutToBeReset, dialog, &QDialog::reject);
    auto* previous = focusWidget();
    if (previous)
        connect(dialog, &QDialog::finished, previous, [this, previous] {
            activateWindow();
            previous->setFocus();
        });
    dialog->open();
    resizeText();
    dialog->activateWindow();
    if (lines)
        table->setFocus();
    else
        detail->setFocus();
}
} // namespace desktop
