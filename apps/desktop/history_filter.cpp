#include "workspace.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QShortcut>
#include <QTableView>
#include <QVBoxLayout>
#include <cmath>

namespace desktop {
namespace {
QComboBox* choice(QString name, QStringList options, int selected) {
    auto* box = new QComboBox;
    box->setAccessibleName(name);
    box->addItems(options);
    box->setCurrentIndex(selected);
    return box;
}

QPushButton* button(QString text) {
    auto* b = new QPushButton(text);
    b->setFocusPolicy(Qt::StrongFocus);
    b->setAutoDefault(false);
    return b;
}

QLineEdit* bound(QString name, std::optional<double> value) {
    auto* edit = new QLineEdit;
    edit->setAccessibleName(name);
    edit->setPlaceholderText(name);
    edit->setMinimumWidth(80);
    if (value)
        edit->setText(QString::number(*value, 'g', 17));
    return edit;
}

class ClauseEditor final : public QWidget {
    QComboBox *field, *operation, *missing;
    QCheckBox* enabled;
    QLineEdit *minimum, *maximum;

  public:
    QPushButton* remove;
    explicit ClauseEditor(const Condition& clause) {
        auto* line = new QHBoxLayout(this);
        line->setContentsMargins(0, 0, 0, 0);
        enabled = new QCheckBox("On");
        enabled->setAccessibleName("Enable condition");
        enabled->setChecked(clause.enabled);
        enabled->setFocusPolicy(Qt::StrongFocus);
        field = choice("Field", {"Status", "Duration (ms)", "Text (bytes)"}, clause.field);
        operation = choice("Range", {"Include", "Exclude"}, clause.exclude);
        minimum = bound("Minimum", clause.minimum);
        maximum = bound("Maximum", clause.maximum);
        missing = choice("Unavailable values", {"Skip missing", "Include missing", "Only missing"},
                         clause.missing);
        remove = button("Remove");
        line->addWidget(enabled);
        line->addWidget(field);
        line->addWidget(operation);
        line->addWidget(minimum, 1);
        line->addWidget(maximum, 1);
        line->addWidget(missing);
        line->addWidget(remove);
        auto update = [this] {
            const bool range = missing->currentIndex() != Condition::only;
            operation->setEnabled(range);
            minimum->setEnabled(range);
            maximum->setEnabled(range);
        };
        connect(missing, &QComboBox::currentIndexChanged, this, update);
        update();
        setFocusProxy(enabled);
    }

    bool read(Condition& clause, QLabel* warning) {
        clause.field = static_cast<Condition::Field>(field->currentIndex());
        clause.enabled = enabled->isChecked();
        clause.exclude = operation->currentIndex() == 1;
        clause.missing = static_cast<Condition::Missing>(missing->currentIndex());
        if (clause.missing == Condition::only)
            return true;
        auto parse = [&](QLineEdit* edit, std::optional<double>& result) {
            if (edit->text().trimmed().isEmpty())
                return true;
            bool ok = false;
            const double n = edit->text().toDouble(&ok);
            const bool whole = clause.field != Condition::duration;
            if (!ok || !std::isfinite(n) || n < 0 || (whole && std::floor(n) != n)) {
                warning->setText(whole
                                     ? "Enter a nonnegative whole number or leave the bound blank."
                                     : "Enter nonnegative milliseconds or leave the bound blank.");
                edit->setFocus();
                return false;
            }
            result = n;
            return true;
        };
        if (!parse(minimum, clause.minimum) || !parse(maximum, clause.maximum))
            return false;
        if (clause.minimum && clause.maximum && *clause.minimum > *clause.maximum) {
            warning->setText("The maximum must be at least the minimum.");
            maximum->setFocus();
            return false;
        }
        return true;
    }
};

class GroupEditor final : public QGroupBox {
    QComboBox* mode;
    QList<ClauseEditor*> editors;
    QVBoxLayout* lines;
    QPushButton* add;

    void append(const Condition& clause) {
        auto* editor = new ClauseEditor(clause);
        editors.append(editor);
        lines->addWidget(editor);
        connect(editor->remove, &QPushButton::clicked, this, [this, editor] {
            editors.removeOne(editor);
            editor->hide();
            editor->deleteLater();
            add->setFocus();
        });
        editor->setFocus();
    }

  public:
    explicit GroupEditor(const ConditionGroup& group) {
        auto* layout = new QVBoxLayout(this);
        auto* header = new QHBoxLayout;
        mode = choice("Conditions in this group", {"Match all conditions", "Match any condition"},
                      group.any);
        header->addWidget(mode);
        header->addStretch();
        add = button("Add condition");
        header->addWidget(add);
        layout->addLayout(header);
        lines = new QVBoxLayout;
        layout->addLayout(lines);
        connect(add, &QPushButton::clicked, this, [this] { append({}); });
        for (const auto& clause : group.conditions)
            append(clause);
        setFocusProxy(mode);
    }
    bool read(ConditionGroup& group, QLabel* warning) {
        group.any = mode->currentIndex() == 1;
        for (auto* editor : editors)
            if (!editor->read(group.conditions.emplace_back(), warning))
                return false;
        return true;
    }
};

class FilterDialog final : public QDialog {
    QComboBox* mode;
    QVBoxLayout* groups;
    QList<GroupEditor*> editors;
    QLabel* warning;
    void append(const ConditionGroup& group) {
        auto* editor = new GroupEditor(group);
        editor->setTitle(QString("Group %1").arg(editors.size() + 1));
        editors.append(editor);
        groups->addWidget(editor);
        editor->setFocus();
    }

  public:
    HistoryRules resultRules;
    FilterDialog(const HistoryRules& rules, QWidget* parent) : QDialog(parent) {
        setObjectName("historyFilter");
        setWindowTitle("Build history filter");
        resize(900, 510);
        auto* layout = new QVBoxLayout(this);
        auto* info =
            new QLabel("Ranges include both endpoints. Leave a bound blank for no limit. "
                       "Missing values follow the last choice even when excluding a range.");
        info->setWordWrap(true);
        layout->addWidget(info);
        auto* header = new QHBoxLayout;
        mode = choice("Groups", {"Match all groups", "Match any group"}, rules.any);
        header->addWidget(mode);
        header->addStretch();
        auto* add = button("Add group");
        header->addWidget(add);
        layout->addLayout(header);

        auto* scroll = new QScrollArea;
        auto* pane = new QWidget;
        groups = new QVBoxLayout(pane);
        groups->setAlignment(Qt::AlignTop);
        groups->setSizeConstraint(QLayout::SetMinAndMaxSize);
        scroll->setWidget(pane);
        scroll->setWidgetResizable(true);
        layout->addWidget(scroll, 1);
        connect(add, &QPushButton::clicked, this, [this] { append({false, {Condition{}}}); });
        for (const auto& group : rules.groups)
            append(group);
        if (editors.isEmpty())
            add->click();

        warning = new QLabel;
        warning->setWordWrap(true);
        layout->addWidget(warning);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel |
                                             QDialogButtonBox::Reset);
        layout->addWidget(buttons);
        auto* apply = buttons->button(QDialogButtonBox::Apply);
        apply->setDefault(true);
        new QShortcut(QKeySequence("Ctrl+Return"), this, apply, &QPushButton::click);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(buttons->button(QDialogButtonBox::Reset), &QPushButton::clicked, this, [this] {
            for (auto* editor : editors) {
                editor->hide();
                editor->deleteLater();
            }
            editors.clear();
            mode->setCurrentIndex(0);
            warning->clear();
            mode->setFocus();
        });
        connect(apply, &QPushButton::clicked, this, [this] {
            HistoryRules next;
            next.any = mode->currentIndex() == 1;
            for (auto* editor : editors) {
                ConditionGroup group;
                if (!editor->read(group, warning))
                    return;
                if (!group.conditions.empty())
                    next.groups.push_back(std::move(group));
            }
            resultRules = std::move(next);
            accept();
        });
        mode->setFocus();
    }
};
} // namespace

void Workspace::editConditions() {
    auto* dialog = new FilterDialog(rules, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(this, &Workspace::sourceChanging, dialog, &QDialog::reject);
    restoreFocusOnClose(dialog);
    connect(dialog, &QDialog::accepted, this, [this, dialog] {
        rules = std::move(dialog->resultRules);
        reorder();
        history->setFocus();
    });
    dialog->open();
    dialog->activateWindow();
}
} // namespace desktop
