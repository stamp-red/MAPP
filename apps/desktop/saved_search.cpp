#include "saved_search.hpp"
#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLockFile>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <cmath>

namespace desktop {
namespace {
constexpr int maxBytes = 1024 * 1024;
constexpr int maxNames = 128;

std::optional<QByteArray> readStore(const QString& path) {
    QFileInfo file(path);
    QFileInfo dir(file.absolutePath());
    if (path.isEmpty() || dir.isSymLink() || file.isSymLink() ||
        (dir.exists() && (!dir.isDir() || !dir.isReadable())))
        return {};
    if (!file.exists())
        return QByteArray{};
    QFile input(path);
    if (!file.isFile() || !input.open(QIODevice::ReadOnly))
        return {};
    const auto data = input.read(maxBytes + 1);
    if (data.isEmpty() || data.size() > maxBytes || input.error() != QFile::NoError)
        return {};
    return data;
}

bool replaceStore(const QString& path, const QByteArray& original, const QByteArray& bytes) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QLockFile lock(path + ".lock");
    if (!lock.tryLock() || readStore(path) != original)
        return false;
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) &&
           file.setPermissions(QFile::ReadOwner | QFile::WriteOwner) &&
           file.write(bytes) == bytes.size() && file.commit();
}

QJsonObject encode(const SavedSearch& item) {
    QJsonArray revisions, notes;
    for (const auto& key : item.sources.revisions)
        revisions.append(qint64(key.number));
    for (auto id : item.sources.results)
        notes.append(qint64(id));
    QJsonObject data{{"term", item.term},         {"matchCase", item.matchCase},
                     {"scope", int(item.target)}, {"ordinal", qint64(item.ordinal)},
                     {"revisions", revisions},    {"notes", notes}};
    if (item.filter) {
        QJsonArray groups;
        for (const auto& group : item.filter->rules.groups) {
            QJsonArray conditions;
            for (const auto& c : group.conditions)
                conditions.append(QJsonArray{int(c.field), int(c.missing), c.enabled, c.exclude,
                                             c.minimum ? QJsonValue(*c.minimum) : QJsonValue(),
                                             c.maximum ? QJsonValue(*c.maximum) : QJsonValue()});
            groups.append(QJsonArray{group.any, conditions});
        }
        data.insert("filter", QJsonArray{item.filter->route, item.filter->rules.any, groups});
    }
    return data;
}

std::optional<SavedSearch> decode(const QJsonObject& data, const std::string& project) {
    SavedSearch item;
    item.term = data["term"].toString();
    item.matchCase = data["matchCase"].toBool();
    const auto scope = data["scope"].toInt(-1);
    const auto ordinal = data["ordinal"].toInteger(-1);
    if (item.term.isEmpty() || item.term.size() > 32767 || scope < SavedSearch::selection ||
        scope > SavedSearch::project || ordinal < 0 ||
        (scope == SavedSearch::selection) != (ordinal > 0))
        return {};
    item.target = static_cast<SavedSearch::Target>(scope);
    item.ordinal = std::size_t(ordinal);
    for (auto value : data["revisions"].toArray()) {
        auto id = value.toInteger();
        auto& revisions = item.sources.revisions;
        if (id <= 0 || (!revisions.empty() && id <= revisions.back().number))
            return {};
        revisions.push_back({project, id});
    }
    for (auto value : data["notes"].toArray()) {
        auto id = value.toInteger();
        auto& notes = item.sources.results;
        if (id <= 0 || (!notes.empty() && id <= notes.back()))
            return {};
        notes.push_back(id);
    }
    if (scope != SavedSearch::project &&
        (item.sources.revisions.size() != 1 || !item.sources.results.empty()))
        return {};
    if (data.contains("filter")) {
        const auto filter = data["filter"].toArray();
        auto& saved = item.filter.emplace();
        saved.route = filter.at(0).toString();
        saved.rules.any = filter.at(1).toBool();
        for (auto value : filter.at(2).toArray()) {
            auto& group = saved.rules.groups.emplace_back();
            const auto groupData = value.toArray();
            group.any = groupData.at(0).toBool();
            for (auto clause : groupData.at(1).toArray()) {
                const auto rule = clause.toArray();
                const auto field = rule.at(0).toInt(-1), missing = rule.at(1).toInt(-1);
                if (field < Condition::status || field > Condition::textBytes ||
                    missing < Condition::skip || missing > Condition::only)
                    return {};
                auto& c = group.conditions.emplace_back();
                c.field = static_cast<Condition::Field>(field);
                c.missing = static_cast<Condition::Missing>(missing);
                c.enabled = rule.at(2).toBool();
                c.exclude = rule.at(3).toBool();
                if (rule.at(4).isDouble())
                    c.minimum = rule.at(4).toDouble();
                if (rule.at(5).isDouble())
                    c.maximum = rule.at(5).toDouble();
                for (auto bound : {c.minimum, c.maximum})
                    if (bound && (!std::isfinite(*bound) || *bound < 0 ||
                                  (c.field != Condition::duration && std::floor(*bound) != *bound)))
                        return {};
                if ((c.minimum && c.maximum && *c.minimum > *c.maximum) ||
                    (c.missing == Condition::only && (c.minimum || c.maximum)))
                    return {};
            }
        }
        if (saved.route.isEmpty() && saved.rules.groups.empty())
            return {};
    }
    // Reject malformed types, missing fields and unrecognized constraints instead of
    // silently broadening the search with deserialization defaults.
    if (encode(item) != data)
        return {};
    return item;
}

bool validName(const QString& name) {
    return !name.isEmpty() && name != "New search" && name == name.trimmed() && name.size() <= 80;
}
} // namespace

QString SearchFilter::summary() const {
    QStringList details{"History filters (rows only)"};
    if (!route.isEmpty())
        details << QString("Route contains “%1”").arg(route);
    QStringList groups;
    for (const auto& group : rules.groups) {
        QStringList conditions;
        for (const auto& c : group.conditions) {
            QString field = c.field == Condition::status     ? "Status"
                            : c.field == Condition::duration ? "Duration (ms)"
                                                             : "Text (bytes)";
            if (c.missing == Condition::only) {
                field += " missing";
            } else {
                if (c.exclude)
                    field += " outside";
                field += " " + (c.minimum ? QString::number(*c.minimum, 'g', 17) : QString("0")) +
                         "–" + (c.maximum ? QString::number(*c.maximum, 'g', 17) : QString("∞"));
                if (c.missing == Condition::include)
                    field += " or missing";
            }
            if (!c.enabled)
                field += " (off)";
            conditions << field;
        }
        if (!conditions.empty()) {
            auto text = conditions.join(group.any ? " or " : " and ");
            groups << (rules.groups.size() > 1 ? "(" + text + ")" : text);
        }
    }
    if (!groups.empty())
        details << groups.join(rules.any ? " or " : " and ");
    return details.join("   ·   ");
}

QString SavedSearch::scopeLabel() const {
    if (target == project)
        return QString("Pinned project · %1 snapshot%2 · %3 note%4")
            .arg(sources.revisions.size())
            .arg(sources.revisions.size() == 1 ? "" : "s")
            .arg(sources.results.size())
            .arg(sources.results.size() == 1 ? "" : "s");
    const auto revision = sources.revisions.front().number;
    return target == selection
               ? QString("Pinned selection · r%1 · row #%2").arg(revision).arg(ordinal)
               : QString("Pinned snapshot · r%1").arg(revision);
}

bool SavedSearchBar::load() {
    const auto bytes = readStore(path);
    if (!bytes)
        return false;
    original = *bytes;
    if (original.isEmpty())
        return true;
    const auto data = QJsonDocument::fromJson(original).object();
    const auto searches = data["searches"].toObject();
    if (data.size() != 3 || data["version"].toInt() != 1 || data["project"].toString() != owner ||
        !data["searches"].isObject() || searches.size() > maxNames)
        return false;
    for (auto it = searches.begin(); it != searches.end(); ++it) {
        const auto item = decode(it.value().toObject(), owner.toStdString());
        if (!validName(it.key()) || !item)
            return false;
        entries.insert(it.key(), *item);
    }
    return true;
}

SavedSearchBar::SavedSearchBar(const QString& storage, const mapp::Project& db)
    : path(storage), owner(QString::fromStdString(db.id())) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* row = new QHBoxLayout;
    layout->addLayout(row);
    auto* heading = new QLabel("Sa&ved searches");
    auto font = heading->font();
    font.setBold(true);
    heading->setFont(font);
    row->addWidget(heading);
    names = new QComboBox;
    names->setObjectName("savedSearches");
    names->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    names->setMinimumContentsLength(12);
    names->addItem("New search");
    heading->setBuddy(names);
    row->addWidget(names, 1);
    auto button = [row](const char* id, const char* label) {
        auto* action = new QPushButton(label);
        action->setObjectName(id);
        action->setAutoDefault(false);
        action->setFocusPolicy(Qt::StrongFocus);
        row->addWidget(action);
        return action;
    };
    auto* save = button("saveSearch", "Save as…");
    auto* rename = button("renameSearch", "Rename…");
    auto* duplicate = button("duplicateSearch", "Duplicate…");
    auto* remove = button("deleteSearch", "Delete…");
    message = new QLabel;
    message->setObjectName("savedSearchMessage");
    message->setTextFormat(Qt::PlainText);
    message->setWordWrap(true);
    layout->addWidget(message);
    message->hide();
    const bool loaded = load();
    if (loaded)
        names->addItems(entries.keys());
    const bool writable = loaded && !db.read_only();
    save->setEnabled(writable);
    if (!writable) {
        message->setText(loaded ? "Read-only project. You can run saved searches."
                                : "Cannot load saved searches. Changes are disabled.");
        message->show();
    }
    auto update = [=, this] {
        for (auto* action : {rename, duplicate, remove})
            action->setEnabled(writable && current());
    };
    update();
    connect(names, &QComboBox::currentIndexChanged, this, [=, this] {
        update();
        if (writable)
            message->hide();
        select(current());
    });
    connect(save, &QPushButton::clicked, this, [this] {
        if (auto item = capture())
            nameSearch(*item, false);
        else {
            message->setText("Enter search text and choose a saved source or Project.");
            message->show();
        }
    });
    connect(rename, &QPushButton::clicked, this, [this] { nameSearch(*current(), true); });
    connect(duplicate, &QPushButton::clicked, this, [this] { nameSearch(*current(), false); });
    connect(remove, &QPushButton::clicked, this, &SavedSearchBar::confirmDelete);
}

const SavedSearch* SavedSearchBar::current() const {
    if (names->currentIndex() <= 0)
        return nullptr;
    auto it = entries.constFind(names->currentText());
    return it == entries.cend() ? nullptr : &it.value();
}

void SavedSearchBar::nameSearch(const SavedSearch& item, bool rename) {
    auto* prompt = new QInputDialog(this);
    prompt->setAttribute(Qt::WA_DeleteOnClose);
    prompt->setWindowTitle(rename ? "Rename search" : "Save search");
    prompt->setLabelText("Search name (1–80 characters)\nNames, queries and filters are stored "
                         "locally in plain text. Results are not saved.");
    const auto prior = rename ? names->currentText() : QString{};
    prompt->setTextValue(prior);
    connect(prompt, &QInputDialog::textValueSelected, this,
            [this, prior, item](const QString& input) {
                if (!isVisible())
                    return;
                const auto name = input.trimmed();
                if (name == prior && !prior.isEmpty())
                    return;
                if (!validName(name) || entries.contains(name)) {
                    message->setText("Choose an unused name of 1–80 characters.");
                    message->show();
                    return;
                }
                auto next = entries;
                next.remove(prior);
                next.insert(name, item);
                commit(std::move(next), name);
            });
    prompt->open();
}

void SavedSearchBar::confirmDelete() {
    auto* prompt = new QMessageBox(QMessageBox::Question, "Delete saved search", {},
                                   QMessageBox::Yes | QMessageBox::Cancel, this);
    prompt->setAttribute(Qt::WA_DeleteOnClose);
    prompt->setTextFormat(Qt::PlainText);
    const auto name = names->currentText();
    prompt->setText(QString("Delete “%1”? The project records will be kept.").arg(name));
    prompt->setDefaultButton(QMessageBox::Cancel);
    connect(prompt, &QMessageBox::finished, this, [this, name](int result) {
        if (result != QMessageBox::Yes || !isVisible())
            return;
        auto next = entries;
        next.remove(name);
        commit(std::move(next), {});
    });
    prompt->open();
}

void SavedSearchBar::commit(Entries next, const QString& name) {
    QJsonObject searches;
    for (auto it = next.cbegin(); it != next.cend(); ++it)
        searches.insert(it.key(), encode(it.value()));
    const auto bytes =
        QJsonDocument(QJsonObject{{"version", 1}, {"project", owner}, {"searches", searches}})
            .toJson(QJsonDocument::Compact);
    if (next.size() > maxNames || bytes.size() > maxBytes) {
        message->setText("Saved searches are limited to 128 names and 1 MiB per project.");
        message->show();
        return;
    }
    if (!replaceStore(path, original, bytes)) {
        message->setText("Cannot save. Reopen Search text to check for changes and try again.");
        message->show();
        return;
    }
    original = bytes;
    entries = std::move(next);
    {
        const QSignalBlocker blocker(names);
        names->clear();
        names->addItem("New search");
        names->addItems(entries.keys());
        names->setCurrentIndex(-1);
    }
    names->setCurrentIndex(name.isEmpty() ? 0 : names->findText(name));
}
} // namespace desktop
