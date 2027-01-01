#include "bundle_reader.hpp"
#include "bundle_bytes.hpp"
#include "comparison.hpp"
#include "mapp/verify.hpp"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QTabWidget>
#include <QTableView>
#include <QTextBlock>
#include <QVBoxLayout>

namespace desktop {
namespace {
using namespace mapp::evidence;

QLabel* label(const QString& name, const QString& text) {
    auto* item = new QLabel(text);
    item->setObjectName(name);
    item->setTextFormat(Qt::PlainText);
    item->setWordWrap(true);
    return item;
}

class Member final : public QWidget {
    QCheckBox* exact = new QCheckBox("Escaped &bytes");
    QPlainTextEdit* view = new QPlainTextEdit;
    QLabel* notice = label("jumpNotice", "No line on this side for the selected row.");

  public:
    Member(const QString& name, std::string_view data) {
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 10, 0, 0);
        auto* bar = new QHBoxLayout;
        bar->addWidget(label({}, QString("%1  ·  %2 bytes").arg(name).arg(data.size())), 1);
        notice->hide();
        bar->addWidget(notice, 1);
        bar->addWidget(exact);
        layout->addLayout(bar);
        view->setObjectName(name);
        view->setAccessibleName(name);
        view->setReadOnly(true);
        view->setTabChangesFocus(true);
        view->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        view->setLineWrapMode(QPlainTextEdit::NoWrap);
        view->setPlaceholderText(data.empty() ? "Present, empty file"
                                              : "Choose Escaped bytes to inspect this content.");
        layout->addWidget(view);
        const QByteArray bytes(data.data(), data.size());
        auto display = [this, bytes](bool escaped) {
            view->setPlainText(escaped ? escapedBundleBytes(bytes) : QString::fromUtf8(bytes));
        };
        connect(exact, &QCheckBox::toggled, this, display);
        display(false);
    }

    void hideEvent(QHideEvent* event) override {
        notice->hide();
        QWidget::hideEvent(event);
    }

    void jump(const mapp::Occurrence* occurrence) {
        // Only escaped mode gives one text block per LF, even for lone CR or U+2029.
        notice->setVisible(!occurrence);
        exact->setChecked(true);
        const auto block =
            view->document()->findBlockByNumber(occurrence ? int(occurrence->id.ordinal) - 1 : 0);
        QTextCursor cursor(block);
        if (occurrence)
            cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        view->setTextCursor(cursor);
        view->centerCursor();
        view->setFocus();
    }
};

template <typename Frame>
void members(QTabWidget* tabs, const Frame& frame, Comparison* comparison, QHBoxLayout* footer) {
    auto add = [&](const char* name, const char* heading) -> Member* {
        const auto data = frame.member(name);
        if (!data)
            return nullptr;
        auto* page = new Member(name, *data);
        tabs->addTab(page, heading);
        return page;
    };
    auto* a = add("left.txt", "A  ·  left.txt");
    auto* b = add("right.txt", "B  ·  right.txt");
    add("result.txt", "Stored result");
    add("manifest.txt", "Manifest");
    add("commentary.txt", "Commentary");
    if (!comparison)
        return;

    auto bind = [=](const char* name, const char* key, auto action) {
        const QKeySequence shortcut(key);
        auto* button = new QPushButton(
            QString("%1   %2").arg(name, shortcut.toString(QKeySequence::NativeText)));
        button->setAutoDefault(false);
        QObject::connect(new QShortcut(shortcut, tabs), &QShortcut::activated, button,
                         &QPushButton::click);
        QObject::connect(button, &QPushButton::clicked, tabs, action);
        footer->addWidget(button);
    };
    auto jump = [=](bool left) {
        auto* page = left ? a : b;
        tabs->setCurrentWidget(page);
        page->jump(comparison->currentLine(left));
    };
    bind("Source A", "Ctrl+1", [jump] { jump(true); });
    bind("Source B", "Ctrl+2", [jump] { jump(false); });
    bind("Comparison", "Ctrl+0", [=] {
        tabs->setCurrentWidget(comparison);
        comparison->table->setFocus();
    });
    QObject::connect(new QShortcut(QKeySequence("Ctrl+J"), tabs), &QShortcut::activated, tabs, [=] {
        if (tabs->currentWidget() == comparison)
            comparison->flip();
    });
}
} // namespace

QDialog* bundleReader(const QString& path, QWidget* parent) {
    auto* dialog = new QDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("Received bundle — MAPP");
    auto* layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(12);
    auto* header = new QHBoxLayout;
    auto* title = label("bundleStatus", "Cannot open bundle");
    auto font = title->font();
    font.setBold(true);
    font.setPointSize(18);
    title->setFont(font);
    header->addWidget(title, 1);
    auto* mode = label({}, "Offline   /   Read only");
    mode->setWordWrap(false);
    header->addWidget(mode);
    layout->addLayout(header);
    auto* report = label("bundleReport", "Choose a readable, regular local file.");
    layout->addWidget(report);
    auto* footer = new QHBoxLayout;
    auto* navigation = new QHBoxLayout;
    footer->addLayout(navigation);
    footer->addStretch();
    auto* close = new QDialogButtonBox(QDialogButtonBox::Close);
    footer->addWidget(close);
    layout->addLayout(footer);
    QObject::connect(close, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    dialog->resize(580, 180);

    QFile file(path);
    const QFileInfo info(file);
    if (!info.isFile() || info.isSymLink() ||
        !file.open(QIODevice::ReadOnly | QIODevice::Unbuffered))
        return dialog;
    const auto bytes = file.read(max_bundle_bytes + 1);
    if (file.error() != QFile::NoError)
        return dialog;
    if (bytes.size() > qsizetype(max_bundle_bytes)) {
        report->setText("This file exceeds the 21,504-byte limit.");
        return dialog;
    }
    if (!file.atEnd())
        return dialog;
    const std::string_view data(bytes.constData(), bytes.size());
    const auto contents = inspect_frame(data);
    const auto* newer = std::get_if<NewerBundle>(&contents);
    Comparison* comparison = nullptr;
    if (newer) {
        title->setText("Newer bundle  ·  Inspection only");
        report->setText(QString::fromStdString(newer->reason()) + " " +
                        QString::fromUtf8(FrameVerification::authorship.data()));
    } else {
        const auto result = verify_frame(data);
        report->setText(QString::fromStdString(result.explanation()));
        if (result.frame_error || result.integrity != Integrity::matched)
            return dialog;
        const auto& frame = std::get<ValidatedFrame>(contents);
        mode->setText(
            QString("Bundle v1   /   %1 files   /   Read only").arg(frame.bundle().members.size()));
        if (result.recomputed) {
            title->setText(result.reproduction == Reproduction::matched ? "Result reproduced"
                                                                        : "Result disagreement");
            comparison = new Comparison;
            comparison->showBundleLines(*frame.member("left.txt"), *frame.member("right.txt"));
            comparison->table->selectRow(0);
            comparison->layout()->setContentsMargins(0, 10, 0, 0);
        } else {
            title->setText("Inspection only");
        }
    }

    auto* tabs = new QTabWidget;
    tabs->setDocumentMode(true);
    tabs->setAccessibleName("Bundle contents");
    layout->insertWidget(2, tabs, 1);
    if (comparison)
        tabs->addTab(comparison, "Lines v1  ·  Recomputed");
    if (newer)
        members(tabs, *newer, nullptr, navigation);
    else
        members(tabs, std::get<ValidatedFrame>(contents), comparison, navigation);
    if (comparison)
        comparison->table->setFocus();
    else
        tabs->setFocus();
    dialog->resize(950, 650);
    return dialog;
}
} // namespace desktop
