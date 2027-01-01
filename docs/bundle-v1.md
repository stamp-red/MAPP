# Portable evidence · Bundle v1 prototype

A recipient can check **one ordered sequence comparison** using only the two approved texts and the rules below. The [public delivery example](../fixtures/bundle-v1/DIFF-01.mappbundle) contains fictional data. Its [file grammar](../schemas/bundle-v1.abnf) and [independent C++20 reader](../reference/bundle.cpp) are public alongside it.

## Reproduce the delivery result

Run from the repository root with the [core tools](toolchain.md).

```sh
cmake --preset core-debug
cmake --build --preset core-debug --target mapp_bundle_reference
build/core-debug/mapp_bundle_reference fixtures/bundle-v1/DIFF-01.mappbundle
ctest --preset core-debug -R '^bundle_reference$' --no-tests=error
```

The reader also compiles alone with `c++ -std=c++20 reference/bundle.cpp -o bundle-reader`. It links only the standard library. Give the recipient that source file, this specification, the grammar and a copy of the example directory. No MAPP installation, project database or network connection is required.

The [left text](../fixtures/bundle-v1/DIFF-01.mappbundle/left.txt) has two copies of `standard` followed by `express`. The [right text](../fixtures/bundle-v1/DIFF-01.mappbundle/right.txt) has one copy of each. Both right lines match in order, and two is the largest possible count because the right side ends there. Either left copy of `standard` can participate. This supports one deletion without identifying which copy was removed.

The reader computes this output independently and checks every byte of [result.txt](../fixtures/bundle-v1/DIFF-01.mappbundle/result.txt).

```text
completion exact
conclusion different
left 3
right 2
retained 2
deletions 1
insertions 0
The ordered line values differ.
```

In a separate copy, omit `right.txt` and run the reader on that directory. Expect exit 3, empty stdout and `Incomplete bundle, missing right.txt` on stderr. A zero-byte file would instead supply a present, empty sequence. The [automated test](../tests/bundle-reference.cmake) exercises every missing member, including declared commentary, and checks changed inputs, a wrong stored count, unsupported rules, empty files, line endings, Unicode and limits.

## Directory schema

Bundle v1 uses a flat directory conventionally named `<label>.mappbundle`. The label has no meaning in the comparison. Use the exact names below, regular files only and no extra entries. All files hold valid UTF-8, at most 4,096 bytes per file including terminators. The [ABNF grammar](../schemas/bundle-v1.abnf) uses case-sensitive literals. The manifest and result require the listed order, single ASCII spaces, LF after every line and no BOM.

| Entry | Contract |
| --- | --- |
| [manifest.txt](../fixtures/bundle-v1/DIFF-01.mappbundle/manifest.txt) | Declare bundle version 1, the [Lines v1 profile](lines-v1.md), its exact [options](../libs/model/include/mapp/profile.hpp), both input roles, result and commentary choice. Reject an unknown version, profile or option set. |
| `left.txt`, `right.txt` | Complete approved text sequences, each with at most 256 lines. Address an occurrence by side and one-based ordinal. Keep its original zero-based UTF-8 byte range and terminator available from the source bytes. |
| `result.txt` | Expected completion, conclusion, counts and a fixed plain-text explanation. Counts are decimal integers from 0 to 256 without leading zeroes. Only an exact result is representable here. |
| [commentary.txt](../fixtures/bundle-v1/DIFF-01.mappbundle/commentary.txt) | Include this nonempty, separately reviewed text only with `commentary reviewed commentary.txt`. Otherwise use `commentary none` and omit the file. Treat it as inert data. It cannot change the comparison. |

Review both sequences and any commentary specifically for this recipient. Local retention approval alone grants no permission to share. Leave out paths, project IDs, original archives and unreviewed content. If either complete sequence cannot be shared, the comparison lacks the required evidence. Never substitute an empty file, nearby excerpt or a saved verdict.

## Recompute the result

1. Split each text at LF or CRLF, consuming the longest terminator. Emit the content of each terminated line, even when empty, then any nonempty suffix. Preserve lone CR, case, spacing, a leading BOM, Unicode composition and repeats. Compare line content by exact UTF-8 bytes.
2. Let `m` and `n` count left and right lines. Set `D(i,0) = D(0,j) = 0`. For matching lines at one-based positions `i,j`, set `D(i,j) = D(i−1,j−1) + 1`. Otherwise take the larger of `D(i−1,j)` and `D(i,j−1)`. The optimum `k = D(m,n)` counts the largest sequence of equal pairs increasing on both sides.
3. Emit `left m`, `right n`, `retained k`, `deletions m−k` and `insertions n−k` with the computed numbers. Use `agree` and the explanation ending in `agree.` only for `m = n = k`. Otherwise use `different` and `differ.`. Compare this complete serialization against the supplied result.

The reader's exit status describes reproduction. A matching result returns 0 even when the comparison concludes `different`. A conflicting result returns 1. Invalid input or an unsupported manifest returns 2, missing members or exceeded budgets return 3, and storage failures return 4. Only successful reproduction prints the computed answer.

This prototype checks a stable local directory. It does not unpack archives, verify authorship, authenticate commentary, or detect changes that leave the comparison unchanged. Deterministic production serialization, content digests and the full verifier have [separate roadmap tasks](../ROADMAP.md#portable-evidence-format).
