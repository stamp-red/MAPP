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
