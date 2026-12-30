# Ordered retention

Run `ctest --preset core-debug -R retention_reference` after the [headless build](toolchain.md). The [standalone C++ queue](../reference/retention.cpp) writes `build/core-debug/retention.txt` using synthetic IDs only. It has no production library dependencies.

For every arrival, append the new record and evict whole records from the oldest end until the charge fits. Apply a tag filter only to those survivors. With positive charges, the survivors must be the longest suffix that fits. The executable checks this independently by walking each prefix backwards from the newest record. It compares all ordinals in order and counts visible records again.

## History modes

Use [`mapp::History`](../libs/history/include/mapp/history.hpp) with records approved by the [import policy](har-v1.md). Default construction keeps every accepted record. Passing a budget enables oldest-first eviction. Each arrival costs one unit unless given a different fixed charge. The unit is a policy choice, independent of process memory. A zero charge or an arrival exceeding the entire budget is rejected without disturbing existing records.

`view(predicate)` lists the matching source ordinals in arrival order. Calling `view()` restores all retained rows. Rejected and evicted records stay out of both views. Submit chunks in order to the same history. Independent chunk reduction stays disabled because discarded records can affect earlier evictions.

Run `ctest --preset core-debug -R '^history$' -V` to replay every reference prefix at every split, including empty chunks. The 5,664 generated streams give 15 split positions each across their prefixes, and RET-01 adds 10, for **84,970 checks**.

## Accounting for a frozen history

Use `freeze_bounded(snapshot, capacity)` for a limit measured in rows. Every row costs one unit. A zero capacity rejects all arrivals as oversize. The frozen result carries the original exclusions, a count of evictions and only surviving rows and index entries. It can be saved as a new project revision. Earlier revisions remain unchanged.

`account(snapshot, predicate)` reports one view. The total equals invalid, oversize, excluded and admitted combined. Admitted equals evicted plus retained. Retained equals hidden plus visible. Filters are transient. Reapply the same predicate after reopening to reproduce a view, or omit it to clear the filter.

Run `ctest --preset core-debug -R '^accounting$' -V` for the [100-entry example](../fixtures/har-v1/README.md#accounting). With a capacity of 75 and status 201 selected, the view reads

```text
total 100 | invalid 4 | oversize 0 | excluded 6 | admitted 90 | evicted 15 | retained 75 | hidden 55 | visible 20
```

## Query limits of compact summaries

A compact history summary needs an explicit contract: the allowed histories, retained fields, retention policy, queries and future operations it supports, and any auxiliary data available to a reader. For a fixed set of allowed histories, let `S(h)` be the stored summary and `Q(h)` an exact query answer. `Q` can be answered from `S` alone exactly when

```text
for every allowed u, v: S(u) = S(v) implies Q(u) = Q(v).
```

If a decoder exists, equal summaries give it the same input and therefore the same answer. Conversely, for each attainable summary choose any history with that summary and define its decoded answer to be `Q` of that history. The implication makes the choice immaterial. This criterion concerns **exact** answers; it does not require that every history have a distinct summary. For a fixed continuation `F`, an update that must produce the new summary is supported only when `S(u) = S(v)` also implies `S(F(u)) = S(F(v))`. Apply the same test to any query promised after the update.

Here is a small contract and three checks. Each record is `(label, tag)`, where the fictional permitted label is one of `x`, `y`, `z`, `w` and the tag is binary. All shown rows are permitted. Every row has unit charge; capacity is two rows, with oldest-first eviction. The only retained data is `S = (retained record count, retained tagged count)`: no row sequence, label counts, earlier revisions or other auxiliary data. Both initial rows survive.

| Check | Left ordered history | Right ordered history | Same initial `S`; distinct answer |
| --- | --- | --- | --- |
| Add the predicate `label = x` and count matches | `(x,1), (y,0)` | `(z,1), (y,0)` | `(2,1)`; `1` versus `0` |
| Count ordered self-join pairs `i < j` with tag `1` at `i` and tag `0` at `j` | `(x,1), (y,0)` | `(y,0), (x,1)` | `(2,1)`; `1` versus `0` |
| Append `(w,0)`, then retain the newest two rows | `(x,1), (y,0)` | `(y,0), (x,1)` | `(2,1)` initially; survivors are `(y,0), (w,0)` with `S = (2,0)` versus `(x,1), (w,0)` with `S = (2,1)` |

The second row is an ordered relational self-join **within** one history, not a join of independently summarized stream segments. Each pair of histories is a collision under this `S`, so no decoder for the stated query or append-and-evict operation exists from these counts alone. The examples say nothing about a richer summary that retains the needed information.

The summary still answers its declared counts for the **currently retained** rows. If a product promises arbitrary later predicates over retained permitted rows, keep those rows or an equivalent lossless representation; counts alone do not support that promise. Evicted history is unavailable to such a retained-row filter, and answering arbitrary queries over that earlier history requires retaining its original permitted rows or an equivalent lossless representation separately. No summary can reconstruct a discarded or forbidden field merely because a later query asks for it.

## Reading the reference file

Each line has seven space-separated integers followed by the surviving one-based ordinals, oldest first. The fields give the stream number, budget, prefix length, incoming charge, incoming tag (0 or 1), visible count and survivor count. Prefix zero starts a new stream. Its charge and tag are placeholders.

Stream 0 is [RET-01](../ROADMAP.md#six-stamp-contracts). With budget 3, A costs 1, B costs 3 and C costs 1. Only A and C are tagged.

| Prefix | Ordered survivors | Visible | Reason |
| --- | --- | --- | --- |
| 0 | None | 0 | No arrivals |
| 1 | A | 1 | A fits |
| 2 | B | 0 | B consumes the whole budget, evicting A |
| 3 | C | 1 | Adding C evicts B |

For each budget from 1 to 4 the generator visits every four-arrival stream with charges from 1 through the budget and both possible tags. Each digit in base twice the budget identifies a charge and tag, least significant digit first. The 16 + 256 + 1,296 + 4,096 streams contribute five prefixes each. Together with RET-01 this gives **28,324 rows**. The CTest check pins the four hand calculations and the whole file digest. The history test replays the file without linking the reference.
