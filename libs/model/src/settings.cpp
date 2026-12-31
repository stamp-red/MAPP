#include "mapp/settings.hpp"
#include "mapp/history_layout.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>

namespace mapp {
namespace {

bool type_matches(SettingType type, const SettingValue& value) {
    switch (type) {
    case SettingType::boolean:
        return std::holds_alternative<bool>(value);
    case SettingType::integer:
        return std::holds_alternative<std::int64_t>(value);
    case SettingType::text:
        return std::holds_alternative<std::string>(value);
    }
    return false;
}

bool rule_matches(SettingType type, const SettingRule& rule) {
    switch (type) {
    case SettingType::boolean:
        return std::holds_alternative<BooleanRule>(rule);
    case SettingType::integer:
        return std::holds_alternative<IntegerRange>(rule);
    case SettingType::text:
        return std::holds_alternative<TextChoices>(rule) ||
               std::holds_alternative<HistoryLayoutRule>(rule);
    }
    return false;
}

bool rule_well_formed(const SettingRule& rule) {
    if (const auto* range = std::get_if<IntegerRange>(&rule)) {
        return range->minimum <= range->maximum;
    }
    if (const auto* choices = std::get_if<TextChoices>(&rule)) {
        if (choices->allowed.empty())
            return false;
        std::set<std::string> seen;
        for (const auto& choice : choices->allowed) {
            if (choice.empty() || !seen.insert(choice).second)
                return false;
        }
    }
    return true;
}

bool rule_accepts(const SettingRule& rule, const SettingValue& value) {
    if (std::holds_alternative<HistoryLayoutRule>(rule))
        return parse_history_layout(std::get<std::string>(value)).has_value();
    if (const auto* range = std::get_if<IntegerRange>(&rule)) {
        const auto number = std::get<std::int64_t>(value);
        return range->minimum <= number && number <= range->maximum;
    }
    if (const auto* choices = std::get_if<TextChoices>(&rule)) {
        const auto& text = std::get<std::string>(value);
        return std::find(choices->allowed.begin(), choices->allowed.end(), text) !=
               choices->allowed.end();
    }
    return true;
}

bool scope_allowed(SettingScopes scopes, SettingScope requested) {
    const auto mask = static_cast<std::uint8_t>(scopes);
    const auto bit = static_cast<std::uint8_t>(requested);
    return (bit == 1 || bit == 2) && (mask & bit) != 0;
}

[[noreturn]] void reject(SettingErrorCode code, const std::string& key) {
    throw std::invalid_argument(SettingError{code, key}.message());
}

} // namespace

std::string_view setting_error_name(SettingErrorCode code) {
    switch (code) {
    case SettingErrorCode::duplicate_key:
        return "duplicate_key";
    case SettingErrorCode::invalid_key:
        return "invalid_key";
    case SettingErrorCode::invalid_scopes:
        return "invalid_scopes";
    case SettingErrorCode::invalid_rule:
        return "invalid_rule";
    case SettingErrorCode::invalid_default_type:
        return "invalid_default_type";
    case SettingErrorCode::invalid_default_rule:
        return "invalid_default_rule";
    case SettingErrorCode::unknown_key:
        return "unknown_key";
    case SettingErrorCode::invalid_scope:
        return "invalid_scope";
    case SettingErrorCode::type_mismatch:
        return "type_mismatch";
    case SettingErrorCode::out_of_range:
        return "out_of_range";
    case SettingErrorCode::invalid_choice:
        return "invalid_choice";
    }
    return "invalid_error_code";
}

std::string SettingError::message() const {
    if (key.empty())
        return std::string(setting_error_name(code));
    return std::string(setting_error_name(code)) + ": " + key;
}

SettingsRegistry::SettingsRegistry(std::vector<SettingDefinition> definitions) {
    std::set<std::string> seen;
    for (auto& definition : definitions) {
        const auto& key = definition.key;
        if (key.empty())
            reject(SettingErrorCode::invalid_key, key);
        if (!seen.insert(key).second)
            reject(SettingErrorCode::duplicate_key, key);
        const auto mask = static_cast<std::uint8_t>(definition.scopes);
        if (mask == 0 || (mask & ~std::uint8_t{3}) != 0) {
            reject(SettingErrorCode::invalid_scopes, key);
        }
        if (!rule_matches(definition.type, definition.rule) || !rule_well_formed(definition.rule)) {
            reject(SettingErrorCode::invalid_rule, key);
        }
        if (!type_matches(definition.type, definition.default_value)) {
            reject(SettingErrorCode::invalid_default_type, key);
        }
        if (!rule_accepts(definition.rule, definition.default_value)) {
            reject(SettingErrorCode::invalid_default_rule, key);
        }
        definitions_.push_back(std::move(definition));
    }
    std::sort(definitions_.begin(), definitions_.end(),
              [](const auto& a, const auto& b) { return a.key < b.key; });
}

SettingsRegistry SettingsRegistry::builtins() {
    return SettingsRegistry({
        {"appearance.high_contrast", SettingCategory::appearance, SettingType::boolean, false,
         SettingScopes::user, BooleanRule{}},
        {"appearance.reduced_motion", SettingCategory::appearance, SettingType::boolean, false,
         SettingScopes::user, BooleanRule{}},
        {"appearance.theme", SettingCategory::appearance, SettingType::text, std::string("system"),
         SettingScopes::user, TextChoices{{"system", "light", "dark"}}},
        {"shortcuts.keymap", SettingCategory::shortcuts, SettingType::text, std::string("standard"),
         SettingScopes::user, TextChoices{{"standard", "vim"}}},
        {"tables.history_layout", SettingCategory::tables, SettingType::text,
         encode_history_layout(default_history_layout()), SettingScopes::both, HistoryLayoutRule{}},
        {"tables.visible_rows", SettingCategory::tables, SettingType::integer, std::int64_t{50},
         SettingScopes::both, IntegerRange{10, 500}},
        {"project.history_default_rows", SettingCategory::project_defaults, SettingType::integer,
         std::int64_t{1024}, SettingScopes::project, IntegerRange{1, 100000}},
    });
}

const SettingDefinition* SettingsRegistry::find(std::string_view key) const noexcept {
    const auto it = std::lower_bound(
        definitions_.begin(), definitions_.end(), key,
        [](const auto& entry, std::string_view sought) { return entry.key < sought; });
    if (it == definitions_.end() || it->key != key)
        return nullptr;
    return &*it;
}

std::optional<SettingError> SettingsRegistry::validate(std::string_view key, SettingScope scope,
                                                       const SettingValue& value) const {
    const auto* definition = find(key);
    if (!definition)
        return SettingError{SettingErrorCode::unknown_key, {}};
    if (!scope_allowed(definition->scopes, scope)) {
        return SettingError{SettingErrorCode::invalid_scope, definition->key};
    }
    if (!type_matches(definition->type, value)) {
        return SettingError{SettingErrorCode::type_mismatch, definition->key};
    }
    if (!rule_accepts(definition->rule, value)) {
        return SettingError{definition->type == SettingType::integer
                                ? SettingErrorCode::out_of_range
                                : SettingErrorCode::invalid_choice,
                            definition->key};
    }
    return std::nullopt;
}

} // namespace mapp
