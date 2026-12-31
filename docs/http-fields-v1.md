# HTTP fields v1

[`mapp::compare_fields`](../libs/compare/include/mapp/http_fields.hpp) compares the selected fields of two approved saved records in memory. The profile is `http-fields-v1`.

```cpp
auto result = mapp::compare_fields({left.request_fields, left.response_fields},
                                   {right.request_fields, right.response_fields});
```

Keep both records alive throughout the call. [Selection at import](har-v1.md#selected-saved-fields) still requires approval of the exact name spelling and one-based position in each source. Changing only case in the file requires a corresponding review for that file. Comparison never expands a selection.

## Matching rules

1. Compare requests with requests and responses with responses. Within each section, match names by mapping ASCII A–Z to a–z. Order between different names has no effect.
2. For each name, pair the first selected occurrence with the first, the second with the second and so on. Retain duplicates. A missing or removed item still occupies its place. Absolute array positions may differ between records.
3. Compare present values as exact saved strings. Keep case, spacing, commas and empty strings. Never split, combine or reorder values.
4. Every selected occurrence on either side is required. A missing or removed value or an unmatched occurrence yields incomplete, including two removals. Two empty selections also yield incomplete. Incomplete takes precedence over differences elsewhere.

The result lists request groups first, then response groups. Each section uses ascending folded names and then one-based occurrence numbers. Rows retain the folded name, the verdict and each original one-based position and state. An absent counterpart has no position. No values are copied into the result. `summary.differences` lists the zero-based indices of known different rows, even when `summary.overall` is incomplete. An empty name or positions that fail to increase from one or above within a section produce an invalid request with no rows.

## Example

Select `X-Option` values `first` and `second` at request positions 1 and 3. Leave position 2 unselected.

| Approved right side | Overall outcome | Evidence |
| --- | --- | --- |
| `x-option: first` then `x-Option: second` | Agree | Both occurrences agree. |
| `second` then `first` | Different | Both paired values differ. |
| `second` then a removal at position 3 | Incomplete | The first pair differs. The second pair records the right removal at 3. |
| Only `first` selected | Incomplete | The second pair keeps left position 3 and has no right position. |

Build `test_http_fields` and `test_saved_fields`. Run `ctest --preset core-debug -R '^(http_fields|saved_fields)$'` to exercise the [comparison](../tests/http-fields.cpp) and existing saved-field checks.
