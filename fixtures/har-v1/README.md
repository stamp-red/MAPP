# Synthetic history archives

After the [headless build](../../docs/toolchain.md), run `ctest --preset core-debug -R har_corpora -V`. It regenerates all three files in `build/core-debug/` and checks their sizes and SHA-256 digests against [the pinned outputs](../../tests/har-corpora.cmake). Allow 106 MiB of free space. For one file, run `build/core-debug/mapp_fixtures everyday build/core-debug/everyday.har`. The output path is overwritten.

[Generator v1](generate.cpp) writes UTF-8 with LF in binary mode. It uses no clock, network or platform random generator. Every ordinal starts at 1. The ID equals the ordinal except for Everyday duplicates. Elapsed milliseconds are `1 + ((37 × ID + seed) mod 997)`. Every row has the same invented start time. All addresses are inert.

| Name | Seed | Entries | Bytes | Ordinals with an omitted vendor note |
| --- | --- | --- | --- | --- |
| accounting | 17 | 100 | 47,792 | 1, 2, 11, 50, 100 |
| everyday | 41 | 10,000 | 4,786,045 | 1, 4999, 5000, 9999, 10000 |
| large | 73 | 100,000 | 104,800,089 | 1, 50000, 100000 |

Each marker is `OMIT_<name>_<ID>` in the entry's `_note`. The [review-v1 policy](../../docs/har-v1.md) drops the entire note, URL, timestamp and all other unapproved fields. The local fixture review for each exact v1 file assigns the route label `delivery-options` and permits GET. These rules apply only to the generated examples. Never infer approval from a file name or a marker.

## Accounting

The local review selects ordinals 11–100 and approves text on all selected rows except 30. The invalid statuses at 2, 4, 6 and 8 must be rejected before selection. This leaves 1, 3, 5, 7, 9 and 10 excluded. Of the 90 admitted entries, 89 retain their `choice-<ID>` text. The value `OMIT_BODY_30` at 30 is removed.

With unit charges and capacity 75, the first 15 admitted rows leave the queue. Ordinals 26–100 remain. Filtering for status 201 keeps exactly 81–100 visible and hides 55. Clearing that filter restores all 75.

## Everyday and Large

The example review selects every row and permits available text. All statuses are 200.

- **Everyday** repeats the previous entry byte for byte at each multiple of 100. There are 100 duplicate pairs, including the two pairs with repeated markers. Missing text occurs at multiples of 10 other than multiples of 100, giving 900 absent and 9,100 present values.
- **Large** contains metadata only. All 100,000 text fields are absent. An omitted comment pads each JSON entry to 1,046 bytes. The entire file is about 99.95 MiB.

When changing the corpus, version the generator and review the counts and positions before updating the expected digests.
