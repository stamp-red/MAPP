#include "project_tabs.hpp"
#include "history_table.hpp"
#include "workspace.hpp"
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QScreen>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStatusBar>
#include <algorithm>
#include <climits>
#include <utility>

namespace desktop {
namespace {
constexpr int maxTabs = 16;
constexpr int maxBytes = 32 * 1024;
constexpr auto unavailable = "Snapshot unavailable. Close this tab or reset the project workspace.";

size_t ordinal(const std::optional<Identity>& id) {
    return id ? id->ordinal : 0;
}
} // namespace

QString ProjectTabs::Tab::label() const {
    QString text = note       ? QString("Snapshot #%1").arg(note)
                   : revision ? QString("r%1").arg(revision)
                              : QString("Empty project");
    if (unavailable)
        return "Unavailable · " + text;
    if (a && b)
        text += QString(" · #%1 / #%2").arg(a).arg(b);
    return text;
}

bool ProjectTabs::Tab::matches(const mapp::ComparisonNote& n) const {
    return note == n.result && revision == n.source.number && a == n.a && b == n.b &&
           selection == n.selection;
}

ProjectTabs::ProjectTabs(Workspace& owner) : w(owner) {
    setObjectName("comparisonTabs");
    setAccessibleName("Project comparison tabs");
    setExpanding(false);
    setTabsClosable(true);
    setUsesScrollButtons(true);
    hide();
    connect(this, &QTabBar::currentChanged, this, [this](int index) {
        const bool keyboard = hasFocus();
        remember();
        activate(index);
        if (keyboard)
            setFocus();
    });
    connect(this, &QTabBar::tabCloseRequested, this, &ProjectTabs::remove);
}

void ProjectTabs::remember() {
    if (!w.project || isHidden() || tabs.isEmpty() || tabs[active].unavailable ||
        w.rows.revision() != mapp::Revision{w.projectId(), tabs[active].revision})
        return;
    auto& tab = tabs[active];
    const auto selection = w.diff->selection();
    if (tab.a != ordinal(w.slotA) || tab.b != ordinal(w.slotB) || tab.selection != selection)
        tab.note = 0;
    tab.chosen = ordinal(w.chosen);
    tab.a = ordinal(w.slotA);
    tab.b = ordinal(w.slotB);
    tab.selection = selection;
    setTabText(active, tab.label());
}

void ProjectTabs::suspend() {
    // A session-only source temporarily hides the project, even on a clean exit.
    remember();
    hide();
    if (!w.project) {
        tabs.clear();
        const QSignalBlocker guard(this);
        while (count())
            removeTab(count() - 1);
    }
}

void ProjectTabs::populate() {
    const QSignalBlocker guard(this);
    while (count())
        removeTab(count() - 1);
    for (const auto& tab : tabs)
        addTab(tab.label());
    setCurrentIndex(active);
    show();
}

void ProjectTabs::open(Snapshot latest, const mapp::Revision& key) {
    pending.reset();
    QRect bounds;
    QList<int> sizes;
    tabs.clear();
    active = 0;
    latestRevision = key.number;
    writable = read(bounds, sizes);
    if (!writable ||
        (key.number && std::ranges::all_of(tabs, [](const Tab& tab) { return tab.revision == 0; })))
        tabs.clear();
    const bool newer =
        latestRevision < key.number &&
        std::ranges::none_of(tabs, [&](const Tab& tab) { return tab.revision == key.number; });
    if (tabs.isEmpty() || (newer && tabs.size() < maxTabs)) {
        // A commit made elsewhere opens at the latest revision, leaving earlier comparisons.
        active = int(tabs.size());
        tabs.append(Tab{key.number});
    }
    latestRevision = key.number;
    if (std::ranges::any_of(tabs, [](const Tab& tab) { return tab.note; })) {
        std::vector<mapp::ComparisonNote> notes;
        try {
            notes = w.project->notes();
        } catch (const mapp::ProjectError&) {
            // Unreadable notes must never fall back to a newly computed result.
        }
        for (auto& tab : tabs)
            if (tab.note)
                tab.unavailable = std::ranges::none_of(
                    notes, [&](const auto& note) { return tab.matches(note); });
    }
    for (auto& tab : tabs)
        if (tab.revision > latestRevision)
            tab.unavailable = true;
    populate();
    if (tabs[active].revision == key.number)
        activate(active, std::move(latest));
    else
        activate(active);
    if (writable && bounds.isValid())
        place(bounds, sizes);
    else
        w.split->setSizes({350, 680});
    if (!writable)
        w.statusBar()->showMessage(
            "Cannot read this workspace. Reset project workspace to replace it.");
}

void ProjectTabs::activate(int index, std::optional<Snapshot> source) {
    active = index;
    auto& tab = tabs[index];
    const mapp::Revision key{w.projectId(), tab.revision};
    if (!tab.unavailable && !source) {
        try {
            source = key.number ? w.project->load(key) : Snapshot{};
        } catch (const mapp::ProjectError&) {
            tab.unavailable = true;
        }
    }
    if (!tab.unavailable) {
        w.restore(std::move(*source), key);
        auto resolve = [&](size_t n) -> std::optional<Identity> {
            if (!n)
                return {};
            Identity id{key, n};
            if (!w.rows.lookup(id))
                tab.unavailable = true;
            return id;
        };
        w.slotA = resolve(tab.a);
        w.slotB = resolve(tab.b);
        if (auto id = resolve(tab.chosen); id && !tab.unavailable) {
            const auto row = w.rows.position(*id);
            while (row >= w.rows.rowCount() && w.rows.canFetchMore())
                w.rows.fetchMore();
            w.history->setCurrentIndex(w.historyPane->indexForRow(row));
        }
        if (!tab.unavailable && tab.selection)
            tab.unavailable =
                !w.slotA || !w.slotB ||
                !w.diff->replay(*w.rows.lookup(*w.slotA), *w.rows.lookup(*w.slotB), *tab.selection);
        w.refreshPins();
    }
    if (tab.unavailable) {
        setTabText(index, tab.label());
        w.showSource({}, {key.project, 0}, tab.label());
        w.diff->clear(unavailable);
        w.statusBar()->showMessage(unavailable);
    }
}

void ProjectTabs::replace(Snapshot source, const mapp::Revision& key) {
    latestRevision = key.number;
    tabs[active] = Tab{key.number};
    populate();
    activate(active, std::move(source));
}

QString ProjectTabs::addProblem() const {
    if (!w.project || isHidden())
        return "Open or recover a project revision before opening a tab.";
    if (tabs.size() >= maxTabs)
        return "Close a tab first. Up to 16 comparisons can stay open.";
    return {};
}

void ProjectTabs::add(const mapp::ComparisonNote* note) {
    if (const auto problem = addProblem(); !problem.isEmpty()) {
        w.statusBar()->showMessage(problem);
        return;
    }
    if (!note) {
        try {
            if (const auto latest = w.project->latest())
                latestRevision = latest->number;
        } catch (const mapp::ProjectError&) {
            w.statusBar()->showMessage("Cannot read the latest project revision. Try again.");
            return;
        }
    }
    remember();
    Tab tab{latestRevision};
    if (note)
        tab = {note->source.number, note->result, note->a, note->a, note->b, note->selection};
    active = int(tabs.size());
    tabs.append(tab);
    populate();
    activate(active);
}

void ProjectTabs::remove(int index) {
    remember();
    tabs.removeAt(index);
    if (tabs.isEmpty())
        tabs.append(Tab{latestRevision});
    const bool switching = index == active;
    if (active > index || active == tabs.size())
        --active;
    populate();
    if (switching)
        activate(active);
}

void ProjectTabs::closeCurrent() {
    if (!isHidden())
        remove(active);
}

void ProjectTabs::next() {
    if (!isHidden() && count() > 1)
        setCurrentIndex((active + 1) % count());
}

void ProjectTabs::reset() {
    if (!w.project || isHidden()) {
        w.statusBar()->showMessage("Open or recover a project before resetting its workspace.");
        return;
    }
    writable = true;
    active = 0;
    tabs = {Tab{latestRevision}};
    populate();
    activate(active);
    place({}, {350, 680});
    if (!save())
        w.statusBar()->showMessage("Layout reset for this window. Could not save the reset.");
}

void ProjectTabs::showEvent(QShowEvent* event) {
    QTabBar::showEvent(event);
    if (pending) {
        const auto [bounds, sizes] = std::move(*pending);
        pending.reset();
        place(bounds, sizes);
    }
}

void ProjectTabs::place(QRect bounds, QList<int> sizes) {
    // The window manager's frame and the pane minima are unknown before first show.
    if (!w.isVisible()) {
        pending.emplace(bounds, sizes);
        return;
    }
    auto* screen = bounds.isValid() ? QGuiApplication::screenAt(bounds.center()) : nullptr;
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    if (!screen)
        return;
    const auto area = screen->availableGeometry();
    if (!bounds.isValid()) {
        bounds.setSize({1080, 660});
        bounds.moveCenter(area.center());
    }
    w.setWindowState(Qt::WindowNoState);
    const auto frame = w.frameGeometry().size() - w.size();
    w.resize(bounds.size().boundedTo(area.size() - frame));
    const auto remaining = (area.size() - w.frameGeometry().size()).expandedTo({0, 0});
    const auto end = area.topLeft() + QPoint(remaining.width(), remaining.height());
    w.move(std::clamp(bounds.x(), area.x(), end.x()), std::clamp(bounds.y(), area.y(), end.y()));
    w.split->setOrientation(w.width() < 800 ? Qt::Vertical : Qt::Horizontal);
    w.split->setSizes(sizes);
}

bool ProjectTabs::save() {
    // A reader can adjust its own view without replacing the writer's saved layout.
    if (w.project && w.project->read_only())
        return true;
    remember();
    if (!writable)
        return false;
    const auto path = w.preferences.workspacePath(w.projectId());
    if (path.isEmpty() || !QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QJsonArray entries;
    for (const auto& tab : tabs) {
        QJsonObject entry{{"revision", tab.revision},
                          {"note", tab.note},
                          {"chosen", qint64(tab.chosen)},
                          {"a", qint64(tab.a)},
                          {"b", qint64(tab.b)}};
        if (const auto& s = tab.selection)
            entry["result"] = QJsonObject{{"profile", qint64(s->profile)},
                                          {"second", s->second},
                                          {"transposed", s->transposed},
                                          {"lineA", qint64(s->line_a)},
                                          {"lineB", qint64(s->line_b)}};
        entries.append(entry);
    }
    auto bounds =
        w.isMaximized() || w.isFullScreen() ? w.normalGeometry() : QRect(w.pos(), w.size());
    if (pending)
        bounds = pending->first;
    auto sizes = pending ? pending->second : w.split->sizes();
    if (!sizes[0] && !sizes[1])
        sizes = {350, 680};
    QJsonObject root{{"version", 1},
                     {"latest", latestRevision},
                     {"active", active},
                     {"tabs", entries},
                     {"x", bounds.x()},
                     {"y", bounds.y()},
                     {"width", bounds.width()},
                     {"height", bounds.height()},
                     {"history", sizes[0]},
                     {"comparison", sizes[1]}};
    const auto bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

bool ProjectTabs::read(QRect& bounds, QList<int>& sizes) {
    QFile file(w.preferences.workspacePath(w.projectId()));
    if (!file.exists())
        return true;
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const auto bytes = file.read(maxBytes + 1);
    if (bytes.size() > maxBytes || file.error() != QFile::NoError)
        return false;
    const auto root = QJsonDocument::fromJson(bytes).object();
    const auto entries = root["tabs"].toArray();
    latestRevision = root["latest"].toInteger(-1);
    active = root["active"].toInt(-1);
    const int width = root["width"].toInt(), height = root["height"].toInt();
    const int x = root["x"].toInt(INT_MAX), y = root["y"].toInt(INT_MAX);
    const int history = root["history"].toInt(-1), comparison = root["comparison"].toInt(-1);
    if (root["version"].toInt() != 1 || latestRevision < 0 || entries.size() > maxTabs ||
        active < 0 || active >= entries.size() || width <= 0 || width > QWIDGETSIZE_MAX ||
        height <= 0 || height > QWIDGETSIZE_MAX || x < -QWIDGETSIZE_MAX || x > QWIDGETSIZE_MAX ||
        y < -QWIDGETSIZE_MAX || y > QWIDGETSIZE_MAX || history < 0 || history > QWIDGETSIZE_MAX ||
        comparison < 0 || comparison > QWIDGETSIZE_MAX || !(history || comparison))
        return false;
    bounds = {x, y, width, height};
    sizes = {history, comparison};
    auto number = [](const QJsonValue& value, size_t& target) {
        const auto n = value.toInteger(-1);
        if (!std::in_range<size_t>(n))
            return false;
        target = size_t(n);
        return true;
    };
    for (const auto& value : entries) {
        const auto entry = value.toObject();
        Tab tab;
        tab.revision = entry["revision"].toInteger(-1);
        tab.note = entry["note"].toInteger(-1);
        if (tab.revision < 0 || tab.note < 0 || !number(entry["chosen"], tab.chosen) ||
            !number(entry["a"], tab.a) || !number(entry["b"], tab.b))
            return false;
        if (entry.contains("result")) {
            const auto result = entry["result"].toObject();
            auto& s = tab.selection.emplace();
            s.profile = mapp::SavedProfile(result["profile"].toInteger(-1));
            if (!result["second"].isBool() || !result["transposed"].isBool() ||
                !number(result["lineA"], s.line_a) || !number(result["lineB"], s.line_b))
                return false;
            s.second = result["second"].toBool();
            s.transposed = result["transposed"].toBool();
        }
        tabs.append(tab);
    }
    return true;
}
} // namespace desktop
