#include "mapp/case_pairing.hpp"
#include "workspace.hpp"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QStatusBar>
#include <QTabWidget>
#include <QTableView>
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

// One immutable result per tab. Keep only the correspondence evidence, never the HAR bodies.
class CaseRows final : public QAbstractTableModel {
    struct Row {
        QString id, state;
        mapp::CaseOrdinals positions;
    };
    std::vector<Row> rows;
    QStringList headers;

  public:
    CaseRows(mapp::CasePairing&& pairs, const std::vector<std::string>& expected, QObject* parent)
        : QAbstractTableModel(parent),
          headers{"Case ID", QString("A   ·   r%1").arg(pairs.left.number),
                  QString("B   ·   r%1").arg(pairs.right.number), "Pairing"} {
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
        if (!index.isValid() || role != Qt::DisplayRole)
            return {};
        const auto& row = rows.at(index.row());
        switch (index.column()) {
        case 0:
            return row.id;
        case 1:
            return ordinals(row.positions.left, true);
        case 2:
            return ordinals(row.positions.right, true);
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
};

void showPairing(QTabWidget* tabs, mapp::CasePairing pairs,
                 const std::vector<std::string>& expected) {
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    const auto title = QString("A r%1   /   B r%2").arg(pairs.left.number).arg(pairs.right.number);
    auto summary = QString("Paired %1 of %2   ·   Missing %3   ·   Conflicts %4")
                       .arg(pairs.paired.size())
                       .arg(expected.size())
                       .arg(pairs.missing.size())
                       .arg(pairs.duplicate.size());
    if (pairs.paired.size() < expected.size())
        summary.prepend("Incomplete   ·   ");
    auto* label = new QLabel(summary);
    label->setWordWrap(true);
    layout->addWidget(label);
    auto* table = new QTableView;
    table->setAccessibleName("Case IDs and source ordinals");
    auto* model = new CaseRows(std::move(pairs), expected, table);
    table->setModel(model);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setTabKeyNavigation(false);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    layout->addWidget(table, 3);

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
    dialog->resize(860, 620);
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
    connect(open, &QPushButton::clicked, dialog, [=, this, saved = std::move(saved)] {
        if (!project || project->id() != saved.front().project)
            return;
        std::vector<std::string> expected;
        for (const auto& id : ids->text().split(','))
            expected.push_back(id.trimmed().toStdString());
        try {
            auto pairs = mapp::pair_saved_cases(*project, saved.at(left->currentIndex()),
                                                saved.at(right->currentIndex()), expected);
            error->hide();
            showPairing(tabs, std::move(pairs), expected);
        } catch (const std::invalid_argument&) {
            error->setText("Enter distinct IDs using 1–128 letters (A–Z, a–z), digits, dots, "
                           "underscores or hyphens.");
            error->show();
            ids->setFocus();
        } catch (const mapp::ProjectError&) {
            error->setText("Cannot read both saved revisions. Check the project and retry.");
            error->show();
        }
    });
    new QShortcut(QKeySequence("Ctrl+Return"), dialog, open, &QPushButton::click);
    connect(this, &Workspace::sourceChanging, dialog, &QDialog::reject);
    restoreFocusOnClose(dialog);
    dialog->open();
    dialog->activateWindow();
    open->click();
}
} // namespace desktop
