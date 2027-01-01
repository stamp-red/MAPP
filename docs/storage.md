# Storage and deletion

## Find your files

Open a project and choose **Project → Storage and retention**. The inventory shows full paths and file sizes when it opens. A missing file counts as zero bytes. **Unknown** means MAPP could not verify the size.

**Project database** is the file you chose. It keeps committed revisions, history and notebook entries until deletion. Treat it and local settings as private, unencrypted data. Use a protected account and a trusted local folder.

**SQLite working files** can appear beside the database with `-journal`, `-wal` or `-shm` suffixes. Leave these and writer locks in place for recovery. A lock can look like a `.mapp-writer-…` folder on macOS and Linux.

**Search cache** lives in memory until the project closes. Up to 16 undo steps per window can retain earlier search, collection and review values until you close or switch projects.

The **Managed backups** row stays at zero. MAPP creates no automatic revision backups. **External sources** include original inputs and independent exports. MAPP does not scan their folders or keep a recent-project list.

## Local settings

**Shared preferences** shows the exact `preferences.json` path in Qt’s application configuration folder. The file holds explicit user settings and project overrides. **Keyboard shortcuts** use `preferences.json.shortcuts.json` beside it. Both files can be absent on first use.

For each project, look beside the preferences file in the folders below. Each filename is the project ID followed by `.json`.

- **Project workspace** · `preferences.json.workspaces` holds the saved layout and tabs.
- **Project retention** · `preferences.json.retention` stores the row limit.
- **Saved searches** · `preferences.json.searches` keeps query text and filters.
- **Collections** · `preferences.json.collections` keeps names and references.
- **Note reviews** · `preferences.json.reviews` records resolved notes.
- **Export receipts** · `preferences.json.receipts` records local writes.

Settings persist until changed, reset or removed. Copies with the same project ID share project settings on this installation, even after a rename. A database copy alone leaves these settings behind.

## Change retention

An uncommitted text pair is a draft in memory. **Commit text pair** saves both full texts, even if a filter hides one. HAR body text requires separate approval. Local storage approval never grants permission to share.

**Keep all** (zero) is the default for admitted rows. A limit of 1–100,000 keeps the newest rows in future desktop HAR imports for this project. Approval and exclusions happen first. Display filters apply after retention.

In **Storage and retention**, set **Maximum rows** and choose **Preview change**. Check how many current rows would be evicted, oldest first. If you edit the limit, preview it again. Choose **Apply** to save or **Cancel** to discard.

A change leaves open data, saved revisions, text pairs and external files intact. To recover previously evicted rows, raise the limit and import the original again. Visible rows and the project default row setting do not control retention.

## Copy and diagnostics

**Clipboard** · Review the selected History row, notebook fields or selected search text before choosing **Copy**. Omit private fields and check user-written text. Escape cancels the preview. Ordinary editing uses normal system shortcuts.

The system clipboard, its history, other apps and synced devices may keep copied text after you close or delete the project. Check them separately.

**File → Review diagnostics** shows the full report before saving. It includes versions, counts and an import failure code. Paths, source text and notes stay out. Save only to a new private `.txt` file. MAPP does not upload it. The file remains until you remove it.

## Backups and exports

**Project → Back up revision** saves one committed revision with its notebook results, including filtered rows. Protect the unencrypted `.mapp-backup` file. Other revisions, drafts, live and event history, settings and receipts stay out. **Validate or restore backup** creates an independent project with a new ID if you choose **Restore copy**.

Backup and validation can place clear text in the system temporary directory. Files can also be staged beside a destination. An interruption can leave temporary files behind.

**Project → Review export** lets you inspect the exact approved bundle or summary before writing a new file. Both texts start withheld. Check your selections and any commentary. Keep track of destinations yourself.

**Project → Export receipts** shows the device’s write time in UTC, format, revision, byte count and file digest. A digest can confirm guesses about contents. No path is stored. A write can succeed even if saving its receipt fails. Removing a receipt leaves external copies untouched. Delivery and disposal remain unknown.

## Delete a project

Close other views. Open the project for editing and choose **Project → Delete local project**. Verify the path and ID. **Cancel** is the default. To proceed, acknowledge the warning and choose **Delete project**. This cannot be undone.

**Removed** · Project settings for this ID, including workspace, retention, saved searches, collections, note reviews, export receipts and preference overrides. The database goes last, including saved history and notes.

**Kept** · User preferences, keyboard shortcuts, other databases, original inputs, diagnostics, exports, backups and restored copies. Check each separate destination. Deletion cannot guarantee physical erasure.

**If cleanup stops** · Read the list of completed removals. Check access, close other views and choose **Retry**. Cancel stops further steps. Completed removals remain in effect. If a file changed or the database remains after the window closes, reopen the original and review the path again.

## Synced folders

Keep databases, settings, backups and exports outside folders managed by third-party sync or sharing services. A service may upload files, preserve earlier versions or propagate deletions to other devices. Local locks cannot coordinate writers on different machines.

Close the project before moving its folder. If conflicting copies appear, pause synchronization, preserve both copies and inspect one at a time in a trusted local folder. Check the service’s trash, version history and other devices separately.

## Try a safe cleanup

1. In a new private local folder, create two fictional text files. Use **Project → Create project** for a disposable database. Use **File → Open text pair**, then choose **Project → Commit text pair**. Confirm the save.
2. Open **Storage and retention**. Find the database and settings locations. Check **Keep all**. Keep the two original paths separately.
3. Save a revision backup and diagnostics in a separate private folder. Record their names. Reopen the inventory and check which categories remain external.
4. Delete only the disposable project after checking its path and ID. Confirm that the database is gone. Check that the inputs, backup and diagnostics remain, then remove the practice copies yourself.
