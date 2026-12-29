# Desktop coverage register

**No desktop workflow has been verified yet.** The current build can describe the Lines v1 profile from a terminal. The table tracks [MAPP's own requirements](../ROADMAP.md#desktop-workflow-coverage). It makes no claim about another product or about speed.

## How to read the results

Each linked MAP requirement identifies the owning issue. Its active claimant or assignee owns the test evidence. Unclaimed work stays unassigned. [@niklasxi](../GOVERNANCE.md) handles release decisions. Platform columns refer to Windows x64, Linux x64 and macOS arm64 respectively.

| User outcome | Requirement and owner issue | Fixture | Pass condition | Windows | Linux | macOS |
| --- | --- | --- | --- | --- | --- | --- |
| Read the line rules from the CLI | [MAP-004](https://github.com/stamp-red/MAPP/issues/4) | Profile | The command succeeds and identifies `lines-v1` and LF or CRLF. | [Verified](#profile-evidence) | [Verified](#profile-evidence) | Untested |
| Locate the same saved cases after a reorder | [MAP-110](https://github.com/stamp-red/MAPP/issues/162) | Seven | All seven IDs pair once and both source positions are visible. | Planned | Planned | Planned |
| Identify a changed list | [MAP-118](https://github.com/stamp-red/MAPP/issues/166) | Seven | Seven statuses agree. Six lists agree. One order change is visible. | Planned | Planned | Planned |
| Recognize an incomplete comparison | [MAP-117](https://github.com/stamp-red/MAPP/issues/165) | Gaps | Each run identifies the missing or ambiguous observation and retains provable differences. | Planned | Planned | Planned |
| Check a project setting | [MAP-120](https://github.com/stamp-red/MAPP/issues/118) | Projects | A uses its own override. B keeps the user preference. Clearing A's override restores that preference. | Planned | Planned | Planned |
| Find modified settings | [MAP-124](https://github.com/stamp-red/MAPP/issues/138) | Projects | Modified-only search identifies the override and shows where the effective value comes from. | Planned | Planned | Planned |
| Reopen a search using the keyboard | [MAP-128](https://github.com/stamp-red/MAPP/issues/128) | Projects | A's saved criteria and scope return after clearing the filter and reopening A. B shows no A results. | Planned | Planned | Planned |
| Protect an open project | [MAP-132](https://github.com/stamp-red/MAPP/issues/146) | Projects | Opening A a second time offers a read-only session and leaves the first writer intact. | Planned | Planned | Planned |
| Restore a backup | [MAP-141](https://github.com/stamp-red/MAPP/issues/123) | Projects | A separate restore shows the saved revision, counts and notes. The open copy is unchanged. | Planned | Planned | Planned |
| Review selected evidence offline | [MAP-146](https://github.com/stamp-red/MAPP/issues/167) | Packet | A recipient can trace each total to the selected rows and see omissions with no source project. | Planned | Planned | Planned |
| Move a bundle to another OS | [MAP-160](https://github.com/stamp-red/MAPP/issues/183) | Packet | The same conclusions and omissions appear on both other platforms. Record each direction separately. | Planned | Planned | Planned |
| Check live proxy availability and settings | [MAP-153](https://github.com/stamp-red/MAPP/issues/114) (inventory only) | Clean install | A released desktop build and reviewed platform results must exist before support can be listed. | Unsupported | Unsupported | Unsupported |

## Reproduction data

- **Profile** uses `mapp profile describe lines-v1` with no input file. Follow the [quickstart](guides/quickstart.md).
- **Seven** is the [seven-case exercise](../ROADMAP.md#desktop-workflow-coverage) for [MAP-101](https://github.com/stamp-red/MAPP/issues/149). Use invented IDs `delivery-01` to `delivery-07`. Reorder the rows and reverse two distinct options in one case.
- **Gaps** varies Seven three times. Drop a case, duplicate one ID, then remove a required field, always starting from the original pair.
- **Projects** uses synthetic A and B. In A only, add a note, a saved filter for `delivery-01` and a row density override. Save a backup before editing the note. Use a user preference distinct from the default and override.
- **Packet** contains just the first two named cases from Seven with a selection manifest. Use a clean recipient workspace. Record Windows → Linux, Windows → macOS, Linux → Windows, Linux → macOS, macOS → Windows and macOS → Linux.
- **Clean install** means an empty application profile. The current build has no desktop or live proxy interface. No live traffic was used.

Only Profile is runnable today. The other descriptions specify future test data.

## Profile evidence

For [build de19323](https://github.com/stamp-red/MAPP/commit/de193239842b7fce7bdf982306236279940a394f), the `describe` CTest case passed on [Windows with MSVC 19.44 and GCC 14.2](https://github.com/stamp-red/MAPP/pull/191) and [Linux with GCC](https://github.com/stamp-red/MAPP/actions/runs/52557237073). It matched the profile identifier and line endings in the command output. macOS testing in [MAP-154](https://github.com/stamp-red/MAPP/issues/115) remains open. This test covers only profile help.

## Updating a cell

Use **Planned** for a future implementation, **Unsupported** for an unavailable capability in the evaluated build, **Untested** for an available path without a result, **Partial** for a demonstrated subset with named gaps and **Verified** for the full recorded pass condition. Record a failed run and its discrepancy explicitly as **Failed**. Never infer a pass from another platform or a closed ticket.

For each result, link a record with the build SHA, OS version and architecture, fixture revision, settings, steps, expected and actual outcomes, evidence, reviewer and known gaps. Keep separate results for keyboard and assistive-technology checks. Recheck after changes to the build or data. Any comparison to another product also needs its exact version and the same test case. [MAP-163](https://github.com/stamp-red/MAPP/issues/187) requires maintainer review before publishing equivalence or performance claims.
