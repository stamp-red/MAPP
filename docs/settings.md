# Headless settings registry

The C++20 `mapp::SettingsRegistry` in [`mapp_model`](../libs/model/include/mapp/settings.hpp) has **schema version 2**. It describes proposed desktop preferences without storing or resolving them. `builtins()` creates the registry; `definitions()` enumerates immutable metadata in stable key order; `find(key)` looks up metadata; and `validate(key, scope, value)` returns either no error or a structured error code and key. Registry construction rejects duplicate keys, malformed rules and defaults that violate their own declared type or rule.

| Stable key | Category | Type and default | Allowed scope | Rule |
| --- | --- | --- | --- | --- |
| `appearance.high_contrast` | Appearance | Boolean `false` | User | Boolean |
| `appearance.reduced_motion` | Appearance | Boolean `false` | User | Boolean, local only |
| `appearance.theme` | Appearance | Text `system` | User | `system`, `light`, `dark` |
| `shortcuts.keymap` | Shortcuts | Text `standard` | User | `standard`, `vim` |
| `tables.history_layout` | Table layouts | Text, versioned canonical layout | User or project | Known column IDs, bounded widths, visibility/pin flags and distinct ordered sort keys |
| `tables.visible_rows` | Table layouts | Integer `50` | User or project | 10 through 500, inclusive |
| `project.history_default_rows` | Project defaults | Integer `1024` | Project | 1 through 100000, inclusive |

The history layout value is a bounded ASCII v1 preference with stable column IDs, widths (24–1200 pixels), visibility, pins and ordered ascending/descending sort keys. It contains neither Qt state blobs nor any project identity, path or source material. The source number remains visible and at least one visible column stays unpinned. Pinned columns occupy the left group; order is retained within each group. Version 1 stores without the additive layout key retain the built-in layout after migration.

The first local schema revision renames the project-only `project.default_history_rows` (v1) to `project.history_default_rows` (v2) and changes the inherited default from 1000 to 1024 (four History fetch batches of 256). Bounds and scope are unchanged. It remains registry metadata, not a new runtime retention feature. Explicit values, including an explicit 1000, survive. The registry only accepts the new canonical identifier; [local migration and portable v1 translation](desktop.md#settings-schema-migration) are explicit at the desktop boundary.

The keys are API identifiers, independent of visible names. A definition's default and rule are **metadata**; a submitted `SettingValue` is checked against them and the requested `SettingScope`. Unknown keys, illegal scopes, wrong types, out-of-range integers and invalid choices have distinct deterministic codes. Diagnostics include a known registry key when applicable, but never echo a submitted value or unknown key. The registry has no Qt, filesystem or database dependency. Effective-value resolution, editing, import, persistence, migration and the GUI are separate work.

Run `ctest --preset core-debug -R '^settings$' --output-on-failure` after the [headless build](toolchain.md). The test covers all four categories, both scopes, inclusive bounds and adjacent invalid values, construction errors, stable enumeration and unchanged registry metadata after a rejected proposal.
