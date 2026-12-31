# Lines v1

The `lines-v1` profile asks whether two **present UTF-8 files have the same ordered line values**. It records how many occurrences can be retained when they differ.

## Compare files

After the [headless build](toolchain.md), run these commands from the repository root.

```sh
build/core-debug/mapp compare fixtures/lines-v1/before.txt fixtures/lines-v1/after.txt --explain
build/core-debug/mapp compare fixtures/lines-v1/before.txt fixtures/lines-v1/after.txt --format json
```

Both commands return 1 because the files differ. The first shows [both possible alignments](#explaining-a-match). The second prints the [version 1 result](#reading-a-version-1-result). **JSON includes the full text of every available line.** Check the inputs before sharing it. Plain text omits file contents and paths.

Use `mapp compare LEFT RIGHT [--profile lines-v1] [--format text|json] [--explain]`. The defaults are Lines v1 and text. Use `--explain` only with text. Prefix paths starting with two hyphens with `./`.

Agreement (0), difference (1), missing input or a comparison cell limit (3) produce a result on stdout. Missing input and exhausted work have an unknown conclusion and a null retained count. When a result cannot be built, invalid arguments or UTF-8 (2), a file exceeding byte or line limits (3), and storage or internal errors (4) produce a diagnostic on stderr. In JSON mode this separate object has `version` 1, `exit` and `error`, plus `side` and a zero-based byte `offset` when available. Discard partial output on a write failure.

## From bytes to lines

Split at LF or CRLF, consuming the longest terminator. Each terminator ends one line, including an empty one. Emit any remaining nonempty suffix as the last line. Never add a line just because the file ends in a terminator. A lone CR is content. Preserve spaces, case, a leading BOM and Unicode composition. Compare content byte for byte, excluding the terminator.

Identify an occurrence by the input side and its one-based ordinal. Keep its original zero-based byte range `[begin,end)` excluding the terminator and separately record LF, CRLF or none. These details explain source differences even when the profile considers the lines equal.

The [CLI reader](../apps/cli/input.hpp) opens regular files in binary mode. An absent path gives a missing source. Failure to open or read an existing file is a storage error. The [parser](../libs/compare/src/input.cpp) checks the byte and line limits before creating occurrences. It rejects malformed or truncated UTF-8, including overlong encodings, surrogates and values beyond U+10FFFF. It reports the starting byte of the invalid sequence and returns no partial source. Embedded NUL is valid content. Run `ctest --preset core-debug -R input` after building to exercise the byte fixtures.

## Reading a version 1 result

The [JSON schema](../schemas/lines-result-v1.schema.json) and [C++ model](../libs/model/include/mapp/result.hpp) describe one permitted file pair. The [DIFF-01 example](../fixtures/lines-v1/result-v1.json) contains invented source text. Only include content approved for the recipient.

1. Require `version` 1 and `profile` `lines-v1`. Reject other versions before interpreting the fields. The schema version and profile can evolve separately.
2. Read `left` and `right` independently. Missing input is `null`. A zero-byte file is `[]`. A file containing just LF has one occurrence with empty text, range `[0,0)` and ending `lf`.
3. Use the containing side and the one-based `ordinal` as the ID within this result. Require consecutive ordinals starting at 1. Encode decoded `text` as UTF-8. Starting at byte 0, check that `begin` is the current position and that `end` follows exactly the content bytes. Append LF for `lf`, CRLF for `crlf` or nothing for `none`. Advance past the terminator before checking the next range.
4. Require the longest terminator. Text cannot include LF or end in CR immediately before an `lf` ending. Only a nonempty last occurrence can use `none`. Reject inconsistent layouts. If original input is available, check the reconstructed bytes against it.
5. For `exact` completion both sides must be present. The `retained` count is the optimum defined below and cannot exceed either length. Use `agree` only when both lengths equal the optimum, otherwise use `different`. For `incomplete`, use `unknown` and a null count. This single-pair schema makes no claim about other comparisons.

Schema validation checks the field shapes. The reader still needs to check source consistency and comparison evidence. `mapp::parse_lines` validates UTF-8 and uses `mapp::locate_lines` to create owned occurrences. `mapp::restore_lines` checks the layout while reassembling the bytes.

The [CLI coordinate helper](../apps/cli/coordinates.hpp) counts Unicode scalar values from column 1, with an exclusive end. The two scalars `e` and U+0301 occupy three UTF-8 bytes and span columns `[1,3)` even if rendered as one glyph. Terminal cell widths depend on the renderer.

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

### Changing comparison profiles

A required pair is specific to the two inputs, their tokenization and the equality rule. Consider A = [`a`] and B = [`a`, `A`]. Lines v1 requires A1→B1. If a test treats `a` and `A` as equal, A1→B1 and A1→B2 both become optional. The retained length is one throughout. Reapplying Lines v1 restores the original required pair. The alternate equality rule is only a test control.

The desktop discards line links, row selection and explanations when switching views. Returning to Ordered lines reparses the assigned text and rebuilds all ranks. For the same assignment, the preferred pairing can be shown again if an alternative still exists. A superseded calculation cannot publish, even after a round trip to the same tab. Run the native `explain` test and the desktop `test_desktop recompute profiles` cases to check the transitions.

## Checking the exact engine

The [engine](../libs/compare/src/alignment.cpp) computes longest common subsequence lengths for suffixes, then scans the prefixes one row at a time. For an equal pair, let `p` and `s` be the optimum lengths strictly before and after the pair. It can occur exactly when `p + 1 + s` equals the overall optimum. Every optimum using it must place it at position `p + 1`. A position with only one possible pair therefore identifies a forced pair.

To display an optimum, choose the first compatible pair at each position. Each such pair has a suffix that finishes the alignment. Taking the last compatible pair instead gives the lexicographically last optimum. Both use the same classification.

After the [headless build](toolchain.md), run `ctest --preset core-debug -R alignment -V`. CTest runs the independent reference to write `binary.txt` in the build directory, then runs the engine test. The 127 sequences over 0 and 1 of lengths zero through six give 16,129 ordered pairs. The test expands the possible pairs in increasing order and compares every optimum, their union, their intersection and both tie choices with the file. Only the test expands complete paths.

## Explaining a match

After building, run `ctest --preset core-debug -R explain -V` for [DIFF-01](../fixtures/lines-v1/README.md). Each pair lists the left and right line numbers.

```text
Chosen (1,1) (3,2)
Required (3,2)
Optional (1,1) (2,1)
Alternative (2,1) (3,2)
Forbidding any one required pair reduces the optimum from 2 to 1.
```

The two choices preserve different copies of `standard`. Both retain `express`. Every optimum includes (3,2), so forbidding it costs at least one match. Removing that pair alone leaves a valid alignment of length one, proving the new optimum.

For any pair, `ExactAlignment::explain` supplies the best alignment without it and an optimum containing it when possible. For an optional pair both have the same length. The engine can construct these examples even if the pair appears in neither displayed choice.

## Limits and cancellation

`compare_lines` takes two in-memory sources, optional `ComparisonLimits` and a C++20 stop token. The defaults allow 16 MiB and 100,000 lines per input and 1,048,576 cells per comparison. Bytes include terminators. For line counts `m` and `n`, the cell charge is `(m + 1) × (n + 1)`, including empty boundaries. The two passes each visit at most that many cells. These are inclusive work limits. Elapsed time and total process memory also depend on line lengths and the number of possible pairs.

The engine checks sizes before allocating the table. It checks for cancellation before work, during both passes and before returning an optimum. Missing input, an exceeded limit or cancellation yields only an `Incomplete` reason, with no count, classification or preview. Run `ctest --preset core-debug -R limits` to check the boundaries and cancellation after an earlier success.

## Outcomes

Report completion separately from the conclusion. Exact agreement requires `m = n = k` (exit 0). Any other exact result differs (1). Invalid UTF-8, invocation or profile is an input error (2). Missing required data, cancellation or exhausted budgets leave the comparison incomplete (3), with no inferred optimum. Preserve independently known differences if another required comparison is incomplete. Report internal or storage failure separately (4). See the [CLI contract](../ROADMAP.md#cli-contract).

The [shared model](../libs/model/include/mapp/outcome.hpp) maps each outcome to a completion state, conclusion, exit code and explanation. A bounds calculation can finish exactly while leaving its criterion indeterminate (exit 3). That case is outside the single-pair Lines v1 schema.

For several required observations, `summarize` preserves the zero-based indices of all known differences. It gives precedence to execution failures, invalid requests or inputs, incomplete work, indeterminate conclusions, differences and finally agreement, in that order. The first reason wins within a category. An empty list means missing evidence. For example, a difference, a missing input and a second difference produce exit 3 with differences at indices 0 and 2. Run `ctest --preset core-debug -R outcome` to check the mappings.
