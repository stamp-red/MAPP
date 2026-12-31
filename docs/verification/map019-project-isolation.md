# MAP-019 · Project isolation in the desktop workspace

The [Qt test](../../apps/desktop/isolation_test.cpp) models a user of A who can
see A's project data, shared settings, the application's own controls and errors,
and their chosen export. Changes to B should leave this observation unchanged.
The observer pauses before opening B and resumes immediately before opening A
again. It excludes deliberate activity inside B, including closing B.

## ISO-01

One test process uses the same binary, shared defaults, paths, project IDs,
saved A revision and action sequence. In each fresh window A has two texts
and a project row limit of 60. B starts from the same empty database copy.
Blue has one record and a limit of 80, orange has two records and a limit of 90.
Their text, route and delayed import result contain distinct synthetic markers.
Each invocation runs blue, orange, blue, orange in that order.

1. Open A, type `bef` into History, check the change from two rows to one and
   save a named view with Ctrl+S.
2. In B, check the expected rows and preview, filter on `OTHER_`, save a view
   and start a Large import. Close B while its test loader is waiting.
3. Open A, check its empty filter and both rows, then let the B worker return.
   Wait through the watcher's completion. Check that the worker saw cancellation
   and that no model reset, preview change or status message appeared in A.
   Try to recall a view after the source changed.
4. Observe the busy message and validation failure for a simulated invalid
   Large import, then the error from opening a missing project. Close and reopen
   A. Select its project row limit in the preferences export dialog and verify
   the complete file bytes. Stop after processing events at the export checkpoint.

The transcript preserves order and duplicates. It records title, status,
filter, preview, model reset and current row signals, including intermediate
changes. At checkpoints it also reads the table's display and accessible cells,
counts, selection, labels and tooltips, menu action text (including any recent
items), presence of a filter completer and the accessible name, description and
value of History, filter, preview and status bar. It records export choices and
bytes. On Qt 6.8 and later the test listens for Qt accessibility announcements.
Every observed run must match and contain no B marker. Inserting a transient
status event in a copy must change the comparison even with the same last event.

## ISO-02

The comparator counts complete ordered runs, ignoring order between runs.
Enumerating `00`, `11` once each and `01`, `10` once each gives equal frequency
at both positions. Both single-position comparisons pass. The full-run comparison
distinguishes the samples, and reversing the order of identical samples passes.

## Reproduction and limits

After the [desktop build](../desktop.md), run

```sh
for scale in 1 2; do
  QT_QPA_PLATFORM=offscreen QT_SCALE_FACTOR=$scale ctest --test-dir build/ui \
    -R '^desktop_isolation$' --repeat until-fail:10 -V || exit 1
done
```

On macOS arm64 with Qt 6.12.0, both controls passed at each scale across ten
invocations. Each ISO-01 run recorded 156 events. Qt reported accessibility
inactive. **Untested** channels include actual delivery of announcements, spoken
output, operating system recents, the native file chooser, wall-clock timing,
rendered pixels, signals outside the recorded set and events beyond the final
checkpoint. The current filter has no completer and the menus have no recent
search list. Populated suggestions, recent lists and evidence bundle contents
remain **untested**. The available export here covers project preferences only.
Other platforms, actions, job types, schedules and future builds need their own
checks. A broader isolation claim would require a separate model and review.
