#include "mapp/accounting.hpp"
#include "workspace.hpp"

#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStatusBar>
#include <QTemporaryFile>
#include <QVBoxLayout>
#include <QVersionNumber>
#include <filesystem>

namespace desktop {
namespace {
bool saveNew(const Preferences& preferences, const QString& path, const QByteArray& bytes) {
    namespace fs = std::filesystem;
    const auto name = QDir::fromNativeSeparators(path);
    if (!QDir::isAbsolutePath(name) || name.startsWith("//") || name.contains(QChar::Null) ||
        !name.endsWith(".txt", Qt::CaseInsensitive))
        return false;
#ifdef Q_OS_WIN
    if (name.mid(2).contains(':'))
        return false;
#endif
    const auto requested = QFile(name).filesystemFileName();
    if (!requested.is_absolute())
        return false;
    std::error_code error;
    const auto folder = fs::canonical(requested.parent_path(), error);
    if (error)
        return false;
    const auto target = folder / requested.filename();
    if (preferences.isStoragePath(QFileInfo(target).absoluteFilePath()))
        return false;

    // Publish the completed file under a *new* name in the same folder. A hard link
    // fails atomically for an occupied name, including a dangling symlink.
    QTemporaryFile output(QDir(QFileInfo(folder).absoluteFilePath()).filePath(".mapp-XXXXXX"));
    if (!output.open() || output.write(bytes) != bytes.size() || !output.flush())
        return false;
    const auto temp = output.fileName();
    output.close();
    if (temp.isEmpty() || output.error() != QFileDevice::NoError)
        return false;
    fs::create_hard_link(QFile(temp).filesystemFileName(), target, error);
    return !error;
}

QLabel* heading(const QString& text) {
    auto* label = new QLabel(text);
    auto font = label->font();
    font.setBold(true);
    label->setFont(font);
    return label;
}
} // namespace

void Workspace::reviewDiagnostics() {
    // Capture only counts, numeric versions and a typed reason. Error messages,
    // paths, names and arbitrary source strings never enter the report.
    const auto counts = rows.hasSource() ? mapp::account(rows.snapshot()) : mapp::Accounting{};
    auto reason = [this] {
        switch (importFailure) {
        case ImportFailure::textLimit:
            return "text_limit";
        case ImportFailure::retention:
            return "retention_unreadable";
        case ImportFailure::largeStart:
            return "large_start_failed";
        case ImportFailure::largeRead:
            return "large_read_failed";
        case ImportFailure::none:
            return "none";
        }
        return "unknown";
    };
    const auto report =
        QStringLiteral("MAPP diagnostics v1\n"
                       "app_version    " MAPP_VERSION "\n"
                       "qt_version     %1\n"
                       "project_schema %2\n\n"
                       "total          %3\n"
                       "invalid        %4\n"
                       "oversize       %5\n"
                       "excluded       %6\n"
                       "admitted       %7\n"
                       "evicted        %8\n"
                       "retained       %9\n\n"
                       "import_failure %10\n")
            .arg(QVersionNumber::fromString(QString::fromLatin1(qVersion())).toString())
            .arg(mapp::Project::schema_version)
            .arg(counts.total)
            .arg(counts.invalid)
            .arg(counts.oversize)
            .arg(counts.excluded)
            .arg(counts.admitted)
            .arg(counts.evicted)
            .arg(counts.retained)
            .arg(reason());
    const auto bytes = report.toUtf8();

    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("Review diagnostics");
    dialog->setObjectName("diagnostics");
    auto* grid = new QGridLayout(dialog);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(10);
    grid->addWidget(heading("File preview"), 0, 0);
    grid->addWidget(new QLabel(QString("UTF-8   ·   %1 bytes").arg(bytes.size())), 0, 1,
                    Qt::AlignRight);
    auto* preview = new QPlainTextEdit;
    preview->setObjectName("diagnosticPreview");
    preview->setAccessibleName("Complete diagnostic file");
    auto fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    fixed.setStyleHint(QFont::Monospace);
    fixed.setFixedPitch(true);
    preview->setFont(fixed);
    preview->document()->setDocumentMargin(10);
    preview->setReadOnly(true);
    preview->setTabChangesFocus(true);
    preview->setPlainText(report);
    grid->addWidget(preview, 1, 0, 1, 2);
    auto* notes = new QVBoxLayout;
    notes->setSpacing(4);
    notes->addWidget(heading("Current source"));
    auto* scope = new QLabel("Counts include filtered rows. The code shows the last import failure "
                             "since this source opened.");
    scope->setWordWrap(true);
    notes->addWidget(scope);
    notes->addSpacing(10);
    notes->addWidget(heading("Left out"));
    auto* omitted =
        new QLabel("Paths, identifiers, source data, notes, settings, logs and error messages.");
    omitted->setObjectName("diagnosticOmissions");
    omitted->setWordWrap(true);
    notes->addWidget(omitted);
    notes->addStretch();
    notes->addWidget(heading("Local file only"));
    auto* local = new QLabel("MAPP never uploads this file. Keep it outside synced folders.");
    local->setWordWrap(true);
    notes->addWidget(local);
    grid->addLayout(notes, 1, 2);
    grid->setColumnStretch(0, 1);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(2, 1);

    auto* path = new QLineEdit;
    path->setObjectName("diagnosticPath");
    path->setPlaceholderText("Full path to a new .txt file");
    auto* label = new QLabel("&Destination");
    label->setBuddy(path);
    auto* destination = new QHBoxLayout;
    destination->setSpacing(12);
    destination->addWidget(label);
    destination->addWidget(path, 1);
    grid->addLayout(destination, 2, 0, 1, 3);
    auto* problem = new QLabel;
    problem->setObjectName("diagnosticError");
    problem->setWordWrap(true);
    problem->hide();
    grid->addWidget(problem, 3, 0, 1, 3);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel | QDialogButtonBox::Save);
    auto* save = buttons->button(QDialogButtonBox::Save);
    save->setAutoDefault(false);
    save->setEnabled(false);
    buttons->button(QDialogButtonBox::Cancel)->setAutoDefault(false);
    grid->addWidget(buttons, 4, 0, 1, 3);
    connect(path, &QLineEdit::textChanged, dialog, [=](const QString& name) {
        problem->hide();
        save->setEnabled(!name.isEmpty());
    });
    connect(buttons, &QDialogButtonBox::accepted, dialog, [=, this] {
        if (!dialog->isVisible())
            return;
        if (!saveNew(preferences, path->text(), bytes)) {
            problem->setText("Cannot save. Use a new .txt path outside MAPP settings in a writable "
                             "local folder that supports hard links.");
            problem->show();
            path->setFocus();
            return;
        }
        dialog->accept();
        statusBar()->showMessage("Diagnostic file saved locally.", 5000);
    });
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(this, &Workspace::sourceChanging, dialog, &QDialog::reject);
    restoreFocusOnClose(dialog);
    dialog->resize(640, 380);
    dialog->open();
    preview->setFocus();
}
} // namespace desktop
