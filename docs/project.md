# Project storage

Open one trusted local SQLite file per project with `mapp::Project`. The library initializes an empty database with application ID MAPP and schema version 9 inside a transaction. Unknown versions are refused. The random 128-bit project ID lives in the database, so moving a file preserves its identity. A copy is a copy of the same project. Use a new file to start an independent project.

- Version 2 adds the eviction count with a default of zero.
- Version 3 adds ordered per-side fields. Older revisions have empty field selections.
- Version 4 adds a derived-display flag and an optional blob of approved original bytes. Existing text remains exported text without original bytes.
- Version 5 stores [approved timing](har-v1.md#approved-timing) by revision and source ordinal. Older revisions have no timing details. Loading verifies that the original timestamp and the UTC instant agree.
- Version 6 adds a separate bounded live proxy journal and frozen live revisions. Upgrading from version 5 preserves saved fields, approved body provenance and timing. A claimed-current database missing live tables or its single nonnegative metadata row is rejected on reopen.
- Version 7 stores each [approved case ID](har-v1.md#approved-case-ids) and its source field under the original revision and ordinal. The revision supplies the policy version. Existing observations gain no IDs during migration.
- Version 8 adds [offline event transcripts](events-v1.md) with their own revisions and source ordinals. Existing projects start with no event transcripts. Importing events leaves the latest HAR and live revisions unchanged.
- Version 9 adds a separate [project notebook](desktop.md#project-notebook). Existing projects start with no notes. Opening an older project upgrades it in place. Earlier builds that support only versions through 8 will refuse the upgraded file.

`save_note` appends a numbered comparison snapshot in a transaction. Both source ordinals must refer to admitted, present texts in the same committed project revision. The row stores the displayed order, versioned profile, original comparison direction, alignment choice and selected line ordinals (zero on a gap). Other profiles refer to the pair of records. The desktop replays the comparison against those frozen inputs and checks the selection before displaying it. The storage layer validates the references and field shapes and does not run the comparison engine.

`notes()` returns this project's results newest first. Each result has its own number. Saving it does not advance `latest()` or duplicate source text. The snapshot name, author label, comma-separated tags and note are stored as clear text with limits of 160, 128, 512 and 8192 UTF-8 bytes respectively. The author label is supplied by the user. Protect the whole database, including this commentary.

Pass an approved, frozen `har::Snapshot` to `save`. Supply a policy identifier without private details. The writer stores the policy, approved fields and skipped ordinals with reason codes in one transaction. Each successful save returns a fresh project-qualified revision, including when a policy changes. Cancellation before commit returns no revision. Failures throw `ProjectError` without paths or source text. Both leave the last committed revision intact.

Use `latest()` to find the newest revision and `load(revision)` to read a detached copy. Loading rebuilds the route index from saved rows in source order. The API has no update or delete operation for saved observations. Freeze any bounded history before saving. Keep each connection on one thread at a time.

The database and SQLite journal rely on host file permissions. They contain approved content in clear text. This format is for local projects. It provides neither a private export mechanism nor protection from external edits.

The live proxy journal uses `begin_live`, `update_live` and `live_journal` to keep paired exchanges with durable IDs. `save_live` freezes a bounded snapshot, and `load_live` reopens it offline. Live rows and saved HAR observations use separate tables; live body bytes are omitted by the capture policy. The local product demonstration and its authorization, trust and privacy setup are described in [proxy-product-demo.md](proxy-product-demo.md).

Use ordinary filenames. The special name `:memory:` and SQLite `file:` URIs are refused because they can select temporary storage.

Run `ctest --preset core-debug -R '^project$' -V` to exercise rollback after a conflicting ordinal, cancellation, policy changes, embedded NULs, index reconstruction and project separation.

## Revision backup format

`Project::backup(revision)` reads a detached observation snapshot and only the notebook results for that revision. `restore_backup` writes both in one transaction on a freshly initialized project. It preserves sparse ordinals, approved fields and bytes, timing, case IDs, skip reasons, the eviction count, note selections, bookmarks and opaque profile IDs. Existing projects refuse restoration. The new project supplies its own identity.

The [desktop backup](desktop.md#revision-backups) starts with the ASCII line `MAPP revision backup v1` and a single LF. It holds a fresh schema 9 SQLite projection followed by a 32-byte SHA-256 digest of the database. Validation checks the header, payload size and digest, opens the staged database read-only, checks the pages and foreign keys, and reads the single saved revision and notes through the project model. Restoration rebuilds those values in a new database. The checksum detects damage. It provides no authentication or encryption. Only use backups from trusted local projects.

Run `ctest --preset core-debug -R '^project$' --output-on-failure` for profile preservation, isolation, read-only operation and rejection of an unexpected second revision.

## Project text index

Call `project.find_text("delivery")` for one hit per matching saved HAR observation or notebook result. Matching is case-sensitive and compares exact UTF-8 bytes within each field. An empty query returns no hits. Repeated rows keep their original one-based ordinals, including gaps. Each saved edit of a note keeps its own result number. Hits are ordered by project revision, then notes by result number followed by observations in source order.

The index includes approved methods, route labels, available body text, selected field names, present field values and case IDs. It also covers notebook names, author labels, tags and commentary. Skipped rows, withheld values, raw byte evidence, import metadata, offline event transcripts and live data stay outside the index.

Each open `Project` builds its own index in memory on the first nonempty lookup. Later lookups load only newer committed observation revisions and notebook results. The index tracks adjacent byte pairs to narrow the candidates and verifies each literal against the saved text. Single-byte queries scan the cached fields. Memory use grows with the indexed text and the number of distinct byte pairs per row or result. Call `project.rebuild_text_index()` to discard the cache and reread the committed data. Closing the project releases the cache without writing an index file.

The [desktop search](desktop.md#search-text) uses the same field projection to count individual matches with optional case folding. For whole-project searches, `text_sources()` captures the revision and notebook IDs in one SQLite statement. `load(revision)` and `note(result)` then read those immutable records on demand from the owning project. Each batch yields to the UI between groups of search operations. Loading a single saved revision is synchronous.

Run `ctest --preset core-debug -R '^project$' --output-on-failure` to compare incremental lookups, a rebuild and a reopened project against a direct scan of repeated rows, accented text and edited notes.

## One local writer

`Project::Open::initialize` and `Project::Open::existing` acquire an exclusive writer lock on the local project before schema changes. The lock lasts through connection close. Another writer receives `ProjectWriterBusy`, a subtype of `ProjectInUse`. The [desktop](desktop.md#when-another-window-or-process-is-editing) offers to retry with `Project::Open::read_only`. This opens a current-schema database with SQLite read-only access. It cannot create or migrate a file. Every write transaction rejects a read-only connection, including note saves and imports. `read_only()` stays true after the writer exits. A new read can see further commits.

`mapp compare-saved` can inspect committed revisions while another session owns the writer. With no competing writer it retains the existing upgrade behavior. SQLite can wait up to one second for a transient read or commit lock. A second writer receives the session conflict immediately.

Windows holds a byte-range lock beyond SQLite's database and locking ranges. Linux and macOS lock an empty sibling directory named `.mapp-writer-<inode>` to avoid disturbing SQLite's own locks. Normal close removes the directory if this session created it. The operating system releases the lock on process exit, including an interruption. A leftover directory can be reused safely. Leave it and SQLite's journal in place and reopen for writing to recover committed data. There is no age-based takeover.

Use one trusted local folder with working file locks. Keep the project in place while open and avoid hard links. This coordination covers MAPP writers using the same file. It cannot coordinate separate copies, older builds, other SQLite tools or synchronized folders.

## Pinned comparison profiles

The [profile registry](../libs/model/include/mapp/profile.hpp) gives each comparison rule an immutable numeric ID. It resolves to a name, version, input representation and canonical options in key order. All equality options are fixed for these versions. Changing an option requires a new ID. Alignment choice, display direction, selected occurrences and the input revision are stored alongside the ID.

| ID | Versioned profile | Input on each side | Equality rules |
|---|---|---|---|
| 0 | Lines v1 | Saved UTF-8 text | Preserve order and repeats. LF and CRLF delimit lines. |
| 1 | Preserved text v1 | Saved UTF-8 text | Compare the exact UTF-8 bytes, including line endings. |
| 2 | Distinct values v1 | Saved UTF-8 text | Ignore order and repeats of Lines v1 values. |
| 3 | JSON values v1 | Saved UTF-8 text | Decode strings, reject duplicate keys, keep array order and compare integers as signed 64-bit values. Object key order has no effect. |
| 4 | Preserved bytes v1 | Approved original bytes | Compare bytes by zero-based offset. |
| 5 | HTTP fields v1 | Selected saved fields | Fold ASCII names, match repeats in order within each section and require every selected value. |

Schema 9 already stores IDs 0–3 for text snapshots. No migration or current default is needed to read them. The notebook keeps an unknown nonnegative ID and its annotation visible, reports the unsupported profile and withholds the preview. It only creates snapshots for supported text profiles. Byte and field comparisons use their own representations in the core.

For a headless comparison, obtain the stored `selection.pin()` or call `profile_pin(id)`. Call `check_profile(pin, leftKind, rightKind)` to explain an incompatible choice before running it. [`compare_pinned`](../libs/compare/include/mapp/pinned.hpp) checks the same contract against both actual input types. An unknown ID, version or option set returns `InvalidRequest::unsupported_profile`. A mismatched representation returns `InvalidRequest::conflicting_assumptions` with the required input kind. A missing original byte sequence supplied as `PreservedInput{}` still yields incomplete evidence.

Run `ctest --preset core-debug -R '^(profiles|project)$' --output-on-failure` for the headless checks. In the saved example, `a, a, b` and `b, a` agree under Distinct values v1. A later default of Preserved text gives a different answer on those inputs. Reopening the stored result still gives agreement, even after a new observation revision. On a display, run `build/ui/apps/desktop/test_projects pinnedProfiles notebook` to check supported and future results in the same project.

## Importing a corrected file

Call `import_revision(project, source, review)` on a binary stream. Give each new input a separate local review. With no review, every otherwise valid row is excluded. Use `describe_import(report)` to display the result without filenames or source values.

| Result | Effect on this project |
| --- | --- |
| `archive.malformed`, `archive.unsupported_version`, `archive.limit`, `archive.read_failure` | No revision saved, even if the reader encountered valid entries first. |
| `entry.invalid`, `entry.oversize`, `entry.excluded` | A new revision contains the valid approved neighbors and the skipped positions with reasons. A valid file may have no admitted rows. |
| Storage failure | The write rolls back and raises `ProjectError`. |

For example, an invalid second entry gives `ordinal 2 | entry.invalid`. Open a corrected file and call the same function again with its own approvals. A successful retry creates a new revision. Both the original and partial snapshots remain readable. Run `ctest --preset core-debug -R '^import_revision$' -V` to replay the example.

## Saved views

`SavedView(project, revision).select()` returns a project-qualified revision and the original ordinals of its admitted rows. An excluded position leaves a gap. A predicate can hide rows without renumbering them.

For oldest-first order, pass a `ViewTimes` map for this exact revision as the second argument. Equal times retain source order. Rows without a timestamp come last in source order. These optional, separately approved times stay in memory. The review-v1 importer still omits absolute times. Omit the map to restore source order and omit the predicate to reveal every saved row.

Call `SavedView::timeline()` to order the view by saved start time with nanosecond precision. It applies the same tie and missing-time rules, and accepts an optional row filter. `select()` still returns source order.

## Pairing saved cases

Call `pair_saved_cases(project, left, right, expected)` from `mapp/case_pairing.hpp` with two saved revisions and the expected case names. Each name must be unique and follow the [case ID rules](har-v1.md#approved-case-ids). Invalid or repeated names raise `std::invalid_argument`. Both revisions must belong to the supplied project. A foreign or unavailable revision raises `ProjectError`.

Each group lists IDs in case-sensitive ASCII order. Within a group the original one-based ordinals refer to the left and right revisions in the result. The order of expectations and any view sorting or filtering have no effect.

| Group | Which saved occurrences it contains |
| --- | --- |
| `paired` | Exactly one occurrence of an expected ID on each side. |
| `duplicate` | All positions of an expected ID repeated on either side, even if the other side is empty. No position wins. |
| `missing` | An expected ID absent from one or both sides without a duplicate. |
| `unexpected` | All positions of IDs outside the expected list, including repeats. An empty list puts every named occurrence here. |
| `unidentified` | Admitted rows without an approved ID, listed separately on each side. |

Skipped rows remain in the import report. A row without an ID cannot fill a gap by position. Pairing establishes correspondence only. A pair still needs separate checks for status, body availability and content.

Run `ctest --preset core-debug -R '^case_pairing$' -V` for the [seven delivery cases](../fixtures/delivery-v1/README.md). For example, `delivery-07` pairs left position 7 with right position 2. In the duplicate variant, `delivery-04` reports left position 4 and right positions 1 and 8.

## Delivery comparison

`compare_delivery` takes two saved revisions and a nonempty list of distinct expected case IDs. The in-memory `DeliveryResult` pins the [delivery-v1 profile](../fixtures/delivery-v1/selection.json), both revisions, the pairing and the cases in selection order. Each side requires one occurrence with method `GET` and the approved route label `delivery-options`. A gap, conflict or other method or label leaves both observations unresolved for that case. Extra rows remain visible outside the totals.

1. Compare response status as an integer, even if the body was removed.
2. Read the top-level `/options` array from complete approved `application/json` response text. Compare decoded strings exactly, including case, whitespace, repetitions and order. The first changed position is one-based. An empty array is valid. Missing, transformed, malformed, unsupported or withheld input leaves the list unresolved. The reader validates the whole object, rejects duplicate keys and limits each response to 1 MiB and 4,096 options.

The summary counts equal statuses and lists separately. For zero-based case index `i`, difference indices `2*i` and `2*i+1` refer to its status and list. Any unresolved required observation makes the run incomplete and preserves all independently known differences. Otherwise the result agrees exactly when both observations agree for every expected case. The [desktop view](desktop.md#compare-delivery-snapshots) keeps this result until its tab closes.

The `case_pairing` test also checks the comparison against all saved delivery variants in a read-only project.
