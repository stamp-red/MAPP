#include "export_receipts.hpp"
#include "workspace.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLockFile>
#include <QPushButton>
#include <QStatusBar>
#include <QVBoxLayout>
#include <filesystem>
#include <utility>
#ifdef Q_OS_WIN
#include <io.h>
#include <qt_windows.h>
#else
#include <sys/stat.h>
#endif

namespace desktop {
namespace {
namespace fs = std::filesystem;
using Type = fs::file_type;
Type type(const QString& path) {
    std::error_code error;
    if (path.isEmpty() || QFileInfo(path).isJunction())
        return Type::none;
    const auto status = fs::symlink_status(QFile(path).filesystemFileName(), error);
    return error && error != std::errc::no_such_file_or_directory ? Type::none : status.type();
}

struct Stamp {
    quint64 device{}, index{};
    QByteArray digest;
    bool operator==(const Stamp&) const = default;
};

// Compare both the actual file and the contents. A replacement with the same
// project ID or an edit in place both require a new confirmation.
std::optional<Stamp> stamp(QFile& file, const QByteArray& bytes) {
    const auto digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
#ifdef Q_OS_WIN
    BY_HANDLE_FILE_INFORMATION info{};
    auto handle = reinterpret_cast<HANDLE>(_get_osfhandle(file.handle()));
    if (!GetFileInformationByHandle(handle, &info) || info.nNumberOfLinks != 1 ||
        info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        return {};
    return Stamp{info.dwVolumeSerialNumber,
                 (quint64(info.nFileIndexHigh) << 32) | info.nFileIndexLow, digest};
#else
    struct stat info{};
    if (::fstat(file.handle(), &info) || !S_ISREG(info.st_mode) || info.st_nlink != 1)
        return {};
    return Stamp{quint64(info.st_dev), quint64(info.st_ino), digest};
#endif
}

struct LocalFile {
    enum Kind { layout, retention, searches, collections, reviews, receipts };
    Kind kind;
    QString label, path;
    std::optional<Stamp> original;

    std::optional<Stamp> inspect() const {
        const auto parent = type(QFileInfo(path).absolutePath());
        if (parent == Type::not_found)
            return Stamp{};
        if (parent != Type::directory)
            return {};
        const auto current = type(path);
        if (current == Type::not_found)
            return Stamp{};
        QFile file(path);
        if (current != Type::regular || !file.open(QIODevice::ReadOnly))
            return {};
        constexpr int limit = 1024 * 1024;
        const auto bytes = file.read(limit + 1);
        if (bytes.size() > limit || file.error() != QFile::NoError)
            return {};
        const auto data = QJsonDocument::fromJson(bytes);
        const auto object = data.object();
        if (kind == retention) {
            const auto pair = data.array();
            if (pair.size() != 2 || pair[0].toInt() != 1 || pair[1].toInt(-1) < 0 ||
                pair[1].toInt() > 100000)
                return {};
        } else if (kind == receipts) {
            if (!ExportReceipts::decode(bytes, QFileInfo(path).baseName()))
                return {};
        } else if (object["version"].toInt() != 1) {
            return {};
        } else if (kind == layout) {
            if (!object["tabs"].isArray() || !object["latest"].isDouble() ||
                !object["active"].isDouble())
                return {};
        } else {
            if (object.size() != 3 || object["project"].toString() != QFileInfo(path).baseName())
                return {};
            if (kind == reviews ? !object["resolved"].isArray()
                                : !object[kind == searches ? "searches" : "collections"].isObject())
                return {};
        }
        return stamp(file, bytes);
    }

    bool remove() {
        const auto current = inspect();
        if (!current || current != original || type(path + ".lock") != Type::not_found)
            return false;
        if (current->digest.isEmpty())
            return true;
        QLockFile lock(path + ".lock");
        if (!lock.tryLock() || inspect() != original || !QFile::remove(path))
            return false;
        original = Stamp{};
        return true;
    }
};

QLabel* text(QString value, bool bold = false) {
    auto* label = new QLabel;
    label->setTextFormat(Qt::PlainText);
    label->setText(value);
    label->setWordWrap(true);
    auto font = label->font();
    font.setBold(bold);
    label->setFont(font);
    return label;
}
} // namespace

void Workspace::deleteProject() {
    if (!project || project->read_only())
        return;
    const auto owner = projectId();
    const auto path = projectPath;
    if (preferences.workspacePath(owner).isEmpty()) {
        statusBar()->showMessage("Cannot verify the local project settings.");
        return;
    }
    QList<LocalFile> files{
        {LocalFile::layout, "Workspace", preferences.workspacePath(owner), {}},
        {LocalFile::retention, "Retention", preferences.retentionPath(owner), {}},
        {LocalFile::searches, "Saved searches", preferences.searchPath(owner), {}},
        {LocalFile::collections, "Collections", preferences.collectionPath(owner), {}},
        {LocalFile::receipts, "Export receipts", preferences.receiptPath(owner), {}},
        {LocalFile::reviews, "Note reviews", preferences.reviewPath(owner), {}}};
    for (auto& file : files)
        file.original = file.inspect();

    auto* dialog = new QDialog(this);
    dialog->setObjectName("deleteProject");
    dialog->setWindowTitle("Delete local project");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto* body = new QVBoxLayout(dialog);
    body->setContentsMargins(24, 22, 24, 18);
    body->setSpacing(14);
    auto* heading = text("Delete this local project?", true);
    auto font = heading->font();
    font.setPointSizeF(font.pointSizeF() * 1.35);
    heading->setFont(font);
    body->addWidget(heading);
    auto* address = text(QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()) + "\n" +
                         QString::fromStdString(owner));
    address->setObjectName("deleteTarget");
    address->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    address->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    address->setBackgroundRole(QPalette::Base);
    address->setAutoFillBackground(true);
    address->setMargin(10);
    body->addWidget(address);
    auto* scope = new QGridLayout;
    scope->setColumnStretch(1, 1);
    scope->setHorizontalSpacing(20);
    scope->setVerticalSpacing(12);
    auto row = [scope](int index, QString name, QString detail) {
        scope->addWidget(text(name, true), index, 0, Qt::AlignTop);
        scope->addWidget(text(detail), index, 1);
    };
    row(0, "Delete",
        "This database, including history, revisions and notes. The open view and "
        "its search index will close.");
    row(1, "Reset",
        "Local settings, layout, retention, collections, note reviews, export receipts and saved "
        "searches shared by copies with this project ID.");
    row(2, "Keep",
        "Original imports, independent exports, other projects and all backup "
        "copies stay where you saved them.");
    body->addLayout(scope);
    auto* line = new QFrame;
    line->setFrameShape(QFrame::HLine);
    body->addWidget(line);
    auto* message = text("Deleting files cannot guarantee physical erasure from storage.");
    message->setObjectName("deleteProgress");
    body->addWidget(message);
    auto* confirm = new QCheckBox("I understand that MAPP cannot undo this deletion.");
    confirm->setObjectName("confirmDeletion");
    body->addWidget(confirm);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto* cancel = buttons->button(QDialogButtonBox::Cancel);
    cancel->setDefault(true);
    auto* remove = buttons->addButton("Delete project", QDialogButtonBox::DestructiveRole);
    remove->setObjectName("deleteNow");
    remove->setAutoDefault(false);
    remove->setEnabled(false);
    body->addWidget(buttons);
    connect(confirm, &QCheckBox::toggled, remove, &QPushButton::setEnabled);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(this, &Workspace::sourceChanging, dialog, &QDialog::reject);
    connect(remove, &QPushButton::clicked, dialog, [=, this, done = QStringList{}]() mutable {
        if (!dialog->isVisible() || !confirm->isChecked() || !project || project->read_only() ||
            owner != projectId() || path != projectPath)
            return;
        auto stop = [&](QString reason) {
            const auto progress =
                done.isEmpty() ? QString{} : " Removed so far — " + done.join(", ") + ".";
            message->setText(reason + " MAPP has not deleted the database." + progress);
            remove->setText("Retry");
            cancel->setFocus();
        };
        for (auto* widget : QApplication::topLevelWidgets()) {
            auto* other = dynamic_cast<Workspace*>(widget);
            if (other && other != this && other->projectId() == owner)
                return stop("Close the other view of this project and retry.");
        }
        if (!project->can_remove(path))
            return stop("Check the original file, writer lock and SQLite recovery state.");
        const auto config = type(preferences.storagePath());
        const auto directory = type(QFileInfo(preferences.storagePath()).absolutePath());
        if ((directory != Type::directory && directory != Type::not_found) ||
            (config != Type::regular && config != Type::not_found))
            return stop("Check the shared preferences file.");
        for (const auto& file : std::as_const(files))
            if (!file.original || file.inspect() != file.original)
                return stop(file.label + " changed or cannot be verified. Check the file "
                                         "and reopen the dialog.");
        // Even a partial cleanup can remove a local definition. Its redo
        // history must never bring a discarded search or note state back.
        edits.clear();
        for (auto& file : files) {
            const bool present = file.original && !file.original->digest.isEmpty();
            if (!file.remove())
                return stop(file.label + " cleanup stopped. Check file access and locks. "
                                         "Reopen the dialog if files changed.");
            if (present)
                done.append(file.label);
        }
        if (auto error = preferences.forgetProject(owner); !error.isEmpty())
            return stop(error);
        if (!project || owner != projectId() || path != projectPath || !dialog->isVisible())
            return;
        // Don't call closeProject(): it writes a new workspace for the departing project.
        cancelLarge();
        const bool deleted = mapp::Project::remove_local(std::move(project), path);
        projectPath.clear();
        dialog->accept();
        setWindowTitle("MAPP   /   Comparison workspace");
        showSource({}, {"", 0}, "Local workspace");
        statusBar()->showMessage(
            deleted ? "Local project deleted. Originals, exports and backups retained."
                    : "Local settings removed. Database deletion failed. Check access and reopen "
                      "the original project to retry. Backups retained.");
    });
    restoreFocusOnClose(dialog);
    dialog->resize(580, dialog->sizeHint().height());
    dialog->open();
    dialog->activateWindow();
    cancel->setFocus();
}
} // namespace desktop
