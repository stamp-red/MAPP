#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace mapp {

enum class SettingCategory { appearance, shortcuts, tables, project_defaults };
enum class SettingScope : std::uint8_t { user = 1, project = 2 };
enum class SettingScopes : std::uint8_t { user = 1, project = 2, both = 3 };
enum class SettingType { boolean, integer, text };

using SettingValue = std::variant<bool, std::int64_t, std::string>;

struct BooleanRule {};
struct IntegerRange {
    std::int64_t minimum;
    std::int64_t maximum;
};
struct TextChoices {
    std::vector<std::string> allowed;
};
struct HistoryLayoutRule {};
using SettingRule = std::variant<BooleanRule, IntegerRange, TextChoices, HistoryLayoutRule>;

struct SettingDefinition {
    std::string key;
    SettingCategory category;
    SettingType type;
    SettingValue default_value;
    SettingScopes scopes;
    SettingRule rule;
};

enum class SettingErrorCode {
    duplicate_key,
    invalid_key,
    invalid_scopes,
    invalid_rule,
    invalid_default_type,
    invalid_default_rule,
    unknown_key,
    invalid_scope,
    type_mismatch,
    out_of_range,
    invalid_choice,
};

std::string_view setting_error_name(SettingErrorCode code);

struct SettingError {
    SettingErrorCode code;
    std::string key;

    // Known keys are registry metadata. Unknown submitted keys and values are never included.
    std::string message() const;
};

class SettingsRegistry {
  public:
    static constexpr std::uint32_t schema_version = 1;

    explicit SettingsRegistry(std::vector<SettingDefinition> definitions);
    static SettingsRegistry builtins();

    // Definitions are sorted by stable key, independent of construction order.
    const std::vector<SettingDefinition>& definitions() const noexcept {
        return definitions_;
    }
    const SettingDefinition* find(std::string_view key) const noexcept;
    std::optional<SettingError> validate(std::string_view key, SettingScope scope,
                                         const SettingValue& value) const;

  private:
    std::vector<SettingDefinition> definitions_;
};

} // namespace mapp
