# Lines v1

The `lines-v1` profile asks whether two **present UTF-8 files have the same ordered line values**. It records how many occurrences can be retained when they differ.

## From bytes to lines

Split at LF or CRLF, consuming the longest terminator. Each terminator ends one line, including an empty one. Emit any remaining nonempty suffix as the last line. Never add a line just because the file ends in a terminator. A lone CR is content. Preserve spaces, case, a leading BOM and Unicode composition. Compare content byte for byte, excluding the terminator.

Identify an occurrence by the input side and its one-based ordinal. Keep its original zero-based byte range `[begin,end)` excluding the terminator and separately record LF, CRLF or none. These details explain source differences even when the profile considers the lines equal.

## Which occurrences match?

Pair equal values in strictly increasing order on **both** sides. A match retains one line at no cost. Inserting or deleting one occurrence costs one. A replacement consists of one deletion and one insertion, in either order. There is no separate replacement operation. An optimal alignment retains the largest number of pairs. For lengths `m` and `n` and optimum `k`, the minimum edit cost is `m + n − 2k`.

Display one optimum, choosing the lexicographically first list of (left, right) ordinal pairs by default. A different tie choice may change the displayed pairs. Across all optimal alignments, a pair is **forced** (required) if present in every one, **optional** if present in some, and **excluded** if present in none. Use these labels only after an exact result. They describe the model and cannot identify the original author or the actual history of an edit.

| Left and right bytes | Line values | All optimal pair lists | Conclusion |
| --- | --- | --- | --- |
| `""` and `""` | `[]` and `[]` | `[]` | Agree, zero lines |
| `""` and `"\n"` | `[]` and `[""]` | `[]` | Different, one insertion |
| `"a\na\n"` and `"a"` | `["a","a"]` and `["a"]` | `[(1,1)]` or `[(2,1)]` | Different, one deletion, either pairing is optional |
| `"a\r\n"` and `"a"` | `["a"]` and `["a"]` | `[(1,1)]` | Agree, forced pair, different terminators |
| `"a"` and `"b"` | `["a"]` and `["b"]` | `[]` | Different, one deletion and one insertion |
| Missing and `""` | Unavailable and `[]` | Unknown | Incomplete, no comparison possible |

The repeated line has **one** longest common value sequence and **two** positional alignments. The disjoint lines have **one** empty alignment and **two** shortest edit paths because the insertion or deletion can come first. Count these quantities separately.

## Outcomes

Report completion separately from the conclusion. Exact agreement requires `m = n = k` (exit 0). Any other exact result differs (1). Invalid UTF-8, invocation or profile is an input error (2). Missing required data, cancellation or exhausted budgets leave the comparison incomplete (3), with no inferred optimum. Preserve independently known differences if another required comparison is incomplete. Report internal or storage failure separately (4). See the [CLI contract](../ROADMAP.md#cli-contract).
