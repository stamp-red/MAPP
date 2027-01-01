# Saved format compatibility library

These are small, **synthetic** files for opening old data with a newer MAPP build. The input files, not a fresh serialization by the build under test, are the reference. The test copies every specimen into a temporary directory. Do not try a migration on someone's working project: writable open upgrades an old file in place, and an older executable cannot undo that change.

## Projects

Files in `projects/` contain the same invented parcel comparison at successive storage revisions. Each has two source rows (1 and 3), an excluded row (2), and one fixed project ID. The saved CLI comparison is [pinned as text](compare-saved.txt). At each version the following extra evidence is present; when migrating *from* an earlier version it must **not** be invented.

| Input | Additional evidence in that specimen | Historical schema anchor |
|---|---|---|
| v1 | Saved status, body text and source ordinals | `90756ba` |
| v2 | One previous eviction | `4a27f48` |
| v3 | Request field X-Size at position 2 | `268325d` |
| v4 | Left original bytes beginning with a zero; right derived display | `b4aac46` |
| v5 | UTC start with fractional seconds and wait time | `248e9f5` |
| v6 | Live journal counters and a separate frozen revision | `e8fed0f` |
| v7 | Approved case ID, source field and revision policy | `5a4ac6a` |
| v8 | One offline SSE observation | `accb052` |
| v9 | A bookmarked comparison note linking the two source ordinals | `6049006` |
| v10 (fictional) | Unknown private-format table with a synthetic value | Not a supported version |

The read-only project API accepts **only the current schema**. Versions 1–8 must decline read-only open without touching the copy, then upgrade on normal writable open. Version 9 must reopen without migration. For each, the test compares CLI output and reads the model again from a fresh process, including the fields in the table above. Version 10 must refuse both opens without changing a byte. A zero user version is initialization, not a supported historical saved project.

The [frozen SQL recipe](project-seed.sql) explains the physical files. To inspect or rebuild a *separate* set, run `python3 fixtures/compatibility-v1/make_projects.py NEW_DIRECTORY`. Different SQLite releases can emit different page headers for the same logical contents. Keep the distributed specimen checksums fixed; do not update them to make a failing build pass.

## Bundles

- `bundles/v1.frame` is the canonical uncompressed frame for the five [DIFF-01 members](../bundle-v1/DIFF-01.mappbundle). In order: manifest, left text, right text, result, reviewed commentary. It has 878 bytes. The version-1 reader must verify integrity and independently reproduce the difference (3 left lines, 2 right, 2 retained). Re-serializing the approved inputs must match **every** archived byte.
- `bundles/v2.frame` is fictional manifest version 2 in the same supported version-1 envelope. Its manifest appends `display-label Carrier`; the inventory length and digest describe the new manifest. Inspection may show it read-only and must preserve both the opaque field and the original 900 bytes. Strict verification must refuse the newer manifest without claiming a reproduced result. This is not support for a version-2 envelope.

Both frames were assembled independently from the documented inventory order, LF delimiters, UTF-8 member byte lengths and SHA-256 member digests. [SHA256SUMS](SHA256SUMS) pins the twelve original files independently of the runtime serializer. These checks establish compatibility, not authorship.

## Replay

From the repository root with the [native dependencies](../../docs/toolchain.md) installed:

```sh
cmake --preset core-debug
cmake --build --preset core-debug --target mapp test_compatibility
ctest --preset core-debug -R '^compatibility_library$' --no-tests=error -V
```

The harness compares through the actual `mapp compare-saved` command, then inspects the results through the read-only project API. It runs two interrupted upgrades, from v1 and v8: a child exits immediately after SQLite syncs the migrated main database, while the rollback journal still exists. The harness checks the raw on-disk version before recovery, recovers a duplicate database/journal pair to compare the original logical schema and contents, and opens the untouched hot pair directly through the CLI to retry the migration. No test deletes a journal or simulates an interruption by merely changing a version number. This tests a process interruption at that commit boundary, not arbitrary storage damage or power loss.

When adding a supported format, preserve the old inputs and expectations, add a new versioned specimen, and move the fictional future-version case forward. Review an independent expected result before changing the corpus.
