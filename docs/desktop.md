# Local comparison workspace

Install Qt 6.5 or later with Widgets and Qt Test alongside the [core toolchain](toolchain.md). Build from the repository root. The headless workflow has no Qt dependency.

```sh
cmake --workflow --preset check-core
cmake -S . -B build/ui -G Ninja -DMAPP_DESKTOP=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/ui --target mapp_desktop test_desktop test_projects test_preferences \
  test_history_layout test_preferences_transfer test_preferences_migration test_isolation
MAPP_LARGE="$PWD/build/core-debug/large.har" ctest --test-dir build/ui -L desktop --no-tests=error --output-on-failure
build/ui/apps/desktop/mapp_desktop
```

Use a display or prefix the test command with `xvfb-run -a env` on Linux. Without MAPP_LARGE the slow corpus case is skipped. Run `ctest --preset core-debug -R '^har_corpora$' --no-tests=error -V` to regenerate the [pinned fixtures](../fixtures/har-v1/README.md). Set MAPP_SHOTS to an existing directory for synthetic keyboard test screenshots. For double scale set QT_SCALE_FACTOR=2.

For installed executable checks, use the [smoke matrix](verification/map155-installed-workspace.md). It distinguishes native platform runs, offscreen keyboard checks and pending assistive-technology checks.

## Start from Welcome

Starting MAPP without a file or choosing **Project → New window** shows Welcome.
Use **New project** or **Open project** for local projects. **Compare files**
asks for a before file and an after file. **Try the example** uses the built-in
delivery texts. Both shortcuts on the second row open the comparison with A and B
already assigned. Press **Escape** for the empty workspace. Opening files from the
command line goes straight to their contents.

The ring opens a new window. **History** and **Compare** move keyboard focus
between the two panes. The underline follows the active pane. Narrow windows
stack the panes and show icons with tooltips. **Collections**, **Notebook** and
**Review export** become available when a project is open. To use the charcoal
palette, choose **History → Preferences** and set the theme to **Dark**.
The default follows the system.

Welcome uses a static mark. A local developer preview can display a 1152 × 432
`mapp-still.png` next to the executable. The install target omits the artwork
while the [distribution decision](https://github.com/stamp-red/MAPP/issues/32)
is open.

## Walk through a delivery change

1. Press Ctrl+K, type delivery and press Enter, or use Ctrl+D. Escape closes the command palette and returns focus. Ctrl+O opens two local text files. You can also pass both paths to the executable. Use only fictional inputs. An unreadable file is missing. A readable zero-byte file is available and empty.
2. In History press Alt+A, Down, Alt+B. The slots keep their own source ordinals. Press Ctrl+Enter to compare using Lines v1. One of the two identical copies of standard has disappeared. Ctrl+J switches between two optimal pairings. Either line 1 or 2 matches line 1 on the right. The express match from line 3 to line 2 is required. Omitted and Added describe the displayed pairing. The control shows two alternatives even when more may exist. Inputs stay intact.
3. Ctrl+F filters source names, Enter returns to History and Ctrl+R reverses source order. Ctrl+S names a view. Ctrl+Shift+S recalls its filter, order and selected occurrence on the same frozen revision. Named views and uncommitted slots clear on source replacement or exit. [Project comparison tabs](#project-comparison-tabs) remember committed slots. A filtered slot stays assigned. Ctrl+H returns to History.
4. Use Ctrl+L for the generated Large v1 file or pass `--large build/core-debug/large.har`. Only the exact pinned archive is accepted. Reading and validation run in the background. By default all 100,000 metadata records and an ordinal index reside in memory. A [project retention limit](#storage-and-retention) can reduce the retained rows. The table initially exposes up to 256 rows, then appends at most 256 per fetch while scrolling or using Ctrl+Page Down. With all rows retained, the final fetch adds 160. No text is supplied for these records. Their comparisons are incomplete.

For an independent check, run `build/core-debug/mapp compare fixtures/lines-v1/before.txt fixtures/lines-v1/after.txt --explain`. Expect Different, exit 1, two retained lines and the required and optional pairs above.

## Review an export

1. Open a project, assign A and B on one committed revision with Alt+A and Alt+B, then choose **Project → Review export** (Ctrl+E). The command uses [Lines v1](bundle-v1.md#choose-an-export-mode) regardless of the comparison tab. Both saved texts start withheld. Choose **Use A** and **Use B** to include the complete texts in a reproducible bundle. The **Summary only** mode uses checked texts to compute its result and omits the sequences. With either missing it reports an unknown conclusion.
2. Leave commentary off, write a recipient note or select a Lines v1 note for this exact revision and ordered pair. Edit the copy here without changing the notebook. The text editor normalizes line endings to LF. Check for private details in every selected text. MAPP adds no project names, paths, note authors or tags.
3. Enter the absolute path of a new local file ending in `.mappbundle` (one [framed file](bundle-v1.md#canonical-frame), distinct from the example directory) or `.txt` (summary). Keep it outside synced folders. Press **Preview**. Only you see the local comparison and the warning when the recipient conclusion differs.
4. Under **Recipient file**, use Up and Down to inspect every part. The frame inventory lists the filenames, lengths and SHA-256 digests. The table shows zero-based byte offsets and sizes. Read the manifest for version and options. **Escaped bytes** shows a doubled backslash for a literal backslash, `\r`, `\n`, `\t` for line and tab controls and `\xNN` for spaces and other bytes outside visible ASCII. Each escaped LF starts a new display line. Uncheck for plain text.
5. Approve the exact file and choose **Save new file**. Changing the mode, included texts, commentary or destination clears the preview and approval. Escape cancels. Publishing needs a writable folder with hard-link support and never replaces an existing name.

Run `QT_QPA_PLATFORM=offscreen build/ui/apps/desktop/test_projects exportPreview` after the desktop build. The synthetic check compares the preview to the saved file, then starts a fresh process in a temporary directory containing only that file. It also checks changed commentary, omitted inputs, the summary and blocked destinations.

## Inspect export receipts

After saving a [reviewed export](#review-an-export), choose **Project → Export receipts**. Use Up and Down to inspect local writes, newest first. Each receipt records the device clock in UTC, bundle or summary format, source revision, byte count and SHA-256 of the approved file. You can compare the digest with a candidate copy. Anyone who can read the receipt could also check a guess about its contents.

| Label | Evidence available here |
| --- | --- |
| Exported | The local receipt records a completed file write. Delivery remains unknown. |
| Access ended | Unknown. MAPP manages no links. |
| Disposal reported | Unknown. MAPP collects no recipient reports. |
| Whereabouts unknown | MAPP does not track files or recipients after export. |

To forget one entry, select it, check the warning and choose **Remove receipt**. Escape cancels before removal. Changing the selection clears the confirmation. Removal cannot be undone. Copies outside the project may remain, even when the list is empty. Deleting a project clears its local receipts and leaves all external files alone.

Receipts live in clear text under `preferences.json.receipts/<project ID>.json` on this installation. Copies with the same project ID share the file. The log stores no destination names, paths, input text or commentary. It stays out of exports and revision backups. Saving a reviewed file in a read-only project still records the local settings entry. Open the project for editing to remove receipts.

**Storage and retention** shows the local receipt file. A full log (4,096 entries) or unreadable data prevents saving a new export. File publication and receipt storage are separate writes. An interruption, lock or storage failure after publication can leave a file without a receipt. If MAPP reports that the file was saved without a receipt, check the destination before exporting again.

Run `QT_QPA_PLATFORM=offscreen build/ui/apps/desktop/test_projects exportReceipts exportPreview deleteProject storageRetention` to exercise local recording, project isolation, storage failures, receipt removal and preservation of external files with synthetic data.

## Open a received bundle

Choose **File → Open received bundle** or start the reader directly with one local [framed file](bundle-v1.md#canonical-frame) from a [reviewed export](#review-an-export).

```sh
build/ui/apps/desktop/mapp_desktop --bundle delivery.mappbundle
```

The direct command starts without a workspace or project. Use a regular file, up to 21,504 bytes. The sample directory, symbolic links and summary text files are unsuitable. The reader keeps one snapshot in memory. Close it with Escape to release the view and its contents. It creates no project, history entry or temporary copy. The operating system or file picker can remember a path.

Use Command (⌘) for the Ctrl shortcuts below on macOS.

1. Check the version and file count. **Manifest** lists the rules, input names and commentary choice. **Stored result** shows the sender's text. Any commentary appears separately. **Result reproduced** means the recomputed result matches the stored result. The two texts can still differ. The reader cannot establish authorship.
2. On **Lines v1 · Recomputed**, follow A and B in order with Up and Down. Repeated lines can have multiple optimal matches. Use Ctrl+J to switch between the two displayed pairings. Each link counts one retained pair. Omitted and added rows account for deletions and insertions in that pairing.
3. Choose **Source A** (Ctrl+1) or **Source B** (Ctrl+2) to jump to the selected occurrence in the complete input. A gap has no line on that side. The jump uses the [escaped bytes](#review-an-export) view to preserve positions across control characters. Uncheck **Escaped bytes** for plain text. **Comparison** (Ctrl+0) returns to the same row.

If the [verification](bundle-v1.md#verify-a-frame-offline) disagrees with the stored result, the table shows only the recomputation. Unsupported rules and [compatible newer manifests](bundle-v1.md#inspect-newer-bundles) allow inspection only. A malformed frame, missing input or failed v1 digest check prevents display of its contents.

Run `QT_QPA_PLATFORM=offscreen build/ui/apps/desktop/test_desktop receivedBundle bundleCompatibility` to test an isolated recipient process with just a synthetic file in its working directory, keyboard navigation, compatibility, cleanup and preservation of the original. Set `MAPP_SHOTS` to an existing directory to capture `bundle-reader.png`.

## Search text

Press Ctrl+Alt+F or choose **History → Search text**. Enter a literal phrase, choose a scope and press Return in **Find**. **Match case** distinguishes `café` from `CAFÉ`. Punctuation is literal. Search counts non-overlapping occurrences within each field, so two copies of a phrase in one row count as two matches in one record.

- **Selection** searches the current visible History row. This choice requires a selection.
- **Snapshot** searches every admitted row in the displayed source, including rows hidden by filters or paging. A local text pair is a session snapshot.
- **Project** searches the saved observation revisions and notebook results present at the start. This scope requires an open project and excludes unsaved inputs.

The [approved text fields](project.md#project-text-index) are the same in all scopes. The desktop uses Qt text matching and shows the first 200 matching records by source revision and row ordinal or note number. Counts cover every match when the status reads **Complete**. **Cancel search** leaves the partial count marked **Incomplete**. A failed read also leaves an incomplete result. Changing the query, case option or scope discards the previous count. Escape closes the dialog. Replacing the source closes its search as well.

Run `build/ui/apps/desktop/test_projects textSearch` to verify all three scopes, case options, cancellation and project switching. Set `MAPP_SHOTS` to an existing temporary directory to capture `text-search.png` with synthetic results.

### Navigate search results

Select a row with the arrow keys and press Return. The read-only pane shows the approved field containing the match. The heading identifies the source, record or note and occurrence. History filters and paging stay in place, even when they hide the source.

- F3 and Shift+F3 step forward and back through individual matches. They wrap across the displayed records. A note can match in several fields.
- **Back to results** or Escape returns to the list. Return reopens the same occurrence. A second Escape closes the search.

Run `build/ui/apps/desktop/test_projects searchNavigation sessionSearch` to check repeated text in a filtered row, a note on an earlier revision, session results and the return to a scrolled list. Set `MAPP_SHOTS` to an existing temporary directory to capture `search-navigation.png`.

## Saved searches

Open a project, set the route or [build a History filter](#build-a-history-filter), then press Ctrl+Alt+F. Enter a phrase and choose a scope. Check **History filters (rows only)** to apply the displayed route and conditions to every searched snapshot. This skips notebook results. Leave it unchecked to search regardless of the visible History rows.

Choose **Save as…** and enter a unique name. You can save before running the search. Selection pins a committed revision and row ordinal. Snapshot pins one committed revision. Project pins the revision and notebook IDs present when you choose Save as. Commit a session snapshot before pinning it.

1. Choose a saved name to restore the phrase, case option, filter and pinned scope. Press Return in **Find** to run it.
2. After an import, rerun the pinned search, then change **Scope** to **Project** and run it again to include new sources. A missing pinned source leaves the search **Incomplete**. MAPP keeps the pinned scope until you choose another.
3. **Rename…** and **Duplicate…** use the saved criteria. To keep edited criteria under a new name, use **Save as…**. **Delete…** removes the definition after confirmation and preserves project records. Read-only projects can run searches without changing definitions.

Names, literal text and filters are stored in plain text on this device. Choose terms safe to keep. Each project ID has a separate file under `preferences.json.searches/` in local configuration. A database copy alone does not include that file. The file holds up to 128 names and 1 MiB of definitions, with no result rows, previews or match counts. An unreadable file disables edits. If another window changes the file, reopen Search text before editing.

Run `build/ui/apps/desktop/test_projects savedSearch` to exercise a synthetic import, pinned and current results, missing sources and read-only access. Set `MAPP_SHOTS` to an existing temporary directory to capture `saved-search.png`.

## Build a history filter

Press Ctrl+Shift+F or choose History → Build history filter. Use Tab and Shift+Tab between controls, arrow keys in lists and Space to switch a condition on or off. Choose **Match all groups** or **Match any group**. Each group can require all or any of its active conditions. A group with no active conditions has no effect.

For example, set the first group to **Match any condition** and add two Status ranges, 200 to 299 and 400 to 499. Add a second group with **Match all conditions**. Set Duration (ms) to 10 through 20 and add Text (bytes) with **Only missing**. Keep **Match all groups** to see matching rows with unavailable text. Present empty text has size zero. Local text pairs lack HTTP status and duration.

Ranges include both endpoints. Blank bounds are open. **Exclude** reverses the range test for known values. Choose **Skip missing**, **Include missing** or **Only missing** independently. Ctrl+Enter applies the builder alongside the source search. Escape discards the draft. Reset followed by Apply removes the conditions. History → Clear history filters clears both filters. Named views retain their conditions for the current source.

Run `build/ui/apps/desktop/test_projects historyFilter` to exercise keyboard editing, exact source ordinals and unchanged saved rows after reopening.

## Empty views

- **Clear filter** appears when the filter hides every retained row. It restores those rows and focuses the filter. The pinned records stay assigned.
- **Review import exclusions** appears when no rows remain and the snapshot records skipped entries. The read-only report lists the revision, counts, original entry numbers and reason codes. When retention evicted earlier admissions, the report also shows evicted and retained counts. Escape returns without importing anything.
- **Show A in History** or **Show B in History** selects a pinned record whose required text is unavailable. This clears a filter only if it hides that record. Choose a record with available text and use Alt+A or Alt+B to replace the pin. A present, zero-byte text is valid input.
- **Choose another profile** focuses the profile tabs when a rule cannot process the inputs. Use the arrow keys to try another comparison of the same records.

Run `build/ui/apps/desktop/test_desktop emptyViews` on a display to exercise all four actions with synthetic data and reopen the saved excluded import.

## Match labels

On Ordered lines, **○ Optional** marks a pair that appears in some optimal alignments and **● Required** marks a pair in every optimum. **− Omitted** and **+ Added** refer to gaps in the displayed alignment. A gap can become a match when you switch pairings.

The examples above the table show the first place the two offered alignments disagree and one required match if present. In the delivery example, either A1 or A2 can match B1. A3 must match B2. Larger comparisons can have more alternatives. The accessible name of each Match cell includes the state and the source line numbers for that row.

Run `MAPP_SHOTS="$PWD" build/ui/apps/desktop/test_desktop linkStates` from the repository root on a display to save a grayscale `delivery-links.png` and check the Qt accessibility tree before and after switching pairings and swapping sides.

## Follow a line to its source

Alt+A and Alt+B pin the selected History occurrence in each slot until you replace it or change source. Ctrl+Enter compares the pins and moves to the first result row when available. In Ordered lines, choose a row with the arrow keys.

- **Source A** (Ctrl+1) or **Source B** (Ctrl+2) opens the corresponding assigned text read-only. The heading identifies the record, revision, one-based line and zero-based UTF-8 byte range. The end offset excludes the line ending. The preview displays text and can normalize line breaks. The offsets refer to the assigned bytes.
- **Back to comparison** or Escape returns to the same row and column. The History filter, order, selection and scroll position stay in place, even if the filter hides the pinned record. A gap or missing input has no source on that side.
- **Swap A / B** (Ctrl+Shift+X) exchanges the pins. The selected occurrence moves to the opposite side. The alignment and row order stay fixed, with additions and omissions reversed. Swap again to restore the original sides. Other profiles compare the exchanged texts using the active rule.

Try the delivery pair. Use Ctrl+J to show the alternative match and select the second standard. Ctrl+1 points to line 2 at bytes `[9, 17)`. After returning, swap twice. Switch back to the first alignment and select the first standard. Ctrl+1 now points to line 1 at `[0, 8)`. Both match B line 1. The revision stays the same.

## Comparison keyboard regions

Press F6 to move from the change list to Before, After and the explanation, then back to the list. Shift+F6 reverses the order. The same shortcuts work in a saved comparison. In profiles without a change list the cycle starts with the result summary. Use Tab and Shift+Tab to reach individual controls.

On Ordered lines, select a row with the arrow keys. The read-only panes show its two source lines, with a gap marked on a missing side. You can select and copy text in either pane. Press Ctrl+1 or Ctrl+2 to visit the corresponding source. Escape returns to the control you left and keeps the selected occurrence when the comparison is unchanged.

## Appearance and reading

History → Preferences → User offers **Theme** (`system`, `light`, `dark`), **High contrast** and **Reduced motion**. System follows the Qt palette. Explicit high contrast uses black and white. Native high contrast takes precedence on Qt 6.10 and later. Reduced motion disables Qt interface effects across windows and persists in local preferences. Qt 6.12 and later also honor the platform reduced-motion hint. No new keys are added to portable v1.

Use Ctrl++ or Ctrl+= to enlarge comparison text in 25% steps up to 200%, Ctrl+- to shrink it and Ctrl+0 to reset it. Zoom belongs to the current window. For a narrow window choose Compare → Linear reading view (Ctrl+Shift+L). The reader starts with the comparison zoom and has its own zoom controls. Escape returns without altering the underlying comparison.

In Ordered lines, use Up and Down to follow the selected alignment. Each row gives the original A and B line numbers or says which side has a gap. Tab to read both texts in order. **Fold unchanged lines** groups consecutive matches, preserving the original ranges on both sides. Unfolding returns to the selected line inside the block. The other comparison profiles present A followed by B as wrapping, read-only text.

The `test_desktop readingView` case uses a 360-pixel-wide reader at 200%. Qt's accessible cell name changes from A line 3 and B line 2 to A lines 2–3 and B lines 1–2 and back. The next rows identify A line 4 and B line 3 separately. Qt 6.8 and later also receive an announcement event for selection changes. The test inspects the accessibility interface. Spoken output on packaged platforms remains untested. `test_preferences matrix` checks reduced motion across fresh processes.

### Focus and selection matrix

The selected rows stay highlighted in both panes. An inset outline marks the single cell receiving keyboard input. Ctrl+H returns to History. F6 moves to the comparison. The delivery example below uses the second optimal pairing with **○ Optional** on A2 and B1 and **● Required** on A3 and B2.

The following checks passed on macOS arm64 with Qt 6.12 offscreen. Each column gives the display scale and focused pane. Each pass includes both the delivery example and a longer example scrolled away from the top.

| Appearance | 100% History | 100% Compare | 200% History | 200% Compare |
|---|---|---|---|---|
| Grayscale rendering of light | Pass | Pass | Pass | Pass |
| Light | Pass | Pass | Pass | Pass |
| Dark | Pass | Pass | Pass | Pass |
| System high contrast, simulated | Pass | Pass | Pass | Pass |

Before and after each appearance change and each comparison zoom step (100%, 125%, 150%, 175%, 200%, reset), the selected and top visible source numbers stayed fixed.

| Example | History selected / top | A selected / top | B selected / top |
|---|---|---|---|
| Delivery | 2 / 1 | 2 / 1 | 1 / gap |
| Scrolled | 62 / 56 | 42 / 40 | 41 / 40 |

Reproduce the matrix with the desktop test build. Inspect each image for two highlighted rows, one focused cell and readable match labels. The test samples the rendered cell edges in grayscale, checks keyboard focus, and compares source numbers and pins.

```sh
for scale in 1 2; do
  mkdir -p "build/matrix-$scale"
  QT_QPA_PLATFORM=offscreen QT_SCALE_FACTOR=$scale MAPP_SHOTS="$PWD/build/matrix-$scale" \
    build/ui/apps/desktop/test_desktop displayMatrix || exit 1
done
```

The test supplies a black-and-white application palette. On Qt 6.10 and later it also sends the system contrast notification while Light is selected, exercising system precedence. Older Qt uses the System theme. A physical display and a native OS contrast switch remain manual checks.

## Review clipboard text

Select one History row and choose **History → Copy selected row…** (Ctrl+Shift+C), or use the system Copy shortcut in the table. The preview shows the selected row's visible columns in display order, starting with pinned columns. **Text** describes availability. Message bodies, hidden columns and other rows stay out of the preview.

Open the notebook with Ctrl+Shift+B. **Copy note…** or the Copy shortcut in the saved list or note opens a separate preview of the name, author, tags and note. Uncheck any fields to omit them. Review the remaining user-written text and acknowledge the warning before choosing **Copy**. Changing the fields clears that acknowledgment.

In an open search hit, use the Copy shortcut to review just the selected text. Notebook hits require the same acknowledgment. Copy sends the displayed plain text to the system clipboard, where other apps may read or retain it. Cancel or press Escape to leave the previous clipboard untouched. Ordinary text editing elsewhere keeps its usual shortcuts.

Run `build/ui/apps/desktop/test_projects reviewedCopy` to exercise the previews with a synthetic project and an isolated Qt offscreen clipboard. Set `MAPP_SHOTS` to an existing temporary directory to capture `reviewed-copy.png`.

## Collections

Open a project and choose **Project → Collections** (Ctrl+Shift+G). Choose **New…** and enter a unique name. Each edit saves locally. Escape closes the dialog and keeps saved changes.

1. Choose **Observation** and a source row from the committed History view. The chooser starts on the selected row and follows the current filters and loaded pages. Choose **Add to collection**. Two rows with identical text keep their separate source numbers.
2. Choose **Comparison** or **Note** and select a saved notebook result. These two references lead to the same pinned revision. The comparison preview identifies the saved profile and A/B pair. The note preview shows the written annotation. **Open comparison** opens the saved result in a new tab.
3. Use the arrow keys to select a reference. Ctrl+Up and Ctrl+Down move it in the collection. **Remove reference** removes one entry. Deleting the collection asks for confirmation. Neither operation changes the source records, notebook or other collections.

An unavailable source keeps its place in the list. Reopen the original project to inspect it. Read-only windows can browse collections. If another window edits the file, close and reopen Collections to refresh it.

MAPP stores up to 128 collection names and 4,096 references per project under `preferences.json.collections/`. The local file holds plain-text names, the project ID, reference kinds, revision numbers and row or result numbers. Copies of the database with the same project ID share that file on this installation. Database backups exclude it. Keep separate project IDs for independent histories.

Run `build/ui/apps/desktop/test_projects collections` to verify the synthetic round trip, missing references, isolation and read-only access. Set `MAPP_SHOTS` to an existing temporary directory to capture `collections.png`.

## Undo and redo project edits

After reordering a collection, close Collections with Escape. Choose **Project → Undo reorder collection** (Ctrl+Z) in the workspace. Reopen Collections to see the previous order. **Project → Redo reorder collection** (Ctrl+Shift+Z) restores the change. The menu and command palette name the next available edit. Text fields keep their editing shortcuts.

Collections, saved searches and note review states share one history in each writable project window. Resolving a note, then renaming a saved search, lets you undo the rename first and the resolution second. If an edit created a settings file, undo removes that file. These actions leave saved observations, comparison results and notebook text untouched.

The window keeps up to 16 edits in memory, including previous definitions and deleted names. A new edit clears redo in that window only. Switching tabs keeps the history. Closing or switching projects clears it, as does starting local file cleanup during confirmed project deletion. Changes already saved on disk persist.

If another writer has locked or changed the affected settings file, the command stops and keeps its place. Retry after a temporary lock clears. For a conflicting edit, reopen the project and review the current definitions before editing again.

Run `build/ui/apps/desktop/test_projects projectEdits` for the two-window keyboard and storage checks.

## Project notebook

The notebook stores named snapshots of completed comparisons in the open project. It needs a committed source revision. Opening a session example alone leaves it unsaved.

1. Create a project with Ctrl+Shift+N. Open the fictional delivery example with Ctrl+D and commit both texts with Ctrl+Alt+S. Confirm Save after reviewing the texts.
2. Press Alt+A, Down, Alt+B, Ctrl+Enter and Ctrl+J. Switching alignments moves the cursor to the ambiguous match. The second alignment pairs A line 2 with B line 1. Arrow keys can target another row, including a gap.
3. Use Project → Save comparison snapshot (Ctrl+Alt+N). Check the revision, records and line numbers. Give the snapshot a name and a local author label. Add optional comma-separated tags, a note and a bookmark. Tab moves between fields, Space toggles the bookmark and Save adds a new numbered result. The project stores these fields in clear text. Saving never edits the observed texts.
4. Choose Preserved text and press Ctrl+Shift+B to open the notebook. Use Up and Down to browse results, search by name, tag or author, or select Bookmarks only. **Earlier result** distinguishes a snapshot from the current comparison. Its read-only preview still shows Lines v1, alignment 2 and the original pair. Escape returns to the active comparison without changing its profile.

Closing and reopening the project keeps the snapshots. A later source commit leaves the old revision available to the preview. If the saved selection cannot be reproduced, the notebook displays the note and a warning and withholds the comparison. Value profiles attach to both source records without claiming line matches. Snapshots are append-only and project-local. Named History views (Ctrl+S) remain session-only.

Finish any pending Large import before starting a note. A shared History sort change keeps an open draft intact. Closing the project or replacing its source dismisses the editor without saving a draft to another revision.

### Review notes

Open the project notebook (Ctrl+Shift+B) and select a [collection](#collections) with Ctrl+G and the arrow keys. Choose **Open** or **Resolved** with Ctrl+T and the arrow keys. Ctrl+L returns to the list. The filters also respect the name, tag, author and bookmark controls. Each **Note** reference appears once, newest result first. A **Comparison** reference alone does not add its note to the queue.

1. Select a note with Up or Down. **Outdated** means its source predates the latest committed revision when the notebook opened. **Earlier result** compares the saved selection with the active one. Both indicators are independent of review state.
2. Press Ctrl+1 for the saved A occurrence or Ctrl+2 for B. Each tab identifies the original row and revision, even if the same row number exists in the new comparison. Ctrl+0 returns to the note.
3. Press Ctrl+R to resolve an open note. It leaves the Open list. Choose **Resolved**, select the note and press Ctrl+R to reopen it. All collections referencing that note share the change. Escape returns to the unchanged active comparison.

Review states live in local settings. The plain-text file under `preferences.json.reviews/` contains the project ID and resolved revision/result pairs. All other notes start open. Copies with the same project ID share the file on this installation, including matching IDs in divergent copies. Independent revision backups omit review states. The file is limited to 1 MiB. Read-only projects allow browsing. If another window changes the file, reopen the notebook to refresh the list. An unreadable file disables the review filter and edits.

Run `build/ui/apps/desktop/test_projects noteReview notebook collections` with `MAPP_SHOTS` set to an existing temporary directory to capture `note-review.png` using synthetic data.

## Duration timeline

Press Ctrl+T or choose History → Duration timeline. The dialog uses every row matching the current History filter, including later pages. It keeps the original source numbers. Approved starts appear in UTC order at full precision, with the original offset and spelling shown. Ties follow source order. Rows without a start appear last and can still have a duration. Escape returns to History with its previous order, filter and selection.

**Recorded total** shows the saved duration in milliseconds (ms). Select an [approved phase](har-v1.md#approved-timing) to examine its observations separately. A value of 0 means the duration was measured as zero. Missing means the value was unavailable or withheld. Each row stays visible. Only known values count as timed samples and contribute to the minimum and maximum. The bars compare each duration with the longest measured value for the selected metric across matching rows. The number beside each bar gives the value even when there is no visible bar.

The lower table groups exact, case-sensitive application labels from the approved History source field. Labels come from the local review. MAPP never derives them from URLs or bodies. Entries without an approved label appear under **(Unlabelled)**. The local text example has two such rows and no timings. Tab moves between the timeline, groups, Close and the metric selector.

Try the saved fixture with `build/ui/apps/desktop/test_desktop savedTimeline`. The two basket rows have recorded totals of 12.5 and 0 ms. For DNS, one duration is missing and one is 0 ms. Both rows remain and the group has one timed sample. The separate `timeline` test exercises a missing total in memory. Saved HAR entries require a valid total at import.

### Shared time axis

Open the timeline with Ctrl+T, then use Ctrl+Tab to switch between **Durations** and **Shared time axis**. Use Up and Down to select an exchange. Shift+Tab reaches the order control. Switch between UTC start and source number to reorder the rows while keeping the selected exchange and the same horizontal scale. From the chart, Tab moves to the read-only phase table. Use the arrow keys to inspect each start and duration.

The earliest approved start among matching rows is 0 ms. Every row uses that origin, even across different UTC offsets. The thin line spans the recorded total, and the bands below it show blocked, DNS, connect, send, wait and receive in sequence. The table gives the numbers for narrow bands and measured zeros. **SSL** is nested in connect. It has no separate recorded start and adds no time to the phase sum. The recorded total can differ from the sum.

**Unknown** means a value is unavailable. A missing duration stops the bands at the last known boundary. Later measured durations remain in the table without inferred positions. A missing exchange start leaves the entire row unplaced. The phase sum requires all six additive durations.

Run `build/ui/apps/desktop/test_desktop phaseTimeline` on a display to reopen a synthetic project with overlapping records. The test measures the starts of the 0 ms and 5 ms bars before and after sorting, checks the keyboard-accessible cells and verifies a 20 ms sum with 4 ms of SSL inside 6 ms of connect. The separately recorded total is 22.25 ms.

## Event conversations

Open a project containing [saved application events](events-v1.md) and choose **History → Event conversations…** (Ctrl+Shift+E). The viewer opens the latest saved transcript. Use Tab and the arrow keys to select an earlier transcript, switch streams or show sent or received events. Each stream has its own protocol and approved label. Two protocols can share a label.

- **Source order** follows the original lines. **Time order** sorts by the approved observation time in UTC, keeps ties in source order and puts missing starts last. Neither changes the saved transcript.
- The table, counts and chart cover the same visible events. Triangles point right for sent and left for received, from the application's perspective. The scale starts at the earliest visible observation. A bar spans an observed start and end. An end alone appears in the details without an inferred start.
- Press **Ctrl+G**, enter a physical source number and press Return. The viewer switches streams and clears an incompatible direction filter if needed. A skipped line shows its reason code and leaves the current selection in place.
- Use Up and Down to inspect the recorded timestamps and read approved payloads as plain text. **Empty** means an approved zero-byte value. **Withheld**, **Unavailable**, **Truncated** and **Encoded** explain why no text appears. The viewer follows no links and loads no external resources.

Escape returns to the workspace. Switching project or source closes the viewer. Reopen it to see newly committed event revisions. Transcript import still uses the local C++ API and its explicit per-line review.

Run `build/ui/apps/desktop/test_projects eventTimeline` to check two interleaved streams, offsets, missing times, direction filters, skipped lines, payload states and switching projects. Set `MAPP_SHOTS` to an existing temporary directory to capture `event-timeline.png`.

## Inspect saved fields

Open a trusted project with [reviewed headers](har-v1.md#selected-saved-fields). Select a visible History row and press Ctrl+I or choose History → Inspect saved fields. The heading identifies the project, revision, record's original ordinal, assigned slots and saved policy. The body representation is separate from header values. The inspector can identify a derived display but cannot reconstruct unrecorded steps.

Use Up and Down to follow the review in source order. Tab moves from the table to the read-only value pane and Shift+Tab returns. **Position** is the one-based header index in the original request or response. **Occurrence** counts reviewed positions of the same name on that side, including missing and removed selections. This follows [HTTP fields v1](http-fields-v1.md) and ignores ASCII case for counting. Import still requires an exact name match at the reviewed position.

- **Kept** shows saved UTF-8 text in quotes. An empty string appears as `""`. Backslashes, quotes and controls are escaped for display.
- **Removed** explains whether the field policy forbids the value or the review withheld it. The value pane clears.
- **Missing** means the position was absent or its name did not match. The project does not distinguish those cases.

Escape returns to History. Replacing the project dismisses the inspector. To try the synthetic reopen case, run `build/ui/apps/desktop/test_desktop savedFields` on a display. The second reviewed request occurrence is at position 3. The next two values are withheld.

## Inspect a document

Select a visible History row and press Ctrl+Alt+I or choose **History → Inspect document…**. **Source** (Ctrl+1) shows the approved text. Qt normalizes line endings on screen. **Formatted** (Ctrl+2) shows a derived outline with a read-only value pane. Switching views keeps the selected path. Escape returns to History. Neither view changes the saved text, separate preserved bytes or comparison settings.

Local text pairs start as plain text regardless of filename. Choose **Display as** to interpret the selected text as JSON or XML. An approved `application/json` record starts in JSON mode. Use the arrow keys to select, fold and expand branches. Press Ctrl+L in the outline, enter a complete path and press Return to reveal a folded item.

| Display | Example path | Reading the result |
| --- | --- | --- |
| JSON | `$["delivery"]["options"][1]` | [JSON values v1](#json-values-v1) uses decoded key order, zero-based indexes and exact signed integers. A scalar has path `$`. |
| XML | `/order[1]/item[2]/@id` | Select the second item by qualified name, counting from one. Text nodes use `text()[1]`. Attributes and text show decoded values, including XML whitespace. |
| Plain text | `line[2]` | Lines start at one. The final column shows LF, CRLF, CR or no ending. An empty input has no lines. |

Markup, links, stylesheet instructions and includes are inert. XML is read from memory. Any `<!DOCTYPE` marker disables XML formatting before parsing. No external entity, stylesheet, file or URL is loaded. Formatting XML does not change archive admission rules.

The inspector accepts up to 64 KiB of complete, approved UTF-8 text. Unknown media, invalid UTF-8 and unavailable or oversized bodies have no document preview. A parse error, unsupported number, duplicate JSON key or display limit leaves the source available with a reason. The outline allows 2,048 rows, 4,096 UTF-16 units per path and JSON or XML element depth 32 with root depth zero. Plain and XML cells escape backslashes and control characters.

Run `ctest --test-dir build/core-debug -R '^profiles$'` and `build/ui/apps/desktop/test_desktop document localDocuments documentFallback`. Set `MAPP_SHOTS` to an existing temporary directory to capture `document.png` with synthetic data.

## Inspect text representations

Select a visible History row and press Ctrl+Alt+U or choose **History → Text representations…**. This read-only scratch view opens up to 4 KiB of complete approved input. The heading identifies the source for every zero-based byte offset.

- **Preserved bytes** uses the independently approved octets, even if the saved text differs.
- **Saved text only** and **Derived display only** use offsets in the stored string. Original bytes are unavailable.
- Empty input has no rows. Missing, removed, truncated, unsupported and oversized inputs have no preview.

Use Up and Down to highlight the corresponding text and escape. Ctrl+1 focuses the table, Ctrl+2 the derived text and Ctrl+3 the derived escapes. Use Tab to choose UTF-8 or ISO-8859-1 and preserve line endings or display LF, CRLF or CR. Each line break occupies one row and one visual break. The escapes show the chosen ending. The first two columns always show the unchanged source offsets and hex bytes. Escape closes the dialog and discards all display choices.

For example, the UTF-8 bytes `C3 A9` represent `é` and appear as `\u00E9` in escapes. Combining marks occupy separate rows. Supplementary characters use eight hex digits, as in `\U0001F642`. Backslashes double in escapes. Controls and directional marks appear as escapes in the text pane too.

A literal `�` has source bytes `EF BF BD`, code point `U+FFFD` and escape `\uFFFD`. Each invalid UTF-8 byte instead gets a display replacement `�`, no code point and its own byte escape such as `\xFF`. Press F3 to cycle through invalid bytes. Switching encodings interprets the same input again without saving or changing a comparison profile.

Run `build/ui/apps/desktop/test_desktop textRepresentations textRepresentationLimits` with `MAPP_SHOTS` set to an existing temporary directory to capture `text-representations.png` using synthetic data.

## Pair saved cases

Open a project with two or more committed snapshots containing [reviewed case IDs](har-v1.md#approved-case-ids). Choose Compare → Pair saved cases or press Ctrl+Shift+P. The first tab compares the oldest and newest saved revisions using the [seven delivery cases](../fixtures/delivery-v1/README.md). To open another tab, choose snapshots A and B, enter the expected IDs separated by commas and press Ctrl+Enter. Matching is case-sensitive and ignores the current History filter and sort order.

Use Up and Down to select a case. Each side shows its original one-based source ordinal or **None** for a gap. A **Conflict** leaves the case unresolved. The pane below lists every candidate on both sides, including those abbreviated in the table. Unexpected IDs and rows without an approved ID appear after the expected cases. The counts describe [pairing](project.md#pairing-saved-cases) only. A unique pair can still differ in status or content.

Open a corrected revision in a new tab and use Ctrl+Tab to revisit the earlier result. Each tab keeps its own selection until closed. Escape returns to History. The dialog saves no edits or comparisons. Reopen any pairing by selecting the same revisions and expected IDs.

Run `build/ui/apps/desktop/test_projects casePairing` on a display to try the synthetic project. For `delivery-04`, A has ordinal 4 and B has ordinals 1 and 8. The corrected B has only ordinal 1. The test revisits the conflict, checks a missing ID and reopens the project to verify the saved rows are unchanged.

## Compare delivery snapshots

Open [Pair saved cases](#pair-saved-cases) with Ctrl+Shift+P. Choose snapshots A and B and enter the expected case IDs. Select **Compare delivery** or press Ctrl+Shift+Enter. A new tab applies [delivery-v1](project.md#delivery-comparison) to the entire selection, even with a History filter active. It reads saved data and also works in a read-only project.

The heading gives the overall conclusion and counts equal statuses, equal lists and known differences. Use Up and Down to inspect each row. The two panes show source positions, statuses and numbered options side by side. A change highlights the first differing position. When evidence is missing, the affected pane explains why. Unexpected IDs and unidentified rows appear outside the selection.

Run `build/ui/apps/desktop/test_projects deliveryComparison` on a display to try the [seven synthetic cases](../fixtures/delivery-v1/README.md). Set `MAPP_SHOTS` to an existing directory to save `delivery-comparison.png`. Seven statuses agree and six lists agree. For `delivery-07`, the first option changes from `standard` at A position 7 to `express` at B position 2. A missing case, duplicate ID or removed list makes the result **Incomplete** while that change stays visible.

## Compare saved fields

Pin two saved History records with Alt+A and Alt+B. Press Ctrl+Shift+I or choose Compare → Compare saved fields. The dialog uses [HTTP fields v1](http-fields-v1.md) on reviewed positions in the pinned revision, including pins hidden by a History filter.

- Requests and responses are separate. Names ignore ASCII case. Within each name the first reviewed occurrence pairs with the first on the other side, then the second with the second. Values must match exactly, including whitespace. The table shows both original positions. **Not selected** means there is no corresponding reviewed position.
- Every reviewed position starts as **Required**. Missing, removed or unpaired required values make the result incomplete, even when both were removed. Known differences remain visible. **Ignore this field** excludes every repeat of that name in that section from the conclusion. The list below the table records those choices separately. Press Enter on a list item to return to the group, then use **Require this field** to restore it. An empty required selection is incomplete. Choices last only until the dialog closes.
- Select a result and press Ctrl+1 for A or Ctrl+2 for B to open the corresponding [inspector row](#inspect-saved-fields). A side with no position has no link. Escape returns to the same result. The table contains only references and decisions. The inspector shows the permitted saved value or the reason for its absence.

Run `build/ui/apps/desktop/test_desktop fieldComparison` on a display. The synthetic project pairs request occurrence 2 of `x-option` at A position 4 and B position 3. A trailing space changes the result. Ignoring `x-ignore` leaves the required policy removal and the known difference visible.

## Compare preserved bytes

In a trusted saved project, assign two History occurrences with Alt+A and Alt+B. Choose Compare → Compare preserved bytes or press Ctrl+B. This uses the [Preserved bytes v1](preserved-bytes-v1.md) rule and the two pinned records. You can use it independently of Ctrl+Enter. A text comparison can agree even when the approved byte sequences differ.

- The heading shows the saved revision, source ordinals and lengths. In either pane, select a row or press Up or Down to move one byte. Both panes follow the same zero-based offset. Offsets and values are hexadecimal. Text shows printable ASCII, with `Space` for a space and `·` for every other byte outside that range.
- Press F7 or Shift+F7 to go to the next or previous changed range start. Adjacent differences share a range. An unmatched tail starts its own range. Navigation stops at the first and last ranges.
- Page Down and Page Up move between 256-byte pages. Home selects offset zero. End selects the longer input's end. Each pane shows `END` at its exact length, including zero. Later rows on the shorter side show `Past end`. An end marker has no byte value.
- Tab from A to B and then to the read-only text alternative. It gives the selected offset in decimal and hexadecimal, the comparison state and both values. Escape returns to the workspace.

Both [body representations](har-v1.md#body-representation) must include approved original bytes. The dialog explains when either side supplies only exported text, a derived display or no usable body. The longer side can contain at most 1,048,576 bytes. Incomplete comparisons have no selectable byte rows or difference jumps.

Run `build/ui/apps/desktop/test_desktop hexNavigation hexBoundaries fieldRepresentations` on a display. The tests drive the keyboard automatically and remove their temporary project. In the reopened example, two F7 presses reach offsets 7 and 1,048,573 despite matching saved text. Shift+F7 returns to the first change. The last test checks that the inspector and byte view identify the same B occurrence.

## Comparison profiles

Compare two available texts with Ctrl+Enter, then use the tabs above the result. Arrow keys move between tabs when the tab bar has focus. Each view starts from the same two assigned texts. The explanation below the result names the active rule. Changing a slot, source or project clears all four views. The CLI still uses Lines v1.

| View | What to look for |
| --- | --- |
| Ordered lines · Lines v1 | Open the delivery example. Two lines survive and one is deleted. With Ctrl+J, change the optional match from A1→B1 to A2→B1. The required A3→B2 match stays in both alignments. |
| Preserved text v1 | Compare all available UTF-8 bytes. The texts ending in `a\r\n` and `a\n` agree as lines but differ here. The display escapes controls, bidirectional formatting marks, quotes, backslashes, the byte order mark, nonbreaking spaces and Unicode line and paragraph separators. Each LF also starts a new display line. A saved text comparison cannot establish equality of original wire bytes. |
| Distinct values v1 | The delivery texts agree on `express` and `standard`. Sorting removes order. Each value counts once for equality, while the numbers after × show how often it occurred. `standard` occurs twice in A and once in B. Click Ordered lines once to recover the selected alignment and original line numbers. |
| JSON values v1 | Compare `{"x":"ice","y":2}` with `{ "y":2, "x":"\u0069ce" }`. Decoding escapes, sorting object keys and removing formatting give the same result. Array positions still matter. Each container or scalar counts as one value. |

### JSON values v1

Compare two complete, available UTF-8 texts, each containing one JSON value. Key order, JSON whitespace outside strings and equivalent string escapes do not affect equality. Compare decoded strings exactly, without case folding or Unicode normalization. Objects require the same decoded names and recursively equal values. A duplicate name at any depth, including `{"obj":{"a":1,"\u0061":2}}`, makes the comparison unsupported. Arrays require the same length and recursively equal values at each index. Types matter. Missing, `null` and `"null"` are different.

Only integer literals in the inclusive range **−9223372036854775808 to 9223372036854775807** are supported. Compare decimal digits directly. Zero and negative zero agree. Fractional or exponent notation and integers beyond either bound are unsupported, even when both texts contain the same number. An unsupported number on either side leaves the whole comparison unresolved, including when an earlier item differs. No number passes through floating point.

**First difference** shows a read-only path, starting at `$`. Visit objects by decoded key in ascending UTF-8 byte order and arrays by increasing index starting at zero. Visit each child fully before the next. The first missing key or element points to that child. A change of type or scalar value points to the value itself. Keys are quoted and escaped like strings in the comparison panes. The path is for display. Switching tabs clears it. Preserved text still shows the assigned bytes, including original spacing.

| A | B | Expected result |
| --- | --- | --- |
| `9007199254740992` | `9007199254740993` | Different at `$` in either direction |
| `{"a":[1,2],"b":0}` | `{"b":0,"a":[1,2]}` | Agree |
| `{"items":[{"n":[1,2]}]}` | `{"items":[{"n":[2,1]}]}` | Different at `$["items"][0]["n"][0]` |
| `[0,1]` | `[1,9223372036854775808]` | Unsupported number on B, no path or equality verdict |

### Comparison limits and checks

The three additional views accept up to 1 MiB per side. Distinct values uses the [Lines v1](lines-v1.md) token and line-count rules. The JSON root has depth zero. Each input allows depth up to 32 and at most 65,536 values. A limit leaves that view incomplete. Missing input disables profile switching. Empty text is present and has zero lines.

Run the headless `profiles` test and the desktop `test_desktop profiles jsonDifferences` cases on a display. Set `MAPP_SHOTS` to an existing private directory to capture the synthetic comparison views.

## Project comparison tabs

With a committed project open, assign A and B, compare and select a line. Choose **Project → New comparison tab** (Ctrl+Alt+T) to start another comparison at the latest revision. Alternatively, open the notebook (Ctrl+Shift+B) and choose **Open in comparison tab** on a saved result. Changing a comparison in a tab leaves the notebook entry intact.

- Ctrl+Tab cycles through open comparisons. Ctrl+Alt+W closes the active one. Closing the last tab gives you a fresh view of the latest revision. Each project can keep up to 16 tabs.
- Closing a project or window and switching projects save the active tab, source revisions, selected History and line occurrences, assigned slots, completed comparison profiles and pairings, pane proportions and window placement. When another commit has appeared, it opens in an additional tab if there is space. Opening a session-only source temporarily hides the tabs. Committing or recovering a source replaces the active tab.
- The workspace file under `preferences.json.workspaces/` uses the project's stable ID. A renamed file keeps its layout. The file contains numeric references and layout data, never project paths, source content, note text, filter queries or session-only inputs. Portable preferences exclude workspace files.
- If a snapshot is missing, its tab reads **Unavailable** and shows no comparison. Other tabs remain usable. Restoring the matching project copy allows MAPP to retry the reference. If a monitor has disappeared, the window fits the available screen and small displays can scroll the workspace.
- Use **Project → Reset project workspace** (Ctrl+Shift+0, or search for it with Ctrl+K) to return to one fresh tab, default panes and a centered window. An unreadable layout stays untouched until reset. History column settings, commits and notebook snapshots survive the reset.

Run `build/ui/apps/desktop/test_projects comparisonTabs workspaceReset recovery` to check a process restart, sparse occurrence identities, unavailable snapshots, simulated monitor removal, keyboard reset and project separation.

## Project recovery

1. Use Ctrl+Shift+N to create a project at a new local file path. Open the delivery example or a fictional text pair. The title marks this as session only. Review both texts before using Ctrl+Alt+S to commit. Cancel is the default. Save includes both full texts even when filtered. This stores approved content in clear text under policy `desktop-pair-v1`. Use a private folder.
2. Use Ctrl+N for another window. Create a second project with a different file name. Each title bar shows the full project ID. Each window owns its SQLite connection on the UI thread. Large databases can take time to open.
3. Ctrl+Shift+R replaces the active tab with the last committed source. Ctrl+W closes this window's project. Ctrl+Shift+O opens an existing project and restores its [local workspace](#project-comparison-tabs). Unsaved inputs and named views remain session-only.
4. Use trusted [MAPP databases](project.md) only. Opening for editing upgrades supported older databases and refuses unknown versions. Copies keep their ID. Close all windows on the original project before opening a separate copy in this process.

Run `ctest --test-dir build/ui -R '^desktop_projects$' --no-tests=error -V` on a display for cancellation, isolation, marker controls, reopening in a child process and invalid files.

### Interrupted storage

If a commit fails, restore free space or write access. Check the last committed revision before retrying. Keep any unsaved inputs available separately. **Recover last commit** replaces the displayed source, including unsaved edits.

Close the project before renaming its folder. Open it at the new location and check the project ID, revision and selected row. Opening the old path leaves the active project in place. If a synchronization service creates conflicting copies, pause synchronization, preserve both copies and inspect one at a time in a trusted local folder. Copies can have the same ID while containing different revisions. Local writer locks cannot reconcile changes on other machines.

If a backup folder disappears, check the volume and destination before retrying. The dialog keeps the selected revision. Reconnect the volume or choose a new path and validate the saved backup.

Run `ctest --preset core-debug -R '^project$' -V` for the write failure and retry. A test-only SQLite virtual filesystem lets the database grow by 64 KiB before returning `SQLITE_FULL` during a 256 KiB write. The writer and a separate reader must still see only the previous revision. Reopening with normal storage and retrying once must add exactly one revision, including the skipped ordinal and rebuilt indexes.

Run `build/ui/apps/desktop/test_projects movedStorage interruptedBackup` for folder renames, a conflicting copy, a missing backup destination and a short write. The tests use temporary local folders to model these events. They never fill the host disk, disconnect hardware or run a synchronization service.

### Revision backups

1. Choose **Project → Back up revision** and select a committed revision. The preview freezes that revision and its notebook results at selection time. It includes rows hidden by filters, approved original bytes, skipped positions and the eviction count. Inspecting a project read-only also permits backup. Drafts, other revisions, live and event history, clipboard contents, preferences, saved searches, collections, note review states and layouts stay out.
2. Enter a full local path ending in `.mapp-backup`. Check the counts and confirm that you will protect this unencrypted copy. **Save backup** always requires a new file. Keep private backups separate from portable evidence. The application does not track independent copies or delete them with a project.
3. Use **Project → Validate or restore backup** even with no project open. Enter the full path of a trusted backup and choose **Validate**. Check the revision and counts. Escape closes the dialog without restoring. To continue, supply a new local project path ending in `.mapp` or `.db`, acknowledge the private contents and choose **Restore copy**. This uses the validated data held in memory. Validate again to refresh it.
4. Open the new project with Ctrl+Shift+O in another window. The [restored revision](project.md#revision-backup-format) keeps its number, ordinals, notebook result numbers and profile IDs. A fresh project ID keeps the copy independent. The original window, its writer lock and any newer commits stay intact.

Use a private, trusted, local folder outside settings and external synchronization. Both destinations require a filesystem supporting hard links and enough room for temporary files. Backup and validation use the system temporary directory for the clear-text database payload. Publication stages a private file beside the destination and atomically links the completed file under the new name. A short write or existing destination stops publication. The 512 MiB payload limit applies to the SQLite file. Processing is synchronous and large revisions can pause the window.

Run `build/ui/apps/desktop/test_projects revisionBackup interruptedBackup` for the synthetic round trip, integrity checks, occupied paths and a simulated short write. Set `MAPP_SHOTS` to an existing directory to capture `revision-backup.png`.

### When another window or process is editing

Open the same local project with Ctrl+Shift+O. **Cancel** keeps your current project. **Open read-only** displays the committed history and notebook. The title marks the session read-only. You can compare records and use Ctrl+Shift+R to load the latest commit or Ctrl+Alt+T to open it in a new tab. Commit text pair and Save comparison snapshot stay disabled. A read-only session leaves the saved workspace layout untouched. Preferences remain separate local settings.

To edit, close the writer, close the read-only view with Ctrl+W and reopen the project. If the writer stopped unexpectedly, the system releases its [writer lock](project.md#one-local-writer). Leave the database, journal and lock directory in place. Reopen for editing so SQLite can recover the last commit. If the prompt returns, check other MAPP windows and processes before retrying. Never delete a lock to force access.

Run `build/ui/apps/desktop/test_projects secondWriter` to exercise normal close and a process interruption during a third revision. Both paths recover the first two commits.

For the interrupted import check, run `ctest --preset core-debug -R '^import_revision$' -V`. A torn archive leaves the prior commit intact. The next complete archive retains ordinals 1 and 3 and rejects 2. A new three-row candidate builds a different route index. The test requests a stop before saving it, then separately forces a failed write after inserting three records. Reopening must recover revision 2, both retained identities, the single rejection and exactly the original route index. Retrying the complete input creates revision 3.

The desktop test holds a background import while switching from A to B. It releases the worker once in B and, in a separate run, after returning to the same revision of A. Neither completion may reset History, replace the preview or emit a status change. These checks cover cooperative cancellation and transaction rollback. Abrupt process termination and power loss remain untested.

## Storage and retention

Open **Storage guide** in this dialog or in **History → Preferences**. The [storage and deletion guide](storage.md) ships inside the desktop executable. Select a topic with Up or Down, Tab to the text to scroll and press Escape to return. The guide works offline.

Run `QT_QPA_PLATFORM=offscreen build/ui/apps/desktop/test_projects storageGuide` to follow the cleanup example in a fresh temporary profile. The test checks the inventory and confirms that original texts, diagnostics and the backup survive project deletion. It uses local files on one host. It does not exercise a synchronization provider or physical erasure.

Open a project and choose **Project → Storage and retention**. The table shows file sizes in bytes at the time you open it. The SQLite database includes approved revisions, notes and history. SQLite working files can change during use. Shared preferences, workspace layouts, keyboard shortcuts, saved searches, collections, note review states, export receipts and project retention files live in the local configuration folder. The search cache lives in memory. MAPP creates no automatic backups. Independent copies, original archives and exports remain in the folders you chose. The inventory never scans those folders. Read-only sessions can inspect storage and leave the policy unchanged.

Enter a maximum of 1–100,000 rows for future desktop HAR imports or choose **Keep all** (zero), the default. **Preview change** uses the unfiltered rows of the current HAR source. It counts the rows that would be kept and evicted and lists up to twelve affected source ordinals. Editing the limit requires a fresh preview. Cancel leaves the policy alone.

**Apply** saves the limit for this project ID on this installation. The next Large v1 import through Ctrl+L uses [oldest-first eviction](retention.md#history-modes) after approval and before display filters. Lowering the limit never deletes saved revisions or changes open data. Raising it requires importing the source again to recover earlier evictions. Text pairs, live history, command-line imports and the size of the SQLite file are unaffected. This controls the retained row count after import. It does not bound peak memory during parsing.

The local file `preferences.json.retention/<project-id>.json` stores a version and row limit only. Portable preferences exclude it. On a conflicting edit, reopen the dialog. An unreadable policy pauses new desktop HAR imports until the file is repaired.

Run `build/ui/apps/desktop/test_projects storageRetention inaccessibleRetention` to check a synthetic import, canceled and applied previews, a fresh process, separate projects, malformed or inaccessible policy folders and unchanged originals.

## Delete a local project

Open the project for editing and choose **Project → Delete local project**. Check the full path and project ID. **Cancel** is the default. Escape or Cancel before confirmation leaves the project and its settings untouched. To proceed, acknowledge that MAPP cannot undo the deletion and choose **Delete project**. Close other views of this project first. Read-only windows cannot delete a project.

The command removes the local layout, retention policy, saved searches, collections, note review states, export receipts and project preference overrides for this ID. Copies with the same ID share these settings on this installation. The selected database goes last, including its revisions, history and notebook. Closing the view releases its in-memory search index. MAPP keeps no recent-project list. User preferences, keyboard shortcuts, unrelated projects, original inputs, exports and independent copies **including backups** remain. MAPP does not search for copies or guarantee physical erasure.

If cleanup stops, the dialog reports the step and any completed removals. Check access, close other views and choose **Retry**. Cancel stops further work and cannot undo completed steps. Changed or unrecognized files require a new review. Leave SQLite recovery files and writer locks in place. If the final database removal fails after closing, reopen the original file for editing, verify its path and repeat the confirmation.

## Review diagnostics

Choose **File → Review diagnostics** or use Ctrl+K and search for “diagnostics”. Review the complete UTF-8 text before saving. It contains MAPP and Qt versions, the supported project schema, counts for the current source before display filters, and the most recent import failure code since the source opened. Reopen the preview to refresh it. Changing the source closes the dialog.

The counts distinguish invalid, oversized and excluded records from admissions, evictions and retained rows. A failed import leaves the prior source in place. Its counts remain visible alongside the failure code. The possible codes are `text_limit`, `retention_unreadable`, `large_start_failed`, `large_read_failed` and `none`. Paths, project identifiers, original content, notes, settings, log output and exception text stay out of the report.

Enter a full path to a **new .txt file** in a private local folder and choose **Save**. Escape cancels. MAPP never uploads the file. A folder synchronization service may copy it independently. Saving requires a writable folder outside managed settings on a filesystem that supports hard links. MAPP publishes the complete preview under a new name, refusing existing files and links.

Run `build/ui/apps/desktop/test_projects diagnostics` to inject a synthetic loader error with private markers, verify the preview and file match byte for byte, and check cancellation, failed saves and source changes. Set `MAPP_SHOTS` to an existing temporary directory to capture `diagnostics.png`.

## Preferences

Open History → Preferences with Ctrl+, choose User or the open Project, and select a setting. Enter 10–500 for **Visible rows**. Changes remain in a local draft while switching settings and scopes. Reset setting or reset category stages the removal of explicit overrides only in the selected scope. The preview shows stored and effective values before and after, including their sources, even if a reset does not change the effective numeric value. Apply saves all staged changes together, and Cancel or closing the dialog discards them without writing either scope. If preferences changed since the draft was opened, reopen the dialog. The label beside the History filter shows the current effective value and its source, following the [V2 registry](settings.md). Applying a user value updates inheriting windows; applying a project override changes only that project. History column layouts can also be reset here; use the dedicated editor to customize them. Appearance changes apply to all windows. The keymap and project default row setting remain stored preferences.

This is a target count in the History viewport. Rows fit the available height down to a readable minimum. Small windows and large targets can therefore show the same spacing. Enlarge the window vertically to see the difference between targets such as 40 and 80. Scrolling still reaches every matching occurrence. Retention, the 256-row fetch batch and comparison inputs are independent.

The desktop stores only explicit values in a versioned, clear-text `preferences.json` in the application's local Qt configuration directory. Project overrides follow the ID across renames and copies on that installation. They stay local when a project file moves to another computer. A lock and atomic file replacement protect edits. Restart if another process changed the file. Malformed current-version entries are ignored with a warning and edits are disabled until the file is repaired. Ambiguous JSON syntax and unsupported versions use built-ins and remain untouched.

Use an isolated XDG_CONFIG_HOME for Linux tests. The `desktop_preferences` case exercises two open orders, a renamed file, rejected edits, staged edits and resets, Cancel, Apply, isolated category resets, stale drafts, failed writes and restarts. It sizes the History tables directly to check both compact and tall layouts on the same display. To capture the two History regions, set MAPP_SHOTS to an existing temporary directory and run `build/ui/apps/desktop/test_preferences matrix`.

### Search preferences

Open History → Preferences with Ctrl+, and type in **Find**. The standard Find shortcut (Ctrl+F or ⌘F) selects the current query. Search ignores case and matches labels, categories, stable keys and aliases. Try “animations” for **Reduced motion**, “row density” for **Visible rows**, or “keyboard shortcuts” for **Keymap**. Press Return to move to the matching settings, use the arrow keys to select one and Tab to reach its value. Clearing the query restores the earlier selection when it still passes the filters.

Choose **User** or the open **Project**, then a category. **Modified only** shows explicit values in that scope, including staged edits and overrides equal to a default. Inherited user values stay out of modified project results. Each result names the source of the effective value in the selected scope. Resetting a category includes settings hidden by the search. Check the preview before applying changes.

Run `build/ui/apps/desktop/test_preferences search` to check keyboard navigation, selection restoration and filtering. Set `MAPP_SHOTS` to an existing temporary directory to capture the synthetic project view as `preferences.png`.

## Keyboard shortcuts

Choose **History → Keyboard shortcuts** or open the command palette with Ctrl+K and search for “Keyboard shortcuts”. Select a command, Tab to **Shortcut** and press a function key or one key combination with Ctrl, Alt or Meta. **Clear binding** removes the shortcut while keeping the command in its menu. **Apply** updates the open workspace windows. **Cancel** discards every change in the dialog.

Try assigning Ctrl+F to **Open delivery example**. The editor identifies **Filter history** as the other command and blocks Apply. Pick another key, or clear the other command's binding to free Ctrl+F. Window commands reserve their keys even when unavailable. For example, **Close project** is disabled in its menu and disappears from the palette until a project opens. **Zoom in** reserves both Ctrl++ and Ctrl+= by default. **Reset all** followed by **Apply** restores the original shortcuts and aliases.

Menus, the command palette and toolbar actions share each command's current shortcut. Shortcuts in this guide are the defaults. Modal dialogs have their own keyboard controls. Operating system shortcuts and text editing commands can take precedence.

Overrides stay on this installation in `preferences.json.shortcuts.json` beside the preferences file. This separate versioned file stores only command IDs and portable Qt key strings. The `shortcuts.keymap` preference stays independent, and portable exports omit the overrides. Restart after another process changes the file. Invalid, conflicting or unsupported data triggers a warning and leaves the original file untouched.

Run `build/ui/apps/desktop/test_preferences shortcuts` to check assignment, conflict handling, menu and palette availability, restart, reset and recovery. Set `MAPP_SHOTS` to an existing temporary directory to capture `shortcuts.png`.

## Settings schema migration

The first local preferences migration is v1 → v2: the project-only key `project.default_history_rows` becomes `project.history_default_rows`; its inherited default changes from 1000 to 1024 (four fetch batches of 256). All explicit values and their original logical scope are preserved, including an explicit old default of 1000. No inherited values are materialized, no project IDs are changed, and no other setting or project contents are modified. This value is still stored registry metadata, not a new runtime history retention feature.

Opening a valid v1 file validates the entire bounded document before mapping values. The mapped v2 file is saved once under the existing preferences lock using exact original-byte checking and atomic replacement. Reopening v2 is read-only until an explicit edit. Equal input settings produce the same canonical v2 bytes regardless of original member order. Duplicate/ambiguous keys, unexpected legacy or canonical names, invalid values and scopes, noninteger number syntax, malformed or unsupported future schemas are not migrated or partially replaced.

If the migration cannot be saved (for example another process holds the preferences lock, the original changed, or storage is unavailable), the valid previous settings remain available for this session in read-only form; missing history-default rows still inherit the previous 1000 default. The warning explains the pending migration. No later write from that stale instance is enabled automatically. Resolve the storage problem and reopen MAPP to retry; successful migration changes the inherited default to 1024. Cancelled atomic writes leave the prior file in place. A newer unsupported format is retained unchanged rather than downgraded.

The portable file schema is independent of local preferences storage. Portable v1 continues to use the frozen wire key `project.default_history_rows`, translating explicitly to the local v2 canonical name on import; v2 local storage never persists the old key. Export of the canonical setting translates back to the v1 wire key. New-name aliases or mixed duplicate entries in a v1 portable document are rejected rather than silently overriding another entry.

Run `ctest --test-dir build/ui -R '^desktop_preferences_migration$' --no-tests=error -V` to exercise deterministic independent migrations, legacy read-only recovery and retry, unsupported/invalid controls, stale/locked writes, and backward-compatible portable v1 transfer.

## Portable preferences

Choose History → Export selected preferences and a **new** file path. Select User or the open Project and check only the explicitly stored settings to include; inherited values are not silently materialized. The export is separate from the installation's private `preferences.json`. It never overwrites an existing file or creates the local preferences file or its lock. If a transfer is interrupted while writing, an incomplete new export may remain; use a new filename rather than overwriting another file.

On another installation, choose History → Import preferences and open the portable file. Pick the destination (User or the currently open Project when every setting is permitted there). The preview shows every included key, destination scope, stored and effective values before and after, their sources, and explicit-value conflicts. Apply replaces the previewed values together; unrelated settings and other project overrides are unchanged. An existing explicit value is a conflict if it differs from the incoming value. A setting becoming explicit rather than inherited is visible even when its effective value stays the same. Cancel does not change either scope. A stale project, changed preferences or failed storage write prevents Apply; reopen the transfer to generate a fresh preview. A malformed or invalid entry prevents importing the entire file, even if earlier entries are valid.

The portable v1 document is a UTF-8 JSON array such as `["mapp-preferences",1,[["appearance.theme","dark"],["tables.visible_rows",60]]]`. Only deliberately selected, registry-validated values from the six frozen v1 wire keys may be exported or imported. The file is at most 16 KiB and contains no origin project IDs, file paths, captured records, credentials, history, or arbitrary metadata. No inherited values are exported. Destination scope is always chosen at import time; a setting that is not permitted there causes the entire import to be rejected. Theme and high contrast take effect on import. The portable History layout carries stable column identifiers, visibility, widths, pins and sort order.

Run `ctest --test-dir build/ui -R '^desktop_preferences_transfer$' --no-tests=error -V` to exercise the portable preference dialogs, a fresh installation and reopened layouts, conflict preview, cancellation, invalid input and project-scope isolation.

## History column layout

Choose History → Customize history table and select User or the open Project. Set the visible columns, widths, pins and order, and set sort priority 1, 2, and so on (0 means no sort). The source number stays visible and at least one other or unpinned column stays in the scrolling pane. Pinned columns form a leading pane that shares selection and vertical position with History; each pane scrolls horizontally independently when necessary. Move up and Move down change the relative ordering within each pane. Reset layout removes the selected scope's override, revealing the user or built-in layout. Apply commits a complete, validated preference, and Cancel discards it. Layout settings are local and reopen across restarts.

Source, method and status use their approved values. Start time uses the optional separately approved start instant, comparing raw UTC precision; missing starts are last in both sort directions. Duration uses the recorded duration in milliseconds, including observed zero. A local text pair has no HTTP method, status, start time or duration; these columns display missing rather than its internal placeholder values. Sorting uses all selected source ordinals before paging and breaks a complete tie by ascending source ordinal. Ctrl+R explicitly reverses source order while retaining the saved sort preference; toggle it off to return to the configured sort. Named session views retain their filter, order, sort precedence and selected occurrence. Recalling one uses that order only for the session and does not overwrite the saved layout. Use History → Use configured sorting to return to the current preference. Source identity and assigned comparison records are unchanged by layout edits.

## Project lifetime and background imports (MAP-036)

History rows, the route index, selections and named views belong to one
Workspace and its current source revision. Project overrides in local
preferences are keyed by the stable project ID. Project creation uses a
temporary file in the selected folder and removes it if creation fails. The
desktop currently has no persistent recent-search list, shared search index
or general job queue to transfer between projects.

The Large v1 import worker carries a stop token from its Workspace. Replacing
the source, starting a project change, recovering or closing a project, and
closing or destroying the window request cancellation. The file reader checks
the token between bounded 64 KiB blocks; the archive parser checks while it
reads. A canceled import returns no snapshot or saved revision. The worker
passes an immutable result to the UI thread. Before showing it, the Workspace
requires the same project ID, source revision and generation that launched the
job. A late result from project A therefore cannot change project B's history,
preview, status or settings.

The `desktop_projects` acceptance test holds a project A worker just before
returning, opens project B, releases A and checks cancellation plus B's rows,
revision, preview, title, status, project preference and files. The core HAR
test also cancels before reading and during a multi-entry import and requires
`archive.cancelled` with no published snapshot. Run the Qt desktop tests with
`xvfb-run -a ctest --test-dir build/ui -L desktop --output-on-failure` after a
desktop build. Platform results are recorded separately in the PR; the
required core CI jobs do not run Qt desktop tests.
