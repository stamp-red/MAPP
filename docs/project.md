# Project storage

Open one trusted local SQLite file per project with `mapp::Project`. The library initializes an empty database with application ID MAPP and schema version 2 inside a transaction. Opening a version 1 database adds the eviction count with a default of zero. Unknown versions are refused. The random 128-bit project ID lives in the database, so moving a file preserves its identity. A copy is a copy of the same project. Use a new file to start an independent project.

Pass an approved, frozen `har::Snapshot` to `save`. Supply a policy identifier without private details. The writer stores the policy, approved fields and skipped ordinals with reason codes in one transaction. Each successful save returns a fresh project-qualified revision, including when a policy changes. Cancellation before commit returns no revision. Failures throw `ProjectError` without paths or source text. Both leave the last committed revision intact.

Use `latest()` to find the newest revision and `load(revision)` to read a detached copy. Loading rebuilds the route index from saved rows in source order. The API has no update or delete operation for saved observations. Freeze any bounded history before saving. Keep each connection on one thread at a time.

The database and SQLite journal rely on host file permissions. They contain approved content in clear text. This format is for local projects. It provides neither a private export mechanism nor protection from external edits.

Use ordinary filenames. The special name `:memory:` and SQLite `file:` URIs are refused because they can select temporary storage.

Run `ctest --preset core-debug -R '^project$' -V` to exercise rollback after a conflicting ordinal, cancellation, policy changes, embedded NULs, index reconstruction and project separation.

## Saved views

`SavedView(project, revision).select()` returns a project-qualified revision and the original ordinals of its admitted rows. An excluded position leaves a gap. A predicate can hide rows without renumbering them.

For oldest-first order, pass a `ViewTimes` map for this exact revision as the second argument. Equal times retain source order. Rows without a timestamp come last in source order. These optional, separately approved times stay in memory. The review-v1 importer still omits absolute times. Omit the map to restore source order and omit the predicate to reveal every saved row.
