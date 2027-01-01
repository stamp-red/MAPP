#include "commands.hpp"
#include "preferences.hpp"
#include "settings_migration.hpp"
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLockFile>
#include <QMenu>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <algorithm>
#include <optional>
#include <utility>

namespace desktop {
namespace {
constexpr int limit = 64 * 1024;
constexpr auto malformed =
    "Invalid or unsupported shortcut file. Using defaults and preserving the file.";
constexpr auto failure = "Cannot save keyboard shortcuts. Check the settings folder and retry.";

// A missing file is the initial empty store. An empty or unreadable file is an error.
std::optional<QByteArray> readStore(const QString& path) {
    if (path.isEmpty())
        return {};
    QFile file(path);
    if (!file.exists())
        return QByteArray{};
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const auto bytes = file.read(limit + 1);
    if (file.error() != QFile::NoError || bytes.isEmpty() || bytes.size() > limit)
        return {};
    return bytes;
}

QString format(const QList<QKeySequence>& keys) {
    QStringList names;
    for (const auto& key : keys)
        names.append(key.toString(QKeySequence::NativeText));
    return names.isEmpty() ? QString("Unassigned") : names.join("  /  ");
}
} // namespace

QAction* CommandRegistry::add(QMenu* menu, QString id, QString label, QString key, QString alias) {
    auto* action = menu->addAction(label);
    QList<QKeySequence> defaults;
    if (!key.isEmpty())
        defaults.append(QKeySequence(key));
    if (!alias.isEmpty())
        defaults.append(QKeySequence(alias));
    action->setShortcuts(defaults);
    entries.append({std::move(id), action, defaults});
    return action;
}

void CommandRegistry::setProjectState(bool open, bool writable) {
    for (const auto& command : entries) {
        if (command.id.startsWith("project."))
            command.action->setEnabled(open);
        else if (command.id.startsWith("write."))
            command.action->setEnabled(open && writable);
    }
}

QList<QAction*> CommandRegistry::available() const {
    QList<QAction*> actions;
    for (const auto& command : entries)
        if (command.action->isEnabled() && command.action->isVisible())
            actions.append(command.action);
    return actions;
}

QAction* CommandRegistry::action(const QString& id) const {
    for (const auto& command : entries)
        if (command.id == id)
            return command.action;
    return nullptr;
}

QString CommandRegistry::hint(const QString& id) const {
    for (const auto& command : entries)
        if (command.id == id) {
            const auto shortcut = command.action->shortcut();
            return shortcut.isEmpty() ? command.action->text() : shortcut.toString();
        }
    return {};
}

QString CommandRegistry::validate(const Bindings& bindings) const {
    // All window actions can overlap, including currently unavailable commands.
    // Dialog-local shortcuts are in a different context.
    QMap<QKeySequence, QString> used;
    for (const auto& key : {"Alt+F", "Alt+P", "Alt+H", "Alt+C", "Alt+X"})
        used.insert(QKeySequence(key), "the menu bar");
    for (const auto& command : entries) {
        const auto key = bindings.constFind(command.id);
        auto shortcuts = command.defaults;
        if (key != bindings.cend()) {
            shortcuts.clear();
            if (!key->isEmpty()) {
                const auto combination = (*key)[0];
                const auto code = combination.key();
                const bool modified = combination.keyboardModifiers() &
                                      (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
                if (key->count() != 1 || code == Qt::Key_unknown ||
                    (!modified && (code < Qt::Key_F1 || code > Qt::Key_F35)) ||
                    QKeySequence(key->toString()) != *key)
                    return QString("%1 needs a function key or a single shortcut with Ctrl, Alt or "
                                   "Meta.")
                        .arg(command.action->text());
                shortcuts.append(*key);
            }
        }
        for (const auto& sequence : shortcuts) {
            if (used.contains(sequence))
                return QString("%1 conflicts with %2 and %3. Change or clear one binding.")
                    .arg(sequence.toString(QKeySequence::NativeText), used.value(sequence),
                         command.action->text());
            used.insert(sequence, command.action->text());
        }
    }
    return {};
}

QString CommandRegistry::load(const Preferences& preferences) {
    const auto bytes = readStore(preferences.shortcutPath());
    auto decode = [&]() -> QString {
        if (!bytes)
            return malformed;
        if (bytes->isEmpty())
            return {};
        if (!strictSettingsDocument(*bytes))
            return malformed;
        const auto root = QJsonDocument::fromJson(*bytes).object();
        if (root.size() != 2 || root["schema"].toInteger() != 1 || !root["bindings"].isObject())
            return malformed;
        const auto saved = root["bindings"].toObject();
        for (auto item = saved.begin(); item != saved.end(); ++item) {
            const auto sequence = QKeySequence(item.value().toString());
            if (!item.value().isString() || sequence.toString() != item.value().toString() ||
                std::ranges::none_of(entries, [&](const auto& c) { return c.id == item.key(); }))
                return malformed;
            overrides.insert(item.key(), sequence);
        }
        return validate(overrides).isEmpty() ? QString{} : QString(malformed);
    };
    overrides.clear();
    warning = decode();
    if (!warning.isEmpty())
        overrides.clear();
    original = bytes.value_or(QByteArray{});
    for (const auto& command : entries) {
        if (overrides.contains(command.id))
            command.action->setShortcut(overrides.value(command.id));
        else
            command.action->setShortcuts(command.defaults);
    }
    return warning;
}

QString CommandRegistry::save(const QString& path, const Bindings& bindings) const {
    QJsonObject changes;
    for (auto it = bindings.cbegin(); it != bindings.cend(); ++it)
        changes.insert(it.key(), it.value().toString(QKeySequence::PortableText));
    const auto bytes = QJsonDocument(QJsonObject{{"schema", 1}, {"bindings", changes}})
                           .toJson(QJsonDocument::Compact);
    if (bytes.size() > limit || !QDir().mkpath(QFileInfo(path).absolutePath()))
        return failure;
    QLockFile lock(path + ".lock");
    if (!lock.tryLock())
        return failure;
    if (readStore(path) != original)
        return "Keyboard shortcuts changed on disk. Restart before editing.";
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return failure;
    return {};
}

void CommandRegistry::edit(QWidget* parent, Preferences& preferences) {
    QDialog dialog(parent);
    dialog.setWindowTitle("Keyboard shortcuts");
    dialog.setObjectName("shortcutEditor");
    dialog.resize(510, 205);
    auto* form = new QFormLayout(&dialog);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    auto* instructions =
        new QLabel("Select a command and press a new shortcut. Tab moves between controls. "
                   "Apply updates every workspace window.");
    instructions->setWordWrap(true);
    form->addRow(instructions);
    auto* choice = new QComboBox;
    for (const auto& command : entries)
        choice->addItem(command.action->text(), command.id);
    form->addRow("&Command", choice);
    auto* keys = new QKeySequenceEdit;
    keys->setMaximumSequenceLength(1);
    form->addRow("&Shortcut", keys);
    auto* defaults = new QLabel;
    form->addRow("Default", defaults);
    auto* message = new QLabel;
    message->setObjectName("shortcutStatus");
    message->setTextFormat(Qt::PlainText);
    message->setWordWrap(true);
    form->addRow(message);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel);
    auto* clear = buttons->addButton("Clear binding", QDialogButtonBox::ActionRole);
    clear->setObjectName("clearBinding");
    auto* reset = buttons->addButton("Reset all", QDialogButtonBox::ResetRole);
    auto* apply = buttons->button(QDialogButtonBox::Apply);
    for (auto* button : buttons->findChildren<QPushButton*>())
        button->setFocusPolicy(Qt::StrongFocus);
    form->addRow(buttons);
    auto draft = overrides;
    auto update = [&] {
        auto error = warning.isEmpty() ? validate(draft) : warning;
        clear->setEnabled(warning.isEmpty() && !keys->keySequence().isEmpty());
        apply->setEnabled(error.isEmpty() && draft != overrides);
        message->setText(error.isEmpty()
                             ? QString("Custom bindings in this draft · %1").arg(draft.size())
                             : error);
    };
    auto show = [&] {
        const QSignalBlocker guard(keys);
        const auto& command = entries.at(choice->currentIndex());
        keys->setKeySequence(draft.value(command.id, command.defaults.value(0)));
        defaults->setText(format(command.defaults));
        update();
    };
    QObject::connect(choice, &QComboBox::currentIndexChanged, &dialog, show);
    QObject::connect(keys, &QKeySequenceEdit::keySequenceChanged, &dialog,
                     [&](const QKeySequence& sequence) {
                         const auto& command = entries.at(choice->currentIndex());
                         if (sequence == command.defaults.value(0))
                             draft.remove(command.id);
                         else
                             draft.insert(command.id, sequence);
                         update();
                     });
    QObject::connect(clear, &QPushButton::clicked, keys, &QKeySequenceEdit::clear);
    QObject::connect(reset, &QPushButton::clicked, &dialog, [&] {
        draft.clear();
        show();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(apply, &QPushButton::clicked, &dialog, [&] {
        const auto error = save(preferences.shortcutPath(), draft);
        if (!error.isEmpty()) {
            message->setText(error);
            return;
        }
        emit preferences.shortcutsChanged();
        dialog.accept();
    });
    keys->setEnabled(warning.isEmpty());
    reset->setEnabled(warning.isEmpty());
    show();
    dialog.exec();
}
} // namespace desktop
