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

## Privacy marker corpus

`privacy-markers.hpp` defines stable, fictional marker IDs and exact byte values for the `privacy_markers` CTest. The test generates two small HAR inputs inside its own temporary directory. Each input has a separately approved body value at ordinal 1, a withheld body at ordinal 2, an invalid row at ordinal 3 and an excluded row at ordinal 4. Omitted notes, comments, unsupported keys and source filenames have distinct markers. No source value grants approval.

| Marker IDs | Required source | Permitted derived location |
| --- | --- | --- |
| `source-a`, `source-b` | Respective HAR filename | None |
| `note-*`, `comment-*`, `unsupported-key-*`, `withheld-*`, `invalid-*`, `excluded-*` | Respective HAR contents | None |
| `approved-a` | A HAR contents | A's logical rows, SQLite file and any A sidecars only |
| `approved-b` | B HAR contents | B's logical rows, SQLite file and any B sidecars only |
| `contamination` | Deliberately contaminated report copy | None in genuine outputs |

These expected locations are fixed independently of importer output. The test checks both reopen orders and requires each approved body to survive. It scans every produced project artifact after closing SQLite, including any remaining sidecars. The same detector must accept the original report and reject its contaminated copy with exactly the `contamination` marker. The fixture supplies the report label.

Run `ctest --preset core-debug -R '^privacy_markers$' --no-tests=error --output-on-failure` after building. The current headless import path produces SQLite project files and `describe_import` diagnostics; its import and project libraries emit no stdout or stderr log. It produces no preview, export or recovery bundle, so this test makes no claim about those formats. Approved text is stored in clear text, and an exact marker search does not prove erasure of earlier bytes or detect transformed values.

### Desktop marker lifecycle

The [desktop test](../../apps/desktop/projects_test.cpp) and the headless test use the [same fictional inputs and approval decisions](privacy-input.hpp). The desktop checks apply the following additional rules to the complete marker strings.

| Stage | Expected observation |
| --- | --- |
| Interrupted write | A child process imports A and opens its workspace. It flushes an uncommitted replacement containing `contamination` and exits without closing SQLite. The parent verifies the replacement reached disk and the rollback journal contains only A’s approved marker. |
| Recovery and diagnostics | Reopening A recovers the approved text. The diagnostic preview and saved file agree, account for the excluded and invalid rows and contain no markers. |
| Desktop import and export | Commit the recovered text with a neutral second text under two marked input filenames. Only `approved-a` appears in the preview and recipient file. The preview bytes match the file and offline verification reproduces the result. |
| Backup and restore | A private backup of the text pair and its restored project contain only `approved-a`. The restored project has a new identity. |
| Project switch | An injected loader completes with withheld A text. Switch to B before its callback runs. Check for zero resets, preview changes or status messages during delivery. |
| Search and copy | Search each project for the shared marker prefix. The recovered A, restored A and B each return just their own approved row. Check the result preview and, on Qt offscreen, the reviewed copy and isolated clipboard. |
| Local deletion | Delete A. Its database and workspace disappear. Reopen B and repeat the search. Check all remaining project files for misplaced markers and verify the external inputs, diagnostics, bundle, backup and restored copy survive. |

The negative control adds B’s marker as commentary to A’s bundle. The comparison still reproduces. The same privacy check that accepts the real file must reject this mixed bundle.

After the [desktop build](../../docs/desktop.md), run

```sh
for scale in 1 2; do
  QT_QPA_PLATFORM=offscreen QT_SCALE_FACTOR=$scale \
    build/ui/apps/desktop/test_projects privacyLifecycle || exit 1
done
```

This checks one process interruption and one order of queued events. Transformed values, physical erasure, operating system clipboard history and other schedules remain untested. See also the [workspace isolation transcripts](../../docs/verification/map019-project-isolation.md).

## Everyday and Large

The example review selects every row and permits available text. All statuses are 200.

- **Everyday** repeats the previous entry byte for byte at each multiple of 100. There are 100 duplicate pairs, including the two pairs with repeated markers. Missing text occurs at multiples of 10 other than multiples of 100, giving 900 absent and 9,100 present values.
- **Large** contains metadata only. All 100,000 text fields are absent. An omitted comment pads each JSON entry to 1,046 bytes. The entire file is about 99.95 MiB.

When changing the corpus, version the generator and review the counts and positions before updating the expected digests.
