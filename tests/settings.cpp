#include "mapp/settings.hpp"
#include "mapp/history_layout.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using mapp::SettingErrorCode;
using mapp::SettingScope;
using mapp::SettingsRegistry;
using mapp::SettingValue;

void require(bool condition, const std::string& case_name) {
    if (!condition)
        throw std::runtime_error(case_name);
}

void accepts(const SettingsRegistry& registry, const std::string& key, SettingScope scope,
             const SettingValue& value) {
    const auto error = registry.validate(key, scope, value);
    require(!error, "expected acceptance: " + key + (error ? " / " + error->message() : ""));
}

void rejects(const SettingsRegistry& registry, const std::string& key, SettingScope scope,
             const SettingValue& value, SettingErrorCode expected) {
    const auto error = registry.validate(key, scope, value);
    require(error.has_value(), "expected rejection: " + key);
    require(error->code == expected, "wrong rejection: " + key);
    const auto expected_message = std::string(mapp::setting_error_name(expected)) +
                                  (expected == SettingErrorCode::unknown_key ? "" : ": " + key);
    require(error->message() == expected_message,
            "nondeterministic or value-bearing diagnostic: " + key);
}

void construction_rejects(std::vector<mapp::SettingDefinition> definitions,
                          const std::string& message) {
    try {
        const SettingsRegistry registry(std::move(definitions));
        (void)registry;
    } catch (const std::invalid_argument& error) {
        require(error.what() == message, "wrong construction diagnostic");
        return;
    }
    throw std::runtime_error("invalid registry was accepted: " + message);
}

void test_registry() {
    const auto registry = SettingsRegistry::builtins();
    require(SettingsRegistry::schema_version == 2, "schema version");
    const auto& entries = registry.definitions();
    require(entries.size() == 7, "entry count");
    const std::vector<std::string> expected_keys = {
        "appearance.high_contrast",     "appearance.reduced_motion", "appearance.theme",
        "project.history_default_rows", "shortcuts.keymap",          "tables.history_layout",
        "tables.visible_rows"};
    for (std::size_t i = 0; i < expected_keys.size(); ++i) {
        require(entries[i].key == expected_keys[i], "stable key order");
    }
    require(entries[0].category == mapp::SettingCategory::appearance &&
                entries[1].category == mapp::SettingCategory::appearance &&
                entries[2].category == mapp::SettingCategory::appearance &&
                entries[3].category == mapp::SettingCategory::project_defaults &&
                entries[4].category == mapp::SettingCategory::shortcuts &&
                entries[5].category == mapp::SettingCategory::tables &&
                entries[6].category == mapp::SettingCategory::tables,
            "four categories");
    using mapp::SettingScopes;
    const std::vector<SettingScopes> scopes{
        SettingScopes::user, SettingScopes::user, SettingScopes::user, SettingScopes::project,
        SettingScopes::user, SettingScopes::both, SettingScopes::both};
    for (std::size_t i = 0; i < entries.size(); ++i)
        require(entries[i].scopes == scopes[i], "pinned scopes");
    require(entries[0].default_value == SettingValue{false}, "pinned contrast default");
    require(entries[1].default_value == SettingValue{false}, "pinned reduced motion default");
    require(entries[2].default_value == SettingValue{std::string("system")},
            "pinned theme default");
    require(std::get<mapp::TextChoices>(entries[2].rule).allowed ==
                std::vector<std::string>{"system", "light", "dark"},
            "pinned theme choices");
    require(entries[3].default_value == SettingValue{std::int64_t{1024}}, "pinned history default");
    require(entries[4].default_value == SettingValue{std::string("standard")},
            "pinned keymap default");
    require(std::get<mapp::TextChoices>(entries[4].rule).allowed ==
                std::vector<std::string>{"standard", "vim"},
            "pinned keymap choices");
    require(entries[6].default_value == SettingValue{std::int64_t{50}}, "pinned rows default");
    const auto defaults = mapp::default_history_layout();
    const auto encoded = mapp::encode_history_layout(defaults);
    require(entries[5].default_value == SettingValue{encoded}, "pinned layout default");
    require(mapp::parse_history_layout(encoded) == defaults, "layout round trip");
    auto layout = defaults;
    layout.columns[1].width = mapp::max_history_width;
    layout.columns[2].visible = false;
    layout.columns[1].pinned = true;
    layout.sort = {{mapp::HistoryColumn::route, false}, {mapp::HistoryColumn::start, true}};
    auto edited = mapp::encode_history_layout(layout);
    require(mapp::parse_history_layout(edited) == layout, "edited layout round trip");
    accepts(registry, "tables.history_layout", SettingScope::user, edited);
    accepts(registry, "tables.history_layout", SettingScope::project, edited);
    auto bad = [&](std::string text) {
        require(!mapp::parse_history_layout(text), "invalid layout parsed");
        rejects(registry, "tables.history_layout", SettingScope::user, text,
                SettingErrorCode::invalid_choice);
    };
    auto changed = [&](auto mutate) {
        auto copy = defaults;
        mutate(copy);
        bad(mapp::encode_history_layout(copy));
    };
    changed([](auto& x) { x.columns[0].visible = false; });
    changed([](auto& x) { x.columns[0].width = mapp::min_history_width - 1; });
    changed([](auto& x) { x.columns[1].width = mapp::max_history_width + 1; });
    changed([](auto& x) { x.columns[3].pinned = true; });
    changed([](auto& x) { x.columns[1].column = x.columns[0].column; });
    changed([](auto& x) { x.columns.pop_back(); });
    changed([](auto& x) {
        for (auto& c : x.columns)
            c.pinned = c.visible;
    });
    changed([](auto& x) {
        x.sort = {{mapp::HistoryColumn::route, false}, {mapp::HistoryColumn::route, true}};
    });
    bad("v2" + encoded.substr(2));
    bad(encoded + "route:foo");
    bad(encoded + "unknown:asc");
    bad(encoded + "route:asc,");
    bad(encoded + std::string(3000, 'x'));
    bad(encoded + std::string("\0", 1));
    for (const auto& entry : entries) {
        const auto mask = static_cast<std::uint8_t>(entry.scopes);
        if (mask & 1)
            accepts(registry, entry.key, SettingScope::user, entry.default_value);
        if (mask & 2)
            accepts(registry, entry.key, SettingScope::project, entry.default_value);
    }

    accepts(registry, "appearance.reduced_motion", SettingScope::user, true);
    accepts(registry, "appearance.high_contrast", SettingScope::user, true);
    accepts(registry, "appearance.theme", SettingScope::user, std::string("dark"));
    accepts(registry, "shortcuts.keymap", SettingScope::user, std::string("vim"));
    accepts(registry, "tables.visible_rows", SettingScope::user, std::int64_t{50});
    accepts(registry, "tables.visible_rows", SettingScope::project, std::int64_t{50});
    accepts(registry, "project.history_default_rows", SettingScope::project, std::int64_t{1000});
    accepts(registry, "project.history_default_rows", SettingScope::project, std::int64_t{1024});
    require(registry.find("project.default_history_rows") == nullptr,
            "legacy name is not a v2 registry key");
    rejects(registry, "project.default_history_rows", SettingScope::project, std::int64_t{1000},
            SettingErrorCode::unknown_key);

    rejects(registry, "appearance.reduced_motion", SettingScope::project, true,
            SettingErrorCode::invalid_scope);
    rejects(registry, "appearance.high_contrast", SettingScope::project, true,
            SettingErrorCode::invalid_scope);
    rejects(registry, "appearance.theme", SettingScope::project, std::string("dark"),
            SettingErrorCode::invalid_scope);
    rejects(registry, "shortcuts.keymap", SettingScope::project, std::string("vim"),
            SettingErrorCode::invalid_scope);
    rejects(registry, "project.history_default_rows", SettingScope::user, std::int64_t{1000},
            SettingErrorCode::invalid_scope);
    rejects(registry, "appearance.theme", static_cast<SettingScope>(0), std::string("dark"),
            SettingErrorCode::invalid_scope);
    rejects(registry, "missing.key", SettingScope::project, true, SettingErrorCode::unknown_key);
    require(registry.find("missing.key") == nullptr, "unknown lookup");

    rejects(registry, "appearance.high_contrast", SettingScope::user, std::int64_t{1},
            SettingErrorCode::type_mismatch);
    rejects(registry, "appearance.theme", SettingScope::user, false,
            SettingErrorCode::type_mismatch);
    rejects(registry, "tables.visible_rows", SettingScope::project, std::string("50"),
            SettingErrorCode::type_mismatch);
    rejects(registry, "appearance.theme", SettingScope::user, std::string("secret-example"),
            SettingErrorCode::invalid_choice);

    for (const auto scope : {SettingScope::user, SettingScope::project}) {
        accepts(registry, "tables.visible_rows", scope, std::int64_t{10});
        accepts(registry, "tables.visible_rows", scope, std::int64_t{500});
        rejects(registry, "tables.visible_rows", scope, std::int64_t{9},
                SettingErrorCode::out_of_range);
        rejects(registry, "tables.visible_rows", scope, std::int64_t{501},
                SettingErrorCode::out_of_range);
    }
    accepts(registry, "project.history_default_rows", SettingScope::project, std::int64_t{1});
    accepts(registry, "project.history_default_rows", SettingScope::project, std::int64_t{100000});
    rejects(registry, "project.history_default_rows", SettingScope::project, std::int64_t{0},
            SettingErrorCode::out_of_range);
    rejects(registry, "project.history_default_rows", SettingScope::project, std::int64_t{100001},
            SettingErrorCode::out_of_range);

    const auto* before = registry.find("tables.visible_rows");
    require(before && before->default_value == SettingValue(std::int64_t{50}), "saved default");
    rejects(registry, "tables.visible_rows", SettingScope::project, std::int64_t{501},
            SettingErrorCode::out_of_range);
    require(registry.find("tables.visible_rows") == before &&
                before->default_value == SettingValue(std::int64_t{50}) &&
                registry.definitions().size() == expected_keys.size(),
            "rejection changed registry state");

    auto reversed = entries;
    std::reverse(reversed.begin(), reversed.end());
    const SettingsRegistry sorted(std::move(reversed));
    for (std::size_t i = 0; i < expected_keys.size(); ++i) {
        require(sorted.definitions()[i].key == expected_keys[i],
                "construction order changed enumeration");
    }

    auto duplicate = entries;
    duplicate.push_back(entries[0]);
    construction_rejects(std::move(duplicate), "duplicate_key: appearance.high_contrast");
    auto wrong_type = entries[0];
    wrong_type.default_value = std::int64_t{1};
    construction_rejects({wrong_type}, "invalid_default_type: appearance.high_contrast");
    auto wrong_default = entries[6];
    wrong_default.default_value = std::int64_t{9};
    construction_rejects({wrong_default}, "invalid_default_rule: tables.visible_rows");
    auto malformed = entries[6];
    malformed.rule = mapp::IntegerRange{500, 10};
    construction_rejects({malformed}, "invalid_rule: tables.visible_rows");
    auto no_scope = entries[0];
    no_scope.scopes = static_cast<mapp::SettingScopes>(0);
    construction_rejects({no_scope}, "invalid_scopes: appearance.high_contrast");
}

} // namespace

int main() {
    try {
        test_registry();
    } catch (const std::exception& error) {
        std::cerr << "settings test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
