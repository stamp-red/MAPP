# Lines v1 examples

Use the [Lines v1 rules](../../docs/lines-v1.md) and the original bytes in this directory. The filenames in the table are relative to this page. The missing input is intentionally absent. Each pair is written as (left ordinal, right ordinal), counting from 1. The table lists every optimal alignment.

| Case | Left | Right | Retained | Optimal alignments | Result |
| --- | --- | --- | --- | --- | --- |
| DIFF-01 | `before.txt` | `after.txt` | 2 | [(1,1),(3,2)] or [(2,1),(3,2)] | Different, one deletion |
| EMPTY | `empty.txt` | `empty.txt` | 0 | [] | Agree |
| MISSING | `absent.txt` | `empty.txt` | Unknown | Unknown | Incomplete |
| DISJOINT | `standard.txt` | `express.txt` | 0 | [] | Different, one insertion and one deletion |
| CROSSING | `after.txt` | `reverse.txt` | 1 | [(1,2)] or [(2,1)] | Different, one insertion and one deletion |
| IDENTICAL | `before.txt` | `before.txt` | 3 | [(1,1),(2,2),(3,3)] | Agree |
| DUPLICATE | `duplicate.txt` | `express.txt` | 1 | [(1,1)] or [(2,1)] | Different, one deletion |

## The missing delivery option

| Before | After |
| --- | --- |
| 1 · standard | 1 · standard |
| 2 · standard | 2 · express |
| 3 · express | |

The right side has only two lines. Both can match, so the optimum is two. The last line can only match (3,2). That pair is required. Forbid it and only one line can match. Either left copy of `standard` can match the first right line, making (1,1) and (2,1) optional. All other pairs are excluded.

The default alignment keeps the first copy. The alternative keeps the second. Both retain the same ordered values. Neither establishes which occurrence someone deleted.

## Checking the other answers by hand

- Two zero-byte files supply two empty lists. Their only alignment contains zero pairs. A missing file supplies no list, so no optimum or agreement can be inferred.
- The single-line files have different values. The empty alignment is optimal even though deletion and insertion can happen in either order.
- In CROSSING, keeping both values would reverse their order. Each singleton is possible, and neither pair is required.
- In IDENTICAL, retaining all three positions requires the identity pairing in order. Even the two repeated values have forced matches here.
- In DUPLICATE, both left lines can match the only right line. They cannot both use it in one alignment. See the [fixture walkthrough](../../docs/guides/quickstart.md#add-a-tiny-example).

## Run the reference

After the [headless build](../../docs/toolchain.md), run `ctest --preset core-debug -R reference` to check the table. To inspect DIFF-01 from the repository root, run `build/core-debug/mapp_reference fixtures/lines-v1/before.txt fixtures/lines-v1/after.txt`.

```text
[(1,1),(3,2)]|[(2,1),(3,2)]
forced [(3,2)]
possible [(1,1),(2,1),(3,2)]
```

The first line lists every optimum in lexicographic order. Forced pairs form their intersection. Possible pairs form their union, including the forced ones. The remaining possible pairs are optional. Everything outside the union is excluded.

The standalone program tries every increasing list of equal pairs. Use synthetic, already valid UTF-8 files of at most six lines and 4096 bytes each. A missing file or exceeded limit produces an error without an alignment.
