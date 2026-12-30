# Headless settings registry

The C++20 `mapp::SettingsRegistry` in [`mapp_model`](../libs/model/include/mapp/settings.hpp) has **schema version 1**. It describes proposed desktop preferences without storing or resolving them. `builtins()` creates the registry; `definitions()` enumerates immutable metadata in stable key order; `find(key)` looks up metadata; and `validate(key, scope, value)` returns either no error or a structured error code and key. Registry construction rejects duplicate keys, malformed rules and defaults that violate their own declared type or rule.

| Stable key | Category | Type and default | Allowed scope | Rule |
| --- | --- | --- | --- | --- |
| `appearance.high_contrast` | Appearance | Boolean `false` | User | Boolean |
| `appearance.theme` | Appearance | Text `system` | User | `system`, `light`, `dark` |
| `shortcuts.keymap` | Shortcuts | Text `standard` | User | `standard`, `vim` |
| `tables.visible_rows` | Table layouts | Integer `50` | User or project | 10 through 500, inclusive |
| `project.default_history_rows` | Project defaults | Integer `1000` | Project | 1 through 100000, inclusive |

The keys are API identifiers, independent of visible names. A definition's default and rule are **metadata**; a submitted `SettingValue` is checked against them and the requested `SettingScope`. Unknown keys, illegal scopes, wrong types, out-of-range integers and invalid choices have distinct deterministic codes. Diagnostics include a known registry key when applicable, but never echo a submitted value or unknown key. The registry has no Qt, filesystem or database dependency. Effective-value resolution, editing, import, persistence, migration and the GUI are separate work.

Run `ctest --preset core-debug -R '^settings$' --output-on-failure` after the [headless build](toolchain.md). The test covers all four categories, both scopes, inclusive bounds and adjacent invalid values, construction errors, stable enumeration and unchanged registry metadata after a rejected proposal.
