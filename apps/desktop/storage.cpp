#include "focus_delegate.hpp"
#include "workspace.hpp"
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QLockFile>
#include <QPushButton>
#include <QSaveFile>
#include <QSpinBox>
#include <QStatusBar>
#include <QTableWidget>
#include <QTextEdit>
#include <QVBoxLayout>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <limits>

namespace desktop {
namespace {
constexpr int maxRows = 100000;
namespace fs = std::filesystem;

// QFileInfo::exists() also returns false when a parent cannot be traversed.
fs::file_type pathType(const QString& path) {
    if (path.isEmpty())
        return fs::file_type::none;
    std::error_code error;
    const auto status = fs::symlink_status(QFile(path).filesystemFileName(), error);
    if (error && error != std::errc::no_such_file_or_directory)
        return fs::file_type::none;
    return status.type();
}

// A missing file selects snapshot mode. Never silently drop a malformed limit.
std::optional<int> readLimit(const QString& path) {
    const auto directory = QFileInfo(path).absolutePath();
    const auto folder = pathType(directory);
    if (folder != fs::file_type::not_found &&
        (folder != fs::file_type::directory || !QFileInfo(directory).isReadable()))
        return {};
    const auto type = pathType(path);
    if (type == fs::file_type::not_found)
        return 0;
    QFile file(path);
    if (type != fs::file_type::regular || !file.open(QIODevice::ReadOnly))
        return {};
    const auto bytes = file.read(65);
    if (bytes.size() > 64 || file.error() != QFile::NoError)
        return {};
    const auto data = QJsonDocument::fromJson(bytes).array();
    if (data.size() != 2 || data[0].toInt() != 1)
        return {};
    const int limit = data[1].toInt(-1);
    if (limit < 0 || limit > maxRows)
        return {};
    return limit;
}

bool saveLimit(const QString& path, int before, int limit) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QLockFile lock(path + ".lock");
    if (!lock.tryLock() || readLimit(path) != before)
        return false;
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    const auto bytes = QJsonDocument(QJsonArray{1, limit}).toJson(QJsonDocument::Compact);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

QString diskBytes(const QStringList& paths) {
    qint64 bytes = 0;
    for (const auto& path : paths) {
        const auto type = pathType(path);
        if (type == fs::file_type::not_found)
            continue;
        if (type != fs::file_type::regular)
            return "Unknown";
        std::error_code error;
        const auto size = fs::file_size(QFile(path).filesystemFileName(), error);
        if (error || size > std::uintmax_t((std::numeric_limits<qint64>::max)() - bytes))
            return "Unknown";
        bytes += static_cast<qint64>(size);
    }
    return QString::number(bytes) + " B";
}

QTableWidget* inventory(const QString& db, const Preferences& prefs, const std::string& owner) {
    auto* table = new QTableWidget(0, 3);
    table->setObjectName("storageInventory");
    table->setAccessibleName("Local storage inventory");
    table->setHorizontalHeaderLabels({"Category", "File size", "Location and contents"});
    table->verticalHeader()->hide();
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setTabKeyNavigation(false);
    auto add = [table](QString category, QString bytes, QString details) {
        const auto row = table->rowCount();
        table->insertRow(row);
        int column = 0;
        for (const auto& value : {category, bytes, details})
            table->setItem(row, column++, new QTableWidgetItem(value));
    };
    add("Project database", diskBytes({db}),
        db.isEmpty() ? "File unavailable"
                     : db + "\nApproved revisions, notes and history in clear text.");
    add("SQLite working files",
        db.isEmpty() ? "Unknown" : diskBytes({db + "-journal", db + "-wal", db + "-shm"}),
        "Next to the database. Journal, WAL and shared memory files when present.");
    const auto settings = prefs.storagePath();
    add("Shared preferences", diskBytes({settings}), settings);
    const auto workspace = prefs.workspacePath(owner);
    const auto shortcuts = prefs.shortcutPath();
    add("Project workspace", diskBytes({workspace}), workspace);
    add("Keyboard shortcuts", diskBytes({shortcuts}), shortcuts);
    const auto policy = prefs.retentionPath(owner);
    add("Project retention", diskBytes({policy}), policy);
    const auto searches = prefs.searchPath(owner);
    add("Saved searches", diskBytes({searches}), searches);
    const auto collections = prefs.collectionPath(owner);
    add("Collections", diskBytes({collections}), collections);
    const auto reviews = prefs.reviewPath(owner);
    add("Note reviews", diskBytes({reviews}), reviews);
    const auto receipts = prefs.receiptPath(owner);
    add("Export receipts", diskBytes({receipts}), receipts);
    add("Search cache", "0 B", "In memory only. Closing the project releases the index.");
    add("Managed backups", "0 B",
        "No automatic backups. Independent copies remain where you saved them.");
    add("External sources", "Outside MAPP",
        "Original imports and independent exports stay in their own folders. MAPP keeps no "
        "paths and does not check these files.");
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    table->verticalHeader()->setMinimumSectionSize(34);
    table->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    return table;
}

QString impact(const Snapshot& snapshot, size_t limit) {
    if (snapshot.policy == "desktop-pair-v1" || snapshot.rows.empty())
        return "No HAR rows to preview in this source. Text pairs and saved revisions stay "
               "unchanged.";
    const auto& records = snapshot.rows;
    const auto count = records.size();
    const auto removed = limit && count > limit ? count - limit : 0;
    auto summary = QString("Using all %1 current rows before filters, keep %2 and evict %3.")
                       .arg(count)
                       .arg(count - removed)
                       .arg(removed);
    if (removed) {
        QStringList ids;
        for (size_t i = 0; i < std::min<size_t>(removed, 12); ++i)
            ids << "#" + QString::number(records[i].ordinal);
        summary += " Oldest source rows " + ids.join(", ");
        if (removed > 12)
            summary += QString(" and %1 more").arg(removed - 12);
        summary += ".";
    }
    if (snapshot.evicted)
        summary +=
            QString(" This source already excludes %1 evicted rows. Reimport to reconsider them.")
                .arg(snapshot.evicted);
    return summary;
}
} // namespace

std::optional<int> Workspace::importLimit() const {
    if (!project)
        return 0;
    return readLimit(preferences.retentionPath(projectId()));
}

QPushButton* Workspace::storageGuideButton(QDialog* parent) {
    auto* button = new QPushButton("Storage &guide…");
    button->setObjectName("openStorageGuide");
    button->setFocusPolicy(Qt::StrongFocus);
    button->setAutoDefault(false);
    connect(button, &QPushButton::clicked, parent, [=] {
        auto* guide = new QDialog(parent);
        guide->setObjectName("storageGuide");
        guide->setWindowTitle("Storage and deletion");
        guide->setAttribute(Qt::WA_DeleteOnClose);
        auto* layout = new QVBoxLayout(guide);
        layout->setContentsMargins(18, 18, 18, 14);
        layout->setSpacing(14);
        auto* header = new QHBoxLayout;
        auto* title = new QLabel("Storage and deletion");
        auto font = title->font();
        font.setPointSizeF(font.pointSizeF() * 1.4);
        font.setBold(true);
        title->setFont(font);
        header->addWidget(title, 1);
        header->addWidget(new QLabel("Desktop guide   /   Offline"));
        layout->addLayout(header);

        auto* content = new QHBoxLayout;
        auto* topics = new QListWidget;
        topics->setAccessibleName("Storage topics");
        topics->setItemDelegate(new FocusDelegate(topics));
        content->addWidget(topics);
        auto* reader = new QTextEdit;
        reader->setReadOnly(true);
        reader->setTabChangesFocus(true);
        reader->document()->setDocumentMargin(16);
        content->addWidget(reader, 1);
        layout->addLayout(content, 1);

        // Only the bundled guide supplies Markdown. No project data or user paths enter it.
        QFile source(":/help/storage.md");
        if (source.open(QIODevice::ReadOnly | QIODevice::Text)) {
            const auto sections = QString::fromUtf8(source.readAll()).split("\n## ");
            for (const auto& topic : sections.mid(1)) {
                auto* item = new QListWidgetItem(topic.section('\n', 0, 0), topics);
                item->setData(Qt::UserRole, "## " + topic.trimmed());
                item->setSizeHint(QSize(topics->fontMetrics().horizontalAdvance(item->text()) + 26,
                                        topics->fontMetrics().height() + 18));
            }
        }
        if (!topics->count())
            reader->setPlainText("The storage guide is unavailable in this build.");
        topics->setFixedWidth(topics->sizeHintForColumn(0) + 24);
        connect(topics, &QListWidget::currentItemChanged, reader, [reader](QListWidgetItem* item) {
            if (!item)
                return;
            reader->setAccessibleName(item->text());
            reader->document()->setMarkdown(item->data(Qt::UserRole).toString(),
                                            QTextDocument::MarkdownNoHTML);
            reader->moveCursor(QTextCursor::Start);
        });
        topics->setCurrentRow(0);
        auto* close = new QDialogButtonBox(QDialogButtonBox::Close);
        connect(close, &QDialogButtonBox::rejected, guide, &QDialog::reject);
        layout->addWidget(close);
        connect(guide, &QDialog::finished, button, [button, parent] {
            if (parent->isVisible()) {
                parent->activateWindow();
                button->setFocus();
            }
        });
        connect(parent, &QDialog::finished, guide, &QDialog::reject);
        guide->resize(840, 480);
        topics->setFocus();
        guide->open();
        guide->activateWindow();
    });
    return button;
}

void Workspace::showStorage() {
    if (!project) {
        statusBar()->showMessage("Open a project to see its storage and retention.");
        return;
    }
    const auto owner = projectId();
    const auto path = preferences.retentionPath(owner);
    const auto saved = importLimit();
    const bool editable = saved && !project->read_only();
    auto* dialog = new QDialog(this);
    dialog->setObjectName("storage");
    dialog->setWindowTitle("Project storage and retention");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(860, 525);
    auto* layout = new QVBoxLayout(dialog);
    auto* heading = new QLabel(context() + "   ·   Local files");
    auto font = heading->font();
    font.setBold(true);
    heading->setFont(font);
    layout->addWidget(heading);
    layout->addWidget(inventory(QFileInfo(projectPath).canonicalFilePath(), preferences, owner), 1);

    auto* description = new QLabel("Future desktop HAR imports in this project keep the newest "
                                   "rows and evict the oldest first. Set the limit to zero to "
                                   "keep all admitted rows. Saved revisions, open data and "
                                   "external files stay unchanged.");
    description->setWordWrap(true);
    layout->addWidget(description);
    auto* line = new QHBoxLayout;
    auto* label = new QLabel("Maximum &rows");
    line->addWidget(label);
    auto* limit = new QSpinBox;
    limit->setObjectName("retentionRows");
    limit->setRange(0, maxRows);
    limit->setSpecialValueText(saved ? "Keep all" : "Unavailable");
    limit->setValue(saved.value_or(0));
    label->setBuddy(limit);
    line->addWidget(limit);
    auto* preview = new QPushButton("Preview change");
    preview->setObjectName("previewRetention");
    preview->setFocusPolicy(Qt::StrongFocus);
    preview->setDefault(true);
    line->addWidget(preview);
    line->addStretch();
    if (saved)
        line->addWidget(new QLabel(*saved ? QString("Current limit   %1 rows").arg(*saved)
                                          : QString("Currently keeping all rows")));
    layout->addLayout(line);
    auto* message = new QLabel;
    message->setObjectName("retentionImpact");
    message->setWordWrap(true);
    layout->addWidget(message);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel);
    buttons->addButton(storageGuideButton(dialog), QDialogButtonBox::HelpRole);
    layout->addWidget(buttons);
    auto* apply = buttons->button(QDialogButtonBox::Apply);
    apply->setEnabled(false);
    limit->setEnabled(editable);
    preview->setEnabled(editable);
    if (!saved)
        message->setText("Cannot read the policy. Check the retention file and reopen this dialog. "
                         "Desktop HAR imports are paused.");
    else if (!editable)
        message->setText("Read-only project. Reopen for editing to change retention.");
    else
        message->setText("Preview the effect on this source before applying a change.");
    connect(limit, &QSpinBox::valueChanged, dialog, [=] {
        apply->setEnabled(false);
        message->setText("Preview the new limit before applying.");
    });
    connect(preview, &QPushButton::clicked, dialog, [=, this] {
        message->setText(impact(rows.snapshot(), size_t(limit->value())));
        apply->setEnabled(editable && limit->value() != *saved);
    });
    connect(apply, &QPushButton::clicked, dialog, [=, this] {
        if (!editable || !dialog->isVisible() || !apply->isEnabled() || owner != projectId() ||
            !project || project->read_only())
            return;
        if (!saveLimit(path, *saved, limit->value())) {
            message->setText("Policy changed or unavailable. Check the file and reopen to retry.");
            apply->setEnabled(false);
            return;
        }
        dialog->accept();
        statusBar()->showMessage("Retention saved for future desktop HAR imports in this project.");
    });
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(this, &Workspace::sourceChanging, dialog, &QDialog::reject);
    restoreFocusOnClose(dialog);
    dialog->open();
    dialog->activateWindow();
}
} // namespace desktop
