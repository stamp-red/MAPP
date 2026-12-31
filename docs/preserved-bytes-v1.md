# Preserved bytes v1

[`mapp::compare_bytes`](../libs/compare/include/mapp/bytes.hpp) compares approved octets at the same offsets. The profile name is `preserved-bytes-v1`. Its conclusion covers only the supplied sequences. It makes no claim about traffic on the wire.

For [saved bodies](har-v1.md#body-representation), keep the approved records alive for the call and use their original byte views.

```cpp
auto result = mapp::compare_bytes({left.original_bytes()}, {right.original_bytes()});
```

The caller must establish provenance. Never fill a missing view from displayed text, a placeholder or a decoded copy. The result owns only lengths, an outcome and ranges. No text decoding, normalization or resynchronization takes place.

## Reading the ranges

Offsets start at zero and the end is exclusive. Each `changed` span covers a maximal run of unequal paired bytes. An unmatched suffix forms its own `left_only` or `right_only` span. An exact result agrees only when the span list is empty.

| Left hex | Right hex | Result |
| --- | --- | --- |
| `00 41 FF` | `01 41 FF` | Changed [0,1) |
| `00 41 FF` | `00 41 FE` | Changed [2,3) |
| `00 41 FF` | `00 42` | Changed [1,2), left only [2,3) |
| Empty | `00 41` | Right only [0,2) |
| Empty | Empty | Agree, even with a zero budget |
| Exported text only | Empty | Incomplete, left unavailable from 0, unknown end |

A saved record provides either a complete preserved sequence or no byte view. An absent view has unknown length. One span names the unavailable side or both sides from zero with an unknown end. The other side retains its own length if known. This gives `Incomplete::missing_input` even when the printed texts match. Removed, truncated, unsupported and derived bodies cannot supply bytes.

## Work limit

The inclusive budget charges one unit per offset through the longer input, including a one-sided suffix. The default is 1,048,576. A comparison of two three-byte inputs needs three units even if the first bytes differ. A budget of two returns `Incomplete::byte_limit` before scanning or allocating differences. Missing evidence takes precedence. A stop request during the scan discards any partial findings. For either interruption the entire nonempty range is marked `unexamined`, meaning no verified coverage is returned. Use the outcome for the verdict.

Runtime is linear in the longer length at most. Result storage grows with the number of spans. Build `test_bytes` and run `ctest --preset core-debug -R '^bytes$'` to reproduce the [synthetic cases](../tests/bytes.cpp).
