#include "preference_transfer_dialog.hpp"
#include "mapp/history_layout.hpp"
#include "portable_preferences.hpp"
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStringList>
#include <QTableWidget>
#include <QVBoxLayout>

namespace desktop {
namespace {
QString settingName(const std::string& key) {
    if (key == historyLayout)
        return "History column layout";
    if (key == visibleRows)
        return "Visible rows";
    if (key == "appearance.theme")
        return "Theme (stored preference)";
    if (key == "appearance.high_contrast")
        return "High contrast (stored preference)";
    if (key == "shortcuts.keymap")
        return "Keymap (stored preference)";
    if (key == "project.default_history_rows")
        return "Default history rows (stored preference)";
    return QString::fromStdString(key);
}
QString columnName(mapp::HistoryColumn column) {
    const auto key = mapp::history_column_key(column);
    return QString::fromLatin1(key.data(), qsizetype(key.size()));
}
QString displayValue(const std::string& key, const Value& value) {
    if (auto* b = std::get_if<bool>(&value))
        return *b ? "true" : "false";
    if (auto* n = std::get_if<std::int64_t>(&value))
        return QString::number(*n);
    const auto& text = std::get<std::string>(value);
    if (key != historyLayout)
        return QString::fromStdString(text);
    auto layout = mapp::parse_history_layout(text);
    if (!layout)
        return "Invalid history layout";
    QStringList columns, sort;
    for (const auto& col : layout->columns) {
        columns.append(columnName(col.column) + " " + QString::number(col.width) + " px, " +
                       (col.visible ? (col.pinned ? "pinned" : "visible") : "hidden"));
    }
    for (const auto& rank : layout->sort) {
        sort.append(columnName(rank.column) + (rank.descending ? " descending" : " ascending"));
    }
    return columns.join("; ") + "\nSort: " + (sort.isEmpty() ? "source order" : sort.join(", "));
}
QString displayStored(const std::string& key, const std::optional<Value>& value) {
    return value ? displayValue(key, *value) : QString("Inherited");
}
QString displayEffective(const std::string& key, const Effective& value) {
    return displayValue(key, value.value) + " (" + sourceName(value.source) + ")";
}
QTableWidgetItem* cell(const QString& text) {
    auto* item = new QTableWidgetItem(text);
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    item->setToolTip(text);
    item->setData(Qt::AccessibleTextRole, text);
    return item;
}
QTableWidgetItem* settingCell(const std::string& key, bool checkable = false) {
    auto* item = cell(settingName(key) + "\n" + QString::fromStdString(key));
    item->setData(Qt::UserRole, QString::fromStdString(key));
    if (checkable) {
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
    }
    return item;
}
struct TransferUi {
    QDialog dialog;
    QComboBox* scope;
    QTableWidget* entries;
    QLabel* status;
    QPushButton* apply;
    TransferUi(QWidget* parent, const std::string& project, bool importing) : dialog(parent) {
        dialog.setObjectName(importing ? "preferenceImportDialog" : "preferenceExportDialog");
        dialog.setWindowTitle(importing ? "Import preferences" : "Export selected preferences");
        dialog.resize(960, 520);
        auto* help = new QLabel(
            importing
                ? "Preview the whole file for an explicit destination. Nothing is changed until "
                  "Apply. "
                  "Existing destination values marked as replacements will be replaced together."
                : "Choose the source scope and the explicitly stored preferences to export. "
                  "Inherited values, project contents, local paths and project identifiers are not "
                  "exported.");
        auto* outer = new QVBoxLayout(&dialog);
        help->setWordWrap(true);
        help->setTextFormat(Qt::PlainText);
        outer->addWidget(help);
        auto* form = new QFormLayout;
        outer->addLayout(form);
        scope = new QComboBox;
        scope->setObjectName("transferScope");
        scope->setAccessibleName(importing ? "Destination scope" : "Source scope");
        scope->addItem("User");
        if (!project.empty())
            scope->addItem("Project");
        form->addRow(importing ? "&Destination scope" : "&Source scope", scope);
        entries = new QTableWidget;
        entries->setObjectName("transferEntries");
        entries->setAccessibleName(importing ? "Preference import differences"
                                             : "Export selections");
        entries->setEditTriggers(QAbstractItemView::NoEditTriggers);
        entries->setWordWrap(true);
        entries->verticalHeader()->hide();
        entries->setSelectionMode(QAbstractItemView::SingleSelection);
        const QStringList headers =
            importing ? QStringList{"Setting",          "Destination stored", "Imported stored",
                                    "Effective before", "Effective after",    "Open project effect",
                                    "Decision"}
                      : QStringList{"Setting (select)", "Explicit stored value", "Effective value"};
        entries->setColumnCount(headers.size());
        entries->setHorizontalHeaderLabels(headers);
        entries->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        for (int i = 0; i < entries->columnCount(); ++i)
            entries->setColumnWidth(i, i == 0 ? 220 : 200);
        outer->addWidget(entries, 1);
        status = new QLabel;
        status->setObjectName("transferStatus");
        status->setAccessibleName("Transfer status");
        status->setWordWrap(true);
        status->setTextFormat(Qt::PlainText);
        outer->addWidget(status);
        auto* buttons =
            new QDialogButtonBox(QDialogButtonBox::Cancel |
                                 (importing ? QDialogButtonBox::Apply : QDialogButtonBox::Save));
        apply = buttons->button(importing ? QDialogButtonBox::Apply : QDialogButtonBox::Save);
        if (!importing)
            apply->setText("Export selected");
        apply->setObjectName("transferApply");
        apply->setEnabled(false);
        buttons->button(QDialogButtonBox::Cancel)->setObjectName("transferCancel");
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        outer->addWidget(buttons);
    }
    Scope layer() const {
        return scope->currentIndex() == 0 ? Scope::user : Scope::project;
    }
};
bool sameProject(const std::string& project, const std::function<std::string()>& current) {
    return current && current() == project;
}
QString newDestination(const Preferences& prefs, const QString& path) {
    const QFileInfo info(path);
    if (path.isEmpty() || info.exists() || info.isSymLink() || prefs.isStoragePath(path))
        return "Choose a new export file outside the preferences store.";
    return {};
}
QString writeNew(const Preferences& prefs, const QString& path, const QByteArray& bytes) {
    if (auto error = newDestination(prefs, path); !error.isEmpty())
        return error;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return "Cannot create a new preference export. Choose another file.";
    const bool complete =
        file.write(bytes) == bytes.size() && file.flush() && file.error() == QFileDevice::NoError;
    file.close();
    if (!complete || file.error() != QFileDevice::NoError) {
        // Do not delete by pathname: a different process may have renamed
        // the exclusively created file and placed its own file at this path.
        return "Cannot finish preference export. An incomplete file may remain; choose a new path.";
    }
    return {};
}
std::variant<QByteArray, QString> readBounded(const QString& path) {
    const QFileInfo info(path);
    if (!info.isFile() || info.isSymLink() || info.size() > portablePreferencesLimit)
        return QString("Choose a regular preference export within the size limit.");
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return QString("Cannot read preference export.");
    auto bytes = file.read(portablePreferencesLimit + 1);
    if (file.error() != QFileDevice::NoError || bytes.size() > portablePreferencesLimit ||
        !file.atEnd())
        return QString("Cannot read preference export within the size limit.");
    return bytes;
}
} // namespace

bool showPreferenceExport(QWidget* parent, Preferences& prefs, const QString& path,
                          const std::string& project,
                          const std::function<std::string()>& currentProject) {
    TransferUi ui(parent, project, false);
    const auto snapshot = prefs.begin(project);
    bool stale = false;
    auto selectedKeys = [&] {
        std::vector<std::string> keys;
        for (int row = 0; row < ui.entries->rowCount(); ++row) {
            const auto* item = ui.entries->item(row, 0);
            if (item && item->checkState() == Qt::Checked)
                keys.push_back(item->data(Qt::UserRole).toString().toStdString());
        }
        return keys;
    };
    auto readiness = [&] {
        QString reason;
        if (stale || !sameProject(project, currentProject))
            reason = "Preferences or project changed. Reopen this export.";
        else if (!prefs.warning().isEmpty())
            reason = prefs.warning();
        else
            reason = newDestination(prefs, path);
        const auto count = selectedKeys().size();
        ui.apply->setEnabled(reason.isEmpty() && count > 0);
        if (reason.isEmpty())
            reason = count ? QString("%1 preference(s) selected.").arg(qulonglong(count))
                           : QString("Select explicitly stored values to export.");
        ui.status->setText(reason);
    };
    auto rebuild = [&] {
        QSignalBlocker block(ui.entries);
        ui.entries->setRowCount(0);
        for (const auto& key : portablePreferenceKeys(prefs, ui.layer())) {
            const auto stored = prefs.stored(snapshot, key, ui.layer());
            if (!stored)
                continue;
            const int row = ui.entries->rowCount();
            ui.entries->insertRow(row);
            ui.entries->setItem(row, 0, settingCell(key, true));
            ui.entries->setItem(row, 1, cell(displayStored(key, stored)));
            ui.entries->setItem(
                row, 2, cell(displayEffective(key, prefs.resolve(snapshot, key, ui.layer()))));
        }
        ui.entries->resizeRowsToContents();
        readiness();
    };
    QObject::connect(ui.scope, &QComboBox::currentIndexChanged, &ui.dialog, rebuild);
    QObject::connect(ui.entries, &QTableWidget::itemChanged, &ui.dialog, [&] { readiness(); });
    QObject::connect(&prefs, &Preferences::changed, &ui.dialog, [&] {
        stale = true;
        readiness();
    });
    QObject::connect(ui.apply, &QPushButton::clicked, &ui.dialog, [&] {
        readiness();
        if (!ui.apply->isEnabled())
            return;
        const auto encoded = exportPortablePreferences(prefs, ui.layer(), project, selectedKeys());
        if (auto* error = std::get_if<QString>(&encoded)) {
            ui.status->setText(*error);
            return;
        }
        const auto error = writeNew(prefs, path, std::get<QByteArray>(encoded));
        if (error.isEmpty())
            ui.dialog.accept();
        else
            ui.status->setText(error);
    });
    rebuild();
    return ui.dialog.exec() == QDialog::Accepted;
}

bool showPreferenceImport(QWidget* parent, Preferences& prefs, const QString& path,
                          const std::string& project,
                          const std::function<std::string()>& currentProject) {
    TransferUi ui(parent, project, true);
    const auto input = readBounded(path);
    std::optional<PortableImportPreview> preview;
    bool stale = false;
    auto rebuild = [&] {
        ui.entries->setRowCount(0);
        preview.reset();
        ui.apply->setEnabled(false);
        if (stale || !sameProject(project, currentProject)) {
            ui.status->setText("Preferences or project changed. Reopen this import.");
            return;
        }
        if (auto* error = std::get_if<QString>(&input)) {
            ui.status->setText(*error);
            return;
        }
        auto result =
            previewPortablePreferences(prefs, std::get<QByteArray>(input), ui.layer(), project);
        if (auto* error = std::get_if<QString>(&result)) {
            ui.status->setText(*error);
            return;
        }
        preview = std::get<PortableImportPreview>(std::move(result));
        int conflicts = 0;
        for (const auto& change : preview->changes) {
            if (change.conflict)
                ++conflicts;
            const auto& key = change.key;
            const int row = ui.entries->rowCount();
            ui.entries->insertRow(row);
            ui.entries->setItem(row, 0, settingCell(key));
            ui.entries->setItem(row, 1, cell(displayStored(key, change.beforeStored)));
            ui.entries->setItem(row, 2, cell(displayValue(key, change.afterStored)));
            ui.entries->setItem(row, 3, cell(displayEffective(key, change.beforeEffective)));
            ui.entries->setItem(row, 4, cell(displayEffective(key, change.afterEffective)));
            QString active = "No open project";
            if (!project.empty()) {
                active = displayEffective(
                             key, prefs.resolve(preview->draft, key, Scope::project, true)) +
                         " → " +
                         displayEffective(key, prefs.resolve(preview->draft, key, Scope::project));
            }
            ui.entries->setItem(row, 5, cell(active));
            ui.entries->setItem(
                row, 6,
                cell(change.conflict
                         ? "Replace existing value"
                         : (change.beforeStored ? "Unchanged" : "Create explicit value")));
        }
        ui.entries->resizeRowsToContents();
        ui.status->setText(QString("Preview only: %1 setting(s), %2 replacement(s). "
                                   "Apply imports all entries together to %3.")
                               .arg(ui.entries->rowCount())
                               .arg(conflicts)
                               .arg(ui.scope->currentText()));
        ui.apply->setEnabled(!preview->changes.empty());
    };
    QObject::connect(ui.scope, &QComboBox::currentIndexChanged, &ui.dialog, rebuild);
    QObject::connect(&prefs, &Preferences::changed, &ui.dialog, [&] {
        stale = true;
        ui.apply->setEnabled(false);
        ui.status->setText("Preferences changed. Reopen this import.");
    });
    QObject::connect(ui.apply, &QPushButton::clicked, &ui.dialog, [&] {
        if (stale || !sameProject(project, currentProject)) {
            ui.apply->setEnabled(false);
            ui.status->setText("Preferences or project changed. Reopen this import.");
            return;
        }
        if (!preview)
            return;
        const auto error = applyPortablePreferences(prefs, *preview, currentProject());
        if (error.isEmpty())
            ui.dialog.accept();
        else
            ui.status->setText(error);
    });
    rebuild();
    return ui.dialog.exec() == QDialog::Accepted;
}
} // namespace desktop
