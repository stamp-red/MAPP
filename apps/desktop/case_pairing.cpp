#include "mapp/case_pairing.hpp"
#include "workspace.hpp"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QStatusBar>
#include <QTabWidget>
#include <QTableView>
#include <QTextBlock>
#include <QVBoxLayout>
#include <utility>

namespace desktop {
namespace {
QString ordinals(const std::vector<std::size_t>& positions, bool compact) {
    if (positions.empty())
        return "None";
    if (compact && positions.size() > 3)
        return QString("%1 candidates").arg(positions.size());
    QString result;
    for (std::size_t i = 0; i < positions.size(); ++i) {
        if (i)
            result += i % 12 ? ", " : "\n";
        result += "#" + QString::number(positions[i]);
    }
    return result;
}

QString verdict(const mapp::Outcome& outcome) {
    switch (mapp::describe(outcome).conclusion) {
    case mapp::Conclusion::agree:
        return "Agree";
    case mapp::Conclusion::different:
        return "Different";
    case mapp::Conclusion::unknown:
        return "Incomplete";
    }
    return {};
}

QString omission(mapp::har::OptionsGap gap) {
    using enum mapp::har::OptionsGap;
    switch (gap) {
    case removed:
        return "Removed by review";
    case unavailable:
        return "No saved response text";
    case truncated:
        return "Truncated response";
    case unsupported:
        return "Requires approved JSON text";
    case derived:
        return "Only transformed display text is available";
    case missing_member:
        return "Missing /options";
    case invalid_list:
        return "Invalid JSON or /options is not an array of strings";
    case limit:
        return "Delivery input exceeds the profile limit";
    }
    return {};
}

// One immutable result per tab. Keep the correspondence and selected values only.
class CaseRows final : public QAbstractTableModel {
    struct Row {
        QString id, state;
        mapp::CaseOrdinals positions;
    };
    std::vector<Row> rows;
    QStringList headers;
    std::vector<mapp::DeliveryCase> samples;

  public:
    CaseRows(mapp::CasePairing&& pairs, const std::vector<std::string>& expected, QObject* parent,
             std::vector<mapp::DeliveryCase> observations = {})
        : QAbstractTableModel(parent),
          headers{"Case ID", QString("A   ·   r%1").arg(pairs.left.number),
                  QString("B   ·   r%1").arg(pairs.right.number), "Pairing"},
          samples(std::move(observations)) {
        if (!samples.empty())
            headers << "Status" << "Ordered options";
        for (const auto& id : expected) {
            const auto label = QString::fromStdString(id);
            if (auto pair = pairs.paired.find(id); pair != pairs.paired.end()) {
                rows.push_back({label, "Unique pair", {{pair->second.left}, {pair->second.right}}});
            } else if (auto it = pairs.duplicate.find(id); it != pairs.duplicate.end()) {
                rows.push_back({label, "Conflict", std::move(it->second)});
            } else {
                rows.push_back({label, "Missing", std::move(pairs.missing.at(id))});
            }
        }
        for (auto& [id, positions] : pairs.unexpected)
            rows.push_back({QString::fromStdString(id), "Unexpected ID", std::move(positions)});
        if (!pairs.unidentified.left.empty() || !pairs.unidentified.right.empty())
            rows.push_back({"(No approved ID)", "Unidentified", std::move(pairs.unidentified)});
    }
    int rowCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : int(rows.size());
    }
    int columnCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : int(headers.size());
    }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role == Qt::DisplayRole && orientation == Qt::Horizontal)
            return headers.at(section);
        return {};
    }
    QVariant data(const QModelIndex& index, int role) const override {
        if (!index.isValid())
            return {};
        const auto i = size_t(index.row());
        if (role == Qt::FontRole && index.column() >= 4 && i < samples.size()) {
            const auto& outcome = index.column() == 4 ? samples[i].status : samples[i].options;
            if (outcome != mapp::Outcome{mapp::Decision::agree}) {
                QFont font;
                font.setBold(true);
                return font;
            }
        }
        if (role != Qt::DisplayRole && role != Qt::AccessibleTextRole)
            return {};
        const auto& row = rows.at(index.row());
        switch (index.column()) {
        case 0:
            return row.id;
        case 1:
            return ordinals(row.positions.left, true);
        case 2:
            return ordinals(row.positions.right, true);
        case 4:
        case 5:
            if (i >= samples.size())
                return QString("Outside selection");
            return verdict(index.column() == 4 ? samples[i].status : samples[i].options);
        default:
            return row.state;
        }
    }
    QString detail(int index) const {
        const auto& row = rows.at(index);
        return QString("%1   ·   %2\n%3    %4\n%5    %6")
            .arg(row.id, row.state, headers[1], ordinals(row.positions.left, false), headers[2],
                 ordinals(row.positions.right, false));
    }

    QString heading(int index) const {
        const auto& row = rows.at(index);
        if (size_t(index) < samples.size() && samples[index].first_changed)
            return row.id +
                   QString("    /    First change at option %1").arg(*samples[index].first_changed);
        return row.id + "    /    " + row.state;
    }
    void showEvidence(QPlainTextEdit* pane, int index, bool left) const {
        pane->setPlainText(evidence(index, left));
        pane->setExtraSelections({});
        if (size_t(index) >= samples.size() || !samples[index].first_changed)
            return;
        // The first two blocks are the saved status and a blank line.
        auto block = pane->document()->findBlockByNumber(int(*samples[index].first_changed) + 1);
        if (!block.isValid())
            return;
        QTextEdit::ExtraSelection change;
        change.cursor = QTextCursor(block);
        change.cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        change.format.setBackground(pane->palette().highlight());
        change.format.setForeground(pane->palette().highlightedText());
        pane->setExtraSelections({change});
        pane->setTextCursor(QTextCursor(block));
        pane->ensureCursorVisible();
    }

  private:
    QString evidence(int index, bool left) const {
        const auto& row = rows.at(index);
        const auto& positions = left ? row.positions.left : row.positions.right;
        if (size_t(index) >= samples.size())
            return "Outside selection\n" + ordinals(positions, false);
        if (positions.empty())
            return "Missing case";
        if (positions.size() > 1)
            return "Duplicate ID\n" + ordinals(positions, false);
        const auto& sample = left ? samples[index].left : samples[index].right;
        if (!sample)
            return "Expected GET with the delivery-options label";
        auto text = QString("#%1   ·   Status %2\n\n").arg(positions.front()).arg(sample->status);
        if (const auto* gap = std::get_if<mapp::har::OptionsGap>(&sample->options))
            return text + omission(*gap);
        const auto& list = std::get<mapp::har::OrderedOptions>(sample->options);
        if (list.empty() && !samples[index].first_changed)
            return text + "[]   Empty list";
        for (size_t i = 0; i < list.size(); ++i) {
            const QJsonArray one{QString::fromStdString(list[i])};
            const auto json = QJsonDocument(one).toJson(QJsonDocument::Compact);
            auto token = QString::fromUtf8(json.mid(1, json.size() - 2));
            token.replace(QChar::LineSeparator, "\\u2028");
            token.replace(QChar::ParagraphSeparator, "\\u2029");
            text += QString("%1    ").arg(i + 1, 2) + token + "\n";
        }
        if (samples[index].first_changed == list.size() + 1)
            text += list.empty() ? "[]   Empty list" : "End of list";
        return text;
    }
};

QLabel* heading(const QString& text) {
    auto* label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    auto font = label->font();
    font.setBold(true);
    label->setFont(font);
    return label;
}

void addEvidence(QVBoxLayout* layout, QTableView* table, CaseRows* model) {
    auto* divider = new QFrame;
    divider->setFrameShape(QFrame::HLine);
    layout->addWidget(divider);
    auto* selected = heading({});
    selected->setObjectName("deliveryCase");
    layout->addWidget(selected);
    auto* panes = new QHBoxLayout;
    layout->addLayout(panes, 2);
    auto side = [&](int column) {
        auto* panel = new QVBoxLayout;
        panes->addLayout(panel, 1);
        auto title = model->headerData(column, Qt::Horizontal, Qt::DisplayRole).toString();
        panel->addWidget(heading(title));
        auto* text = new QPlainTextEdit;
        text->setAccessibleName(title + " status and ordered options");
        text->setObjectName(column == 1 ? "deliveryLeft" : "deliveryRight");
        text->setReadOnly(true);
        text->setTabChangesFocus(true);
        auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        font.setStyleHint(QFont::Monospace);
        font.setFixedPitch(true);
        text->setFont(font);
        text->setLineWrapMode(QPlainTextEdit::NoWrap);
        text->document()->setDocumentMargin(10);
        panel->addWidget(text, 1);
        return text;
    };
    auto* a = side(1);
    auto* b = side(2);
    QObject::connect(table->selectionModel(), &QItemSelectionModel::currentRowChanged, table,
                     [=](const QModelIndex& current) {
                         if (!current.isValid())
                             return;
                         selected->setText(model->heading(current.row()));
                         model->showEvidence(a, current.row(), true);
                         model->showEvidence(b, current.row(), false);
                     });
}

void showPairing(QTabWidget* tabs, mapp::CasePairing pairs,
                 const std::vector<std::string>& expected,
                 mapp::DeliveryResult* delivery = nullptr) {
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    auto title = QString("A r%1   /   B r%2").arg(pairs.left.number).arg(pairs.right.number);
    auto summary = QString("Paired %1 of %2   ·   Missing %3   ·   Conflicts %4")
                       .arg(pairs.paired.size())
                       .arg(expected.size())
                       .arg(pairs.missing.size())
                       .arg(pairs.duplicate.size());
    if (pairs.paired.size() < expected.size())
        summary.prepend("Incomplete   ·   ");
    if (delivery) {
        title.prepend("Delivery   ·   ");
        auto* result = heading(verdict(delivery->summary.overall) + "     /     " +
                               QString::fromLatin1(mapp::DeliveryResult::profile.data()));
        auto font = result->font();
        font.setPointSizeF(QFontInfo(font).pointSizeF() * 1.25);
        result->setFont(font);
        result->setObjectName("deliveryResult");
        layout->addWidget(result);
        auto count = [](size_t n, QString singular, QString plural) {
            return QString::number(n) + " " + (n == 1 ? singular : plural);
        };
        summary = QStringList{count(expected.size(), "case", "cases"),
                              count(delivery->equal_statuses, "equal status", "equal statuses"),
                              count(delivery->equal_lists, "equal list", "equal lists"),
                              count(delivery->summary.differences.size(), "known difference",
                                    "known differences")}
                      .join("     ·     ");
    }
    auto* label = new QLabel(summary);
    label->setObjectName("caseSummary");
    label->setWordWrap(true);
    layout->addWidget(label);
    auto* table = new QTableView;
    table->setAccessibleName(delivery ? "Delivery results and source ordinals"
                                      : "Case IDs and source ordinals");
    auto* model =
        new CaseRows(std::move(pairs), expected, table,
                     delivery ? std::move(delivery->cases) : std::vector<mapp::DeliveryCase>{});
    table->setModel(model);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setTabKeyNavigation(false);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    layout->addWidget(table, 3);

    if (delivery) {
        table->setShowGrid(false);
        table->setAlternatingRowColors(true);
        table->verticalHeader()->setDefaultSectionSize(table->fontMetrics().height() + 12);
        auto* header = table->horizontalHeader();
        auto bold = header->font();
        bold.setBold(true);
        header->setFont(bold);
        header->setMinimumHeight(header->fontMetrics().height() + 12);
        header->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        addEvidence(layout, table, model);
    } else {
        layout->addWidget(new QLabel("All source ordinals for the selected row"));
        auto* detail = new QPlainTextEdit;
        detail->setAccessibleName("All source ordinals for the selected row");
        detail->setReadOnly(true);
        detail->setTabChangesFocus(true);
        layout->addWidget(detail, 1);
        QObject::connect(table->selectionModel(), &QItemSelectionModel::currentRowChanged, detail,
                         [model, detail](const QModelIndex& current) {
                             detail->setPlainText(current.isValid() ? model->detail(current.row())
                                                                    : QString{});
                         });
    }
    table->setCurrentIndex(model->index(0, 0));
    tabs->setCurrentIndex(tabs->addTab(page, title));
    table->setFocus();
}
} // namespace

void Workspace::pairCases() {
    std::vector<mapp::Revision> saved;
    try {
        if (project)
            saved = project->revisions();
    } catch (const mapp::ProjectError&) {
        statusBar()->showMessage("Cannot list saved revisions. Check the project and retry.");
        return;
    }
    if (saved.size() < 2) {
        statusBar()->showMessage("Open a project with at least two saved revisions to pair cases.");
        return;
    }
    auto* dialog = new QDialog(this);
    dialog->setObjectName("casePairing");
    dialog->setWindowTitle("Pair saved cases");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(908, 692);
    auto* layout = new QVBoxLayout(dialog);
    auto* choices = new QHBoxLayout;
    layout->addLayout(choices);
    auto revision = [&](QString title) {
        auto* label = new QLabel(title);
        auto* box = new QComboBox;
        for (const auto& key : saved)
            box->addItem(QString("Revision %1").arg(key.number));
        label->setBuddy(box);
        choices->addWidget(label);
        choices->addWidget(box, 1);
        return box;
    };
    auto* left = revision("Snapshot &A");
    auto* right = revision("Snapshot &B");
    right->setObjectName("snapshotB");
    right->setCurrentIndex(right->count() - 1);
    auto* open = new QPushButton("Open in new tab");
    choices->addWidget(open);
    auto* compare = new QPushButton("Compare &delivery");
    compare->setObjectName("compareDelivery");
    compare->setToolTip("Compare status and ordered options with delivery-v1 (Ctrl+Shift+Enter)");
    compare->setFocusPolicy(Qt::StrongFocus);
    compare->setAutoDefault(false);
    choices->addWidget(compare);
    auto* ids = new QLineEdit("delivery-01, delivery-02, delivery-03, delivery-04, delivery-05, "
                              "delivery-06, delivery-07");
    auto* label = new QLabel("&Expected case IDs, separated by commas");
    label->setBuddy(ids);
    layout->addWidget(label);
    layout->addWidget(ids);
    auto* error = new QLabel;
    error->setWordWrap(true);
    layout->addWidget(error);
    auto* tabs = new QTabWidget;
    tabs->setTabsClosable(true);
    connect(tabs, &QTabWidget::tabCloseRequested, tabs, [tabs](int index) {
        auto* page = tabs->widget(index);
        tabs->removeTab(index);
        page->deleteLater();
    });
    layout->addWidget(tabs, 1);
    auto* close = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(close, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    layout->addWidget(close);
    auto run = [=, this, saved = std::move(saved)](bool delivery) {
        if (!project || project->id() != saved.front().project)
            return;
        std::vector<std::string> expected;
        for (const auto& id : ids->text().split(','))
            expected.push_back(id.trimmed().toStdString());
        try {
            const auto& a = saved.at(left->currentIndex());
            const auto& b = saved.at(right->currentIndex());
            error->hide();
            if (delivery) {
                auto result = mapp::compare_delivery(*project, a, b, expected);
                showPairing(tabs, std::move(result.pairing), expected, &result);
            } else {
                showPairing(tabs, mapp::pair_saved_cases(*project, a, b, expected), expected);
            }
        } catch (const std::invalid_argument&) {
            error->setText("Enter distinct IDs using 1–128 letters (A–Z, a–z), digits, dots, "
                           "underscores or hyphens.");
            error->show();
            ids->setFocus();
        } catch (const mapp::ProjectError&) {
            error->setText("Cannot read both saved revisions. Check the project and retry.");
            error->show();
        }
    };
    connect(open, &QPushButton::clicked, dialog, [run] { run(false); });
    connect(compare, &QPushButton::clicked, dialog, [run] { run(true); });
    new QShortcut(QKeySequence("Ctrl+Return"), dialog, open, &QPushButton::click);
    new QShortcut(QKeySequence("Ctrl+Shift+Return"), dialog, compare, &QPushButton::click);
    connect(this, &Workspace::sourceChanging, dialog, &QDialog::reject);
    restoreFocusOnClose(dialog);
    dialog->open();
    dialog->activateWindow();
    open->click();
}
} // namespace desktop
