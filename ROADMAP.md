# MAPP Roadmap

**Build an open-source C++ alternative to Burp Suite with a live intercepting proxy, HTTP and WebSocket inspection, request and response editing, and reproducible comparisons.**

The proxy is the main entry point for capturing and inspecting live application traffic. MAPP should also make one question unusually easy to answer. **What changed, and how do we know?** A developer should be able to open two saved records, find the difference that matters, see where the comparison is ambiguous, and hand a teammate a small file that reproduces the conclusion offline.

> **Project status** · Early research · [First release scope approved](#first-release-decision)\
> **Starting point** · [The MAPP research question](README.md) at `f0feb35`, two illustrations and the [headless C++ build](docs/toolchain.md)\
> **Implementation language** · C++ for the engine, native desktop application, CLI, verifier and test tools\
> **First release** · A local C++ command-line comparison tool with a public example anyone can verify\
> **Core desktop milestone** · A live HTTP/HTTPS proxy with interception, editing, history and comparison

The first CLI uses C++20, CMake and CTest. Qt 6 Widgets is a candidate for the desktop application. The [reference toolchain](docs/toolchain.md) records the current versions. Effort estimates and performance budgets remain open for review. A milestone closes when its demonstration works on a clean machine and the evidence is available for review.

[Agent workflow](#working-on-github) · [Vision](#what-better-means) · [First demo](#the-first-five-minutes) · [Releases](#release-plan) · [Proxy](#live-intercepting-proxy) · [Intruder](#intruder) · [Desktop coverage](#desktop-workflow-coverage) · [Research](#six-stamp-contracts) · [Design](#desktop-experience) · [Architecture](#architecture) · [Benchmarks](#how-we-measure-progress) · [Open source](#open-source-project) · [Backlog](#first-implementation-backlog) · [Decisions](#decisions-and-risks)

## What better means

The long-term ambition is a workbench people choose even when they already have access to a commercial suite. The first reason to switch should be **a comparison they can explain to someone else**. Speed, accessibility, privacy and open formats should make it worth staying.

Use [HTTP history](https://portswigger.net/burp/documentation/desktop/tools/proxy/http-history), [Logger](https://portswigger.net/burp/documentation/desktop/tools/logger) and [Comparer](https://portswigger.net/burp/documentation/desktop/tools/comparer) as public references for familiar workflows. Measure a task from opening the input to confirming an answer. A similar-looking panel tells us very little about whether the task works better.

| User question | What MAPP should do | How we will judge it |
| --- | --- | --- |
| Where did my rows go? | Separate missing input, rejected rows, retention losses and view filters. | Every row in the test set is accounted for. Clearing a filter brings back exactly the hidden rows. |
| Is this the same response? | Let the reader switch between preserved text and a named comparison profile. | A one-field change leads to the source occurrence and the exact rule that affected it. |
| Which repeated line survived? | Mark pairings that every optimal alignment requires and show alternatives for the rest. | The reader can identify an ambiguous pair without knowing the algorithm. |
| Did the two reports agree? | State the overlap assumption, show the range of answers and give example pairings. | A reader can verify both endpoints and tell when the evidence is insufficient. |
| What will my colleague receive? | Preview the exact exported fields, exclusions, annotations and remaining evidence. | A colleague can reopen a reviewed bundle offline without access to the original project. |
| Can our team adopt it permanently? | Publish the engine, desktop app, CLI, formats, fixtures and migration tools together. | A third party can build, inspect, modify and export a project without an account or paid service. |

### Who gets value first

1. **Application developers** comparing a working release with a changed release using saved, sanitized HTTP examples.
2. **QA and release engineers** checking known behavior against an agreed baseline and explaining differences in code review.
3. **Privacy reviewers** deciding which fields can leave a workspace and what an export still reveals.
4. **Researchers and tool maintainers** testing whether two implementations agree on a declared set of observations.

**The live intercepting proxy is a required part of MAPP through 1.0.** Capture HTTP and HTTPS traffic, pause and edit requests and responses, forward or drop messages, inspect WebSockets and replay selected requests. Saved-file import, offline comparison and portable evidence remain supported alongside live work. A hosted service and cloud AI are outside this release. **The extension ecosystem is deferred** and has no implementation tasks in this backlog.

### The research question becomes a product rule

The [README](README.md) asks when two tools give equivalent results. Start every comparison by pinning five things.

| Item | Example for a release comparison |
| --- | --- |
| Inputs | Two immutable, sanitized snapshots of the same seven named examples |
| Observation | Response status and the ordered values of one application field |
| Correspondence | A unique example ID in both snapshots, with duplicates reported separately |
| Transformations | Preserve ordering and case, normalize line endings, omit a generated timestamp |
| Evidence required | All seven examples present, the selected fields available and the profile version understood |

For this task, two outputs agree if the declared observations agree for every required pair. Change the profile and it becomes a different question. Agreement on seven examples supports a claim about those seven examples. A claim about all inputs needs a separate argument.

## The first five minutes

Ship a built-in exercise called **The missing delivery option**. Use invented data throughout. The exercise should be useful in a release demo, in documentation, in automated tests and to a contributor reading the engine for the first time.

A checkout team has saved two versions of an application response for the same example, `delivery-07`. The left file contains three lines and the right file contains two.

| Before | After |
| --- | --- |
| `standard` | `standard` |
| `standard` | `express` |
| `express` | |

1. Open the two example snapshots. The summary shows one paired example, both responses present and both statuses equal to 200.
2. Select **Compare → Lines**. One occurrence of `standard` disappeared. Either old occurrence could be the one that remains. The link between the two `express` lines is forced.
3. Select **Show another alignment**. The chosen occurrence changes. The count and the forced match stay the same.
4. Switch to a deliberately lossy **Distinct values** profile. Both sides contain the same set. A warning says that this view ignores multiplicity and order. Go back to Lines in one action.
5. Export the approved example with its profile and evidence. Reopen it on another machine. The reviewer can reproduce the answer and see the warning without installing a server.

**The lesson** — An unchanged status, an unchanged set of values and a changed ordered list can all be true. The report should let the reader see why.

The CLI delivers steps 2 and 3 first using two plain text files. The full exercise becomes the acceptance test for the desktop beta.

## Release plan

| Milestone | Outcome | Depends on | Evidence needed to close |
| --- | --- | --- | --- |
| [M0 · Foundation](https://github.com/stamp-red/MAPP/issues/101) · 14 tasks | A public contract and a buildable repository | Maintainer decisions | Review the specification, task graph and coverage register. |
| [M1 · 0.1](https://github.com/stamp-red/MAPP/issues/102) · 11 tasks | Compare two local files and explain ambiguity | M0 | Reproduce the example with native core tests on three platforms. |
| [M2 · 0.2](https://github.com/stamp-red/MAPP/issues/103) · 30 tasks | Capture live HTTP/HTTPS traffic and import saved archives | M1 | Relay fixture traffic, record complete history and reopen the saved capture. |
| [M3 · 0.3](https://github.com/stamp-red/MAPP/issues/104) · 66 tasks | Intercept, edit, replay and vary requests in the desktop workspace | M2 | Forward or drop queued messages, inspect HTTP/2 and WebSockets, run Intruder fixtures and compare responses. |
| [M4 · 0.4](https://github.com/stamp-red/MAPP/issues/105) · 25 tasks | Exchange a reviewed, reproducible evidence bundle | M3 | Verify a reviewed bundle offline on a clean installation. |
| [M5 · 0.5](https://github.com/stamp-red/MAPP/issues/106) · 10 tasks | Compare reports when row identities are incomplete | M1, M4 for integration | Trace each report total to its rows and assumptions. |
| [M6 · 0.6](https://github.com/stamp-red/MAPP/issues/107) · 21 tasks | Verify live proxy, Intruder and comparison workflows across platforms | M3–M5 | Run browser and protocol tests, measure proxy performance and build native packages. |
| [M7 · 0.9](https://github.com/stamp-red/MAPP/issues/108) · 10 tasks | Run a public beta with measured usability and recovery tests | M3–M6 | Test all six cross-platform handoffs and rollback. |
| [M8 · 1.0](https://github.com/stamp-red/MAPP/issues/109) · 11 tasks | Ship a stable file format, upgrade path and supported application | M7 | Publish the verified coverage register, including gaps. |

The milestone summaries, [proxy tasks](#live-intercepting-proxy), [Intruder tasks](#intruder) and [desktop workflow tasks](#desktop-workflow-coverage) form one release plan. [MAP-090] depends on all 197 other tasks through 1.0, directly or through their prerequisites. Ten [later proposals](#after-10) and ten [installed Linux service tasks](#self-hosted-linux-service) stay outside that release. The service has its own acceptance and deployment decision gate. Re-estimate delivery after measuring the first CLI release and desktop prototype.

### M0 · Foundation

**Decision to make** — Can a new contributor reproduce the first result using only public material?

- [x] [MAP-001] Approve the project scope, code license, contribution rules and ownership of the [first release](#first-release-decision).
- [x] [MAP-002] Publish a one-page comparison specification with inputs, allowed operations, tie behavior, missing data and output states. [Lines v1 specification](docs/lines-v1.md)
- [x] [MAP-003] Write the delivery example, an empty-file case, a missing-file case and a text pair with no common lines. Record the expected answers by hand. [Examples and expected alignments](fixtures/lines-v1/README.md)
- [x] [MAP-004] Create a C++20 project with a static comparison library, a CLI and a CTest target. Pin tools and run formatting and tests with MSVC on Windows and GCC on Linux. [Build instructions](docs/toolchain.md)
- [ ] [MAP-025] Build one accessible mock-up of the comparison result. Ask three people which occurrence disappeared and record how they answer.
- [x] [MAP-029] Publish the first decision records covering the C++ standard, library boundaries, dependency management and public evidence strategy. [Decisions 001–004](docs/decisions/README.md)

**Exit demonstration** — A contributor can check out the repository, run one documented test command and explain why the delivery example contains an ambiguous match. No private paper or downloaded sample is required.

### M1 · 0.1 · Explain a difference

Deliver the smallest useful part of MAPP as a CLI. Publish a machine-readable result beside a readable terminal view.

- [x] [MAP-026] Read two UTF-8 files with explicit policies for line endings, final line terminators, empty input and invalid encoding. [Input rules](docs/lines-v1.md#from-bytes-to-lines)
- [x] [MAP-005] Assign each line an occurrence number and preserve its original location in the permitted input. [Result schema and reader rules](docs/lines-v1.md#reading-a-version-1-result)
- [x] [MAP-007] Implement the bounded exact C++ comparison engine and check it against the independent enumerator from MAP-006. Keep their algorithms and build targets separate. [Exhaustive check](docs/lines-v1.md#checking-the-exact-engine)
- [x] [MAP-008] Show the chosen alignment, required pairs, optional pairs and one alternative where a second optimum exists. [Explanation walkthrough](docs/lines-v1.md#explaining-a-match)
- [x] [MAP-009] Put an explicit ceiling on work. Return an incomplete result if an exact decision exceeds the budget. Keep any preview visibly separate. [Limits and cancellation](docs/lines-v1.md#limits-and-cancellation)
- [x] [MAP-010] Publish a versioned JSON result, stable exit behavior and a terminal view that works without color. [Compare files](docs/lines-v1.md#compare-files)
- [ ] [MAP-011] Package a downloadable CLI with the two example files and a five-minute walkthrough.

**Exit demonstration** — The exact engine agrees with independent enumeration on every pair of binary sequences of length 0 through 6. Changing tie-breaking leaves the required pairs unchanged. A missing file never produces an agreement.

### M2 · 0.2 · Make history accountable

Use a documented subset of [HTTP Archive (HAR)](https://webperfwg.org/specs/HAR/Overview.html) as the first interchange format. Publish an example from a fictional application. [Chrome documents a sanitized HAR export](https://developer.chrome.com/docs/devtools/network/reference/) that omits certain sensitive headers. MAPP must still review every field it retains.

- [x] [MAP-012] Publish a field matrix covering retained, transformed, omitted, unavailable and unsupported values. Begin with method, approved route label, status, duration, media type and explicitly approved text. [Field matrix and checkout example](docs/har-v1.md)
- [x] [MAP-014] Stream entries through input limits and a privacy policy before storage or indexing. Keep original files unchanged. [Bounded import](docs/har-v1.md#bounded-import)
- [x] [MAP-031] Preserve source order and occurrence identity. Let timestamp sorting change only the [view](docs/project.md#saved-views).
- [x] [MAP-032] Distinguish an empty response, an absent body, a removed body, an unsupported encoding and a truncated body. [Comparison fixture](fixtures/har-v1/bodies.har)
- [x] [MAP-015] Add a lossless-within-policy snapshot mode and an explicitly bounded oldest-first history mode. Make snapshot mode the default. [History modes](docs/retention.md#history-modes)
- [x] [MAP-033] Explain skipped entries, eviction, retained rows and filtered rows in a single [accounting view](docs/retention.md#accounting-for-a-frozen-history).
- [x] [MAP-017] Offer a local import summary and a [comparison of two explicitly selected records](docs/har-v1.md#compare-saved-records). Keep all URLs inert.

**Exit demonstration** — Forward the local HTTP and HTTPS fixtures through MAPP and reopen their captured history offline. Import a fixture with 100 entries. Reject 4 invalid entries and exclude 6 by policy. In bounded mode evict 15 of the 90 admitted entries. A filter hides 55 of the remaining 75. The view shows 20 and clearing it restores 75. Reopening the snapshot preserves these counts.

### M3 · 0.3 · Make the workbench usable every day

- [x] [MAP-040] Add create, open, close and recover project actions. Start with one active project per window and explicit project identity on every operation. [Project recovery](docs/desktop.md#project-recovery)
- [x] [MAP-018] Prototype a Qt Widgets history table backed by a paged C++ model, a details pane, two comparison slots, saved views and a keyboard command palette. [Keyboard walkthrough](docs/desktop.md)
- [x] [MAP-041] Add a timeline for recorded durations and group results by approved application labels. Explain time units, missing timings and sample counts. [Duration timeline](docs/desktop.md#duration-timeline)
- [x] [MAP-042] Offer preserved text, ordered lines, structured JSON and distinct-value views. Let people inspect the effect of one transformation at a time. [Desktop comparison profiles](docs/desktop.md#comparison-profiles)
- [x] [MAP-043] Add project-local notes, bookmarks, tags and named snapshots. Keep user annotations separate from source observations. [Project notebook](docs/desktop.md#project-notebook)
- [x] [MAP-044] Test project switching, incomplete imports, interrupted writes, stale background jobs and rebuildable indexes. [Recovery checks](docs/desktop.md#project-recovery)
- [x] [MAP-045] Support system appearance, high contrast, zoom, reduced motion and a single-column reading order. [Appearance and reading](docs/desktop.md#appearance-and-reading)

**Exit demonstration** — A user routes the fixture browser through Proxy, edits and forwards a request, edits a response and drops a queued message. They can then compare captured responses, explain an ambiguous match, save a note and reopen the project using only the keyboard. Switching projects removes the prior project’s visible state and connections.

### M4 · 0.4 · Share the smallest useful evidence

- [x] [MAP-020] Define a portable bundle containing approved observations, a profile, a manifest, a result and optional reviewed commentary. [Bundle v1 and independent reader](docs/bundle-v1.md)
- [x] [MAP-057] Build an export preview from the actual candidate output. Show exactly what a recipient gets, including filenames and metadata. [Review an export](docs/desktop.md#review-an-export).
- [x] [MAP-056] Recompute the comparison after redaction. If the conclusion changes, show both conclusions locally and require review of the exported one. [Review a redacted comparison](docs/bundle-v1.md#review-a-redacted-comparison)
- [x] [MAP-055] Support two explicit modes. A reproducible bundle includes sufficient sanitized input. A summary includes a clear limitation when independent recomputation is impossible. [Choose an export mode](docs/bundle-v1.md#choose-an-export-mode)
- [x] [MAP-058] Add an offline verifier that reports missing inputs, unsupported profiles, integrity failures and disagreement with stored results separately. [Verify a frame offline](docs/bundle-v1.md#verify-a-frame-offline)
- [x] [MAP-059] Record local export events and distinguish removing a project entry from removing an external copy. [Inspect export receipts](docs/desktop.md#inspect-export-receipts)
- [x] [MAP-060] Provide a simple accessible HTML reading view with no scripts or remote resources. [Read an offline report](docs/bundle-v1.md#read-an-offline-report)

**Exit demonstration** — A second person verifies a bundle on a fresh machine without access to the project. Removing a necessary input produces an incomplete result. A synthetic value excluded by policy appears nowhere in the candidate export.

### M5 · 0.5 · Compare reports honestly

- [ ] [MAP-062] Specify a small CSV and JSON format for saved application review records. Publish mappings, labels, missing-value behavior and examples.
- [ ] [MAP-063] Pair by unique stable ID where the source guarantees it. Surface duplicate, missing and contradictory identities before computing totals.
- [ ] [MAP-064] Allow users to declare known links, forbidden links and a fixed overlap or range. Record who supplied each assumption in local project metadata.
- [ ] [MAP-065] Test feasibility first. Show minimum and maximum counts with an example pairing for each endpoint.
- [ ] [MAP-066] Distinguish exact sets of possible results from bounds. Label values inside a range as unverified unless their attainability was checked.
- [ ] [MAP-068] Save an assumption change as a new comparison revision. Show how the answer changed and which assumption caused it.

**Exit demonstration** — For a three-row fixture the application shows that 0, 1 and 3 agreements are attainable while 2 is impossible. A contradictory set of required links produces an explanation and no score.

### M6 · 0.6 · Put the same answer in code review

- [ ] [MAP-069] Ship CLI commands for importing approved snapshots, comparing them, verifying evidence and describing a profile.
- [ ] [MAP-071] Publish a minimal CI example that consumes local build artifacts and returns a small, sanitized result.
- [ ] [MAP-070] Let teams define required observations for a release. Treat an incomplete required observation as a separate outcome that needs review.
- [ ] [MAP-072] Add a baseline review flow. Store the old and new profile versions, the reason for the change and a before/after result.
- [ ] [MAP-073] Support declarative format mappings and saved views with validation, size limits and a documented compatibility policy.
- [ ] [MAP-074] Test identical inputs through the CLI, desktop and CI paths. Compare the canonical result independently of presentation.

**Exit demonstration** — A maintainer can reproduce a CI difference locally using the same evidence bundle. A missing baseline cannot silently create or approve its own replacement.

### M7 · 0.9 · Public beta

- [ ] [MAP-078] Invite developers, QA engineers and accessibility reviewers to complete the same scripted tasks with synthetic material.
- [ ] [MAP-079] Publish task timings, incorrect interpretations, resource usage and failed cases. Document machine configuration and every excluded run.
- [ ] [MAP-080] Exercise upgrades from each supported preview, canceled migrations, full disks, corrupted indexes, invalid bundles and interrupted exports.
- [ ] [MAP-077] Build and test Windows, Linux and macOS packages on their respective systems. Publish exactly which versions were tested.
- [ ] [MAP-081] Freeze the proposed 1.0 schemas for one release candidate cycle. Ask an independent contributor to implement a minimal result reader from the written specification.
- [ ] [MAP-082] Triage every report of data loss, unintended disclosure, false agreement or project mixing before promoting a build.

**Exit demonstration** — An independent reader reproduces the public examples. A beta user upgrades a copy of an earlier project, verifies the outcome and restores the original successfully.

### M8 · 1.0 · Stable workbench

- [ ] [MAP-090] Publish the application, source, reproducible examples, supported platform matrix, release checksums and dependency inventory.
- [ ] [MAP-083] Version the project schema, comparison profiles, bundle format and CLI contract independently. Publish the exact compatibility guarantees.
- [ ] [MAP-084] Ship offline help, a migration guide, a recovery guide, a privacy guide and short tutorials for each primary user group.
- [ ] [MAP-085] Publish benchmark results, known limitations, open correctness questions and a maintenance policy.
- [ ] [MAP-089] Run the [release checklist](#release-checklist) against a clean installation and an upgraded project.

**Exit demonstration** — Two independent users can go from saved files to a verified review on different supported systems. Both can explain the conclusion, the omitted fields and the remaining uncertainty.

## Self-hosted Linux service

The installed service is a separate infrastructure release track, not part of the workbench 1.0 gate [MAP-090]. It hosts the existing proxy core for explicitly configured, authenticated and authorized remote clients. The local listener and desktop proxy remain governed by their existing tasks. [MAP-214] is a separate maintainer decision: passing controlled tests, merging implementation PRs, or publishing this roadmap does not authorize deployment to an organization network.

Every S1 task uses synthetic traffic and owned endpoints in an isolated test environment. The proposed tasks become claimable only after this roadmap and catalog are reviewed, merged, published as issues through the normal workflow, and linked here. Each feature keeps the same serialized claim, independent review, exact-head CI and protected merge requirements. The service gate never weakens the workbench release or its branch protections. [Architecture follow-on requirements](docs/proxy-architecture.md#explicit-follow-on-acceptance-tasks) give the full security boundary.

### S1 · Installed Linux service gate

- [x] [MAP-205] **S1** · Package the existing proxy as an unprivileged systemd service. Verify a checksum-identified installed artifact, unit and dependencies on a clean VM without build tools. Test install, start, stop, bounded drain, upgrade, failed migration or low-disk rollback, and uninstall while preserving project data, ACLs and trust; a data listener never auto-starts after install or recovery.
- [x] [MAP-206] **S1** · Put versioned administration on a restricted Unix socket, separate from the data port. Derive caller identity from `SO_PEERCRED`, deny unauthorized callers, make command IDs idempotent, and report subscription cursor gaps without raw data.
- [x] [MAP-207] **S1** · Persist project owner, reader, editor, operator and replay grants with an exclusive cross-process writer lease. Test cross-project denial, active revocation, bounded queued-raw views, duplicate IDs and stale generation callbacks. [Installed and native acceptance](docs/verification/map207-project-acl.md)
- [x] [MAP-208] **S1** · Own private service projects and trust paths with reviewed modes and explicit service-owned retention. Reject unsafe ownership and symlinks, remove temporary spools after stop and crash, and test expiry and authorized purge without touching another project or user sources. Prove synthetic secrets are absent from saved projects, logs, diagnostics, backups and exports. [Installed and native acceptance](docs/verification/map208-service-retention.md)
- [x] [MAP-209] **S1** · Enroll remote proxy clients only through authenticated project-scoped administration, then require a verified proxy-server certificate and project-bound client mTLS. Keep client private keys client-side and inbound trust distinct from the inspection CA; reject unauthorized enrollment, bad, expired, revoked and wrong-project identities before origin access. Close active sessions on revocation and preserve the revocation across restart and upgrade or rollback. [Controlled client admission](docs/guides/linux-service.md#project-bound-client-certificates-map-209-controlled-gate)
- [ ] [MAP-210] **S1** · Authorize the final remote destination by principal, project, scheme, host, port and resolved address before forwarding. Missing grants default to deny. Recheck edited and replayed targets, reject changed DNS or opaque CONNECT claims that cannot be enforced, and fail closed on non-loopback Start or import without valid identity and policy.
- [x] [MAP-211] **S1** · Enforce published total and per-project limits for connections, streams, queues, body capture, spools and timeouts. Saturate two projects and clients without silent forwarding, capture loss, cross-project leakage, stuck queues or orphan resources. [Limits and measurements](docs/guides/linux-service.md#resource-limits-and-measurements)
- [ ] [MAP-212] **S1** · Recover after a forced service crash or failed upgrade with no automatic listener, one stable incomplete history row, reconciled leases and spools, and no stale callback writes. Distinguish local daemon health, admin readiness and project listener state; inject storage and trust failure and expose typed redacted diagnostics without credentials, body markers or machine-local paths.
- [ ] [MAP-213] **S1** · On a clean VM, use the checksum-identified installed Linux package, not a source build, to send HTTP and HTTPS through a separately configured authorized remote client to an owned application. Have an operator replay enrollment, scope, revocation, retention, status, upgrade and recovery instructions. Verify origin bytes, client result, paired history, offline reopen, denial, streaming, cancellation and lifecycle; record Linux and Windows results and unsupported protocols separately.
- [ ] [MAP-214] **S1** · Have a maintainer review the exact installed build, provenance, ACL and trust setup, operator-replayed enrollment and revocation, retention and purge, health, resource, upgrade and recovery evidence, independent review and required CI. Record the named deployment target and authorized scope, or defer it with unmet criteria.

**Service exit demonstration** — On a clean Linux VM using the reviewed installed package, an explicitly enrolled remote client with valid project-bound mTLS reaches only an approved owned HTTP/HTTPS origin. The recorded bytes, paired project history, offline reopen, durable revocation, retention and purge, resource limits, local health, stop, crash recovery and upgrade rollback pass independently reviewed acceptance. A maintainer then records a separate named deployment authorization or explicit deferral under [MAP-214]; no test or merge silently enables a non-loopback listener.

## Live intercepting proxy

**Proxy is a first-class MAPP tool and a release requirement.** The 0.1 comparison CLI remains an initial deliverable. M2 adds the network engine and live capture, M3 adds interactive desktop workflows, and M4–M6 integrate privacy checks, cross-platform verification and documentation.

Use [Burp Proxy](https://portswigger.net/burp/documentation/desktop/tools/proxy), its [interception controls](https://portswigger.net/burp/documentation/desktop/tools/proxy/intercept-messages) and [proxy settings](https://portswigger.net/burp/documentation/desktop/settings/tools/proxy) as workflow references. MAPP needs bidirectional inspection, message editing, queue controls, protocol support and usable connection settings. Feature names alone do not satisfy the acceptance tests.

The default listener uses loopback. A user can configure another address and port for their clients. HTTPS inspection uses an explicitly trusted local CA and established TLS libraries, with origin certificate verification and per-host passthrough. This is normal TLS termination at a configured proxy. MAPP does not need new cryptography. Imported files, saved snapshots and received evidence remain readable with the proxy stopped and networking unavailable.

| User workflow | Required behavior | Tasks |
| --- | --- | --- |
| Connect a browser or client | Show the listener address, browser profile, trust setup and connection result. | [MAP-177] · [MAP-180] · [MAP-181] · [MAP-188] |
| Inspect live HTTP and HTTPS | Capture paired requests and responses with source, protocol, timestamps and body availability. | [MAP-178] · [MAP-179] · [MAP-182] · [MAP-183] |
| Pause and change an exchange | Toggle interception, select queued messages, edit either direction, forward or drop, and inspect original and sent revisions. | [MAP-184] · [MAP-185] · [MAP-186] · [MAP-187] |
| Work with modern application traffic | Keep concurrent HTTP/2 streams independent, inspect WebSocket conversations and stream server-sent events. | [MAP-183] · [MAP-189] · [MAP-190] |
| Configure connections and repeatable edits | Configure scope, upstream routing and credentials, client certificates, match-and-replace rules and startup state. | [MAP-191] · [MAP-192] · [MAP-194] |
| Revisit a captured request | Open a manual replay editor, change the request, send it and compare the linked new response. | [MAP-193] |
| Share evidence and close the project | Freeze approved history, verify the exported comparison offline and stop all project connections. | [MAP-195] · [MAP-196] · [MAP-198] |

### Proxy implementation backlog

Every task below receives an `area:proxy` label, a kind, priority, availability state and native sub-issue relationship to its release parent. Prerequisites and concrete acceptance tests live in the [task catalog](.github/roadmap.tsv). All 24 tasks are required before the beta package gate [MAP-077], and consequently before 1.0.

The self-hosted Linux service has a [separate S1 acceptance and deployment gate](#self-hosted-linux-service). The 24 local proxy tasks do not certify inbound proxy-client authentication, per-project and destination authorization, a headless admin API, or the installed Linux service. [MAP-175's architecture contract](docs/proxy-architecture.md#explicit-follow-on-acceptance-tasks) requires tracked acceptance and controlled fixture evidence before enabling a non-loopback service listener or claiming service support. Completing the desktop beta gate alone does not certify that deployment.

#### Contract and fixtures

- [x] [MAP-175] **M0** · Design the C++20 proxy as a core product component. Evaluate maintained HTTP, TLS and HTTP/2 libraries, define client and upstream connection ownership, and separate network operations from comparison and storage. [Architecture decision](docs/proxy-architecture.md)
- [x] [MAP-176] **M0** · Build the synthetic origin, test client and project-isolated fixtures used by every proxy task. Include uploads, cookies, repeated fields, binary bodies, streaming events and controlled disconnects. [Offline fixture](fixtures/proxy-v1/README.md)

#### Transport and live capture

- [x] [MAP-177] **M2** · Implement configurable listeners, active connection counts, per-project ownership, graceful stop and emergency stop. Surface the effective bind address and port. [Listener platform evidence](docs/proxy-listener.md)
- [x] [MAP-178] **M2** · Implement bidirectional HTTP/1.1 forwarding with correct authority handling, message boundaries and hop-by-hop fields. Preserve duplicate field values where the protocol permits them.
- [x] [MAP-179] **M2** · Add CONNECT tunneling and explicit host-based TLS passthrough. Distinguish tunnel metadata from readable HTTP history. [CONNECT evidence](docs/proxy-connect.md)
- [x] [MAP-180] **M2** · Implement local CA lifecycle and explicit trust installation and removal instructions for supported systems and browsers. Use established TLS libraries and supported trust mechanisms.
- [x] [MAP-181] **M2** · Add HTTPS termination for configured clients, origin TLS verification, SNI, connection diagnostics and explicit private test trust stores. Report clients that do not accept local trust without bypassing their protections.
- [x] [MAP-182] **M2** · Feed live HTTP and HTTPS exchanges into the shared history model. Retain original and transmitted revisions separately, account for dropped or incomplete messages, and mark omitted body ranges.
- [x] [MAP-183] **M2** · Support incremental transfer, binary content, content-encoding metadata and bounded capture for long-running streams. Distinguish a display or capture limit from a network transfer failure. [Streaming contract](docs/proxy-streaming.md)

#### Interception and desktop integration

- [x] [MAP-184] **M3** · Add project scope and separate routing, capture and interception rules with an effective-rule preview. Keep passthrough and capture exclusions visible. [Scope contract](docs/proxy-scope.md)
- [x] [MAP-185] **M3** · Build the interception queue with on/off state, selected and bulk forward/drop actions, cancellation and a documented timeout policy. Changing interception state explains what happens to queued messages. [Interception contract](docs/proxy-interception.md)
- [x] [MAP-186] **M3** · Provide raw, structured field and byte editors for intercepted messages with revert, validation and a before/after diff. Keep source bytes and the sent representation distinguishable. [Local HTTP/HTTPS acceptance](docs/proxy-interception.md#scoped-editing-map-186)
- [x] [MAP-187] **M3** · Add a first-class Proxy tab with Intercept, HTTP history, WebSocket history and Settings views. Use STAMP typography and restrained monochrome controls with explicit state labels. [Desktop workflow](docs/proxy-product-demo.md#native-proxy-workspace-map-187)
- [x] [MAP-188] **M3** · Provide an Open browser workflow using a dedicated supported browser profile, plus external browser and client setup. Document per-browser trust differences and profile cleanup. [Client setup and acceptance](docs/proxy-clients.md)
- [x] [MAP-189] **M3** · Integrate a maintained HTTP/2 library and ordinary ALPN negotiation. Preserve stream identity in history and make editing and cancellation work per stream. [Controlled HTTP/2 contract](docs/proxy-http2.md)
- [x] [MAP-190] **M3** · Add ws and wss relay, live conversation history and message interception. Retain direction, connection, message order, original and transmitted content, and transport limitations.
- [x] [MAP-191] **M3** · Add per-project upstream routing, DNS overrides, timeouts, upstream authentication and client certificate selection using established libraries and platform credential storage. [Upstream contract](docs/proxy-upstream.md)
- [x] [MAP-192] **M3** · Provide project-local match-and-replace rules for requests, responses and WebSocket messages with explicit scope, validation, preview and undoable configuration. [Local rules and acceptance](docs/proxy-match-replace.md)
- [x] [MAP-193] **M3** · Connect Proxy history to a manual request editor with send, cancel, protocol selection and response comparison. Preserve the selected cookies and headers and make repeat submissions deliberate. [Local replay acceptance](docs/proxy-replay.md)
- [ ] [MAP-194] **M3** · Integrate proxy controls with the settings registry. Show stopped, forwarding and intercepting states, define startup defaults and preserve an actionable recovery path for invalid settings.

#### Verification and distribution readiness

- [ ] [MAP-195] **M4** · Extend privacy and project lifecycle tests through live connections, temporary bodies and edits. Keep capture redaction separate from transmitted content and verify explicit shutdown and trust-removal documentation.
- [ ] [MAP-196] **M6** · Run installed-build proxy acceptance tests on Windows x64, macOS arm64 and Linux x64. Exercise dedicated and external browser setup, live history, editing, replay and offline handoff.
- [ ] [MAP-197] **M6** · Add repeatable proxy benchmarks and recovery tests for connection limits, disk pressure, queue pressure and interrupted network transfers.
- [ ] [MAP-198] **M6** · Document Proxy setup and daily use, listener and interception settings, upstream routing, certificate lifecycle and troubleshooting. Cover live operation and offline review as separate supported workflows.

### Proxy acceptance walkthrough

1. Open a clean project and start its listener. Connect the fixture browser using the documented proxy and certificate settings.
2. Browse the local test application over HTTP and HTTPS. Confirm the origin receives each exchange and History records the expected pair.
3. Enable interception, edit a request and forward it. Edit its response before delivery. Drop a second request and confirm it never reaches the origin.
4. Exercise simultaneous HTTP/2 streams, a WebSocket conversation and a streaming response. Pause one message while unrelated traffic continues.
5. Apply a scoped replacement rule and send a selected request from the manual replay editor. Confirm the changed and original revisions remain separately inspectable.
6. Stop the proxy, save the selected observations, and reproduce their comparison from a reviewed evidence bundle with networking disabled.
7. Repeat on Windows x64, macOS arm64 and Linux x64. Record actual browser, OS, protocol and library versions, performance results and any unsupported case.

The proxy protocol matrix must explicitly report unimplemented transports such as HTTP/3. Keep these limitations visible when assessing product parity. The extension ecosystem remains deferred.

## Intruder

**Intruder is the workbench for automated request variations.** Send a request from Proxy, History or Replay, mark payload positions, choose values and a combination strategy, preview the generated requests, then start a run. Keep Replay for deliberate manual edits and resends. Use [Burp Intruder](https://portswigger.net/burp/documentation/desktop/tools/intruder) as a workflow reference.

The native engine shares the existing HTTP transport and project lifecycle. The desktop workspace exposes request positions, payloads, run options and results. The first release supports supplied value lists, numeric ranges and ordered text encodings, with one-position-at-a-time, shared-value, paired-list and Cartesian-product combinations. A preview shows exact substitutions and total request count before sending. This plan covers HTTP/1.1 and HTTP/2 requests.

Results retain the request revision, payload values, response status, size, duration, transport outcome and bounded response matches or extractions. Users can sort, filter, inspect a response, send an individual case to Replay, or compare it against a baseline. Concurrency, request rate, timeouts, redirects and retries are explicit run settings. Pausing stops new dispatches while in-flight exchanges finish. Cancel and project close terminate pending work with visible outcomes. Opening a saved run never starts network traffic.

### Intruder implementation backlog

These six tasks use the `area:intruder` label. The catalog records their prerequisites and acceptance tests. All are required by the beta package gate [MAP-077] and the 1.0 release gate.

- [ ] [MAP-199] **M3** · Specify immutable request templates, payload positions, combination strategies, run states and result identities. Define exact fixture requests for each strategy and checked request-count calculation.
- [ ] [MAP-200] **M3** · Implement payload selection and generation with supplied lists, numeric ranges and ordered encoding steps. Preview generated bytes, preserve the original request and reject invalid or overlapping positions.
- [ ] [MAP-201] **M3** · Implement the project-owned run engine using shared HTTP transport. Support concurrency and rate controls, timeouts, explicit redirect and retry policies, pause, resume, cancel and project shutdown.
- [ ] [MAP-202] **M3** · Build the Intruder tab with Positions, Payloads, Options and Results views. Connect Send to Intruder from Proxy, History and Replay, then link each result to inspection, Replay and Compare.
- [ ] [MAP-203] **M4** · Save run configuration and results with stable request identities and capture availability. Review selected results for export and reopen them offline with their payload provenance and limits.
- [ ] [MAP-204] **M6** · Verify installed Intruder workflows on Windows, macOS and Linux. Publish a first-run walkthrough, supported protocol matrix and measured cancellation, rate and resource behavior.

### Intruder acceptance walkthrough

1. Capture the local fixture request and send a copy to Intruder. Keep the original exchange available.
2. Select two positions and lists of two and three synthetic values. Preview all six Cartesian-product requests and verify the other combination strategies against their declared counts and order.
3. Run against the fixture with visible rate and concurrency limits. Pause and resume, cancel another run, and verify pending, completed, failed and canceled counts against the origin log.
4. Sort and filter results by status, size, duration and a literal response match. Inspect a result, resend it deliberately in Replay and compare its response to the baseline.
5. Save and reopen the run with networking disabled. Export a reviewed selection and reproduce its comparisons on another supported platform without sending requests.

## Desktop workflow coverage

[Archives](#saved-archives-and-case-identity) · [Inspector](#inspection-and-comparison) · [Settings](#settings-and-preferences) · [Search](#search-and-filters) · [Workspace](#workspace-and-review-notes) · [Recovery](#privacy-backups-and-recovery) · [Reports](#evidence-exports-and-reports) · [CLI and CI](#command-line-and-continuous-integration) · [Packages](#native-packages-and-compatibility) · [Agent review](#agent-delivery-and-review) · [Coverage](#coverage-migration-and-release-claims)

Measure parity one user task at a time. A task passes when a reader can reproduce the expected outcome on a named build and platform. Matching a menu name or closing an issue is insufficient. These tests cover saved-data workflows and complement the [live proxy acceptance test](#live-intercepting-proxy). Publish product parity claims only for workflows that have been implemented and verified.

Use **The missing delivery option** above for the single-record exercise. Use a separate **seven-case release comparison** for the whole workspace. In that fixture the changed list has the same members in a different order. A comparison that treats each list as an unordered set would miss the change.

| Exercise | Required result | Evidence | Acceptance tasks |
| --- | --- | --- | --- |
| Open both saved archives in a clean project | Pair `delivery-01` through `delivery-07` by approved case ID, even after reordering the input rows. | The pairing view lists both source positions for every case. | [MAP-101] · [MAP-110] |
| Compare status and the ordered delivery options | Seven statuses agree. Six lists agree. One list changed order. | The same profile revision produces the same result in the desktop app, CLI and CI. | [MAP-118] · [MAP-150] |
| Remove a case, duplicate an ID or omit a required field in separate runs | Each run is incomplete. Preserve differences that can still be established. | A reader can see which observations are unavailable and why. | [MAP-117] · [MAP-150] |
| Switch projects, restore a backup and clear a saved filter | Keep settings and notes in their proper scope. Recover the selected revision and its original counts. | Repeat with keyboard navigation and a second read-only window. | [MAP-120] · [MAP-132] · [MAP-141] |
| Share a selection with a colleague | Reproduce the result offline using the reviewed bundle alone. | The recipient can trace each total to the included records and identify omissions. | [MAP-146] · [MAP-149] |
| Exchange bundles across platforms | Test Windows x64, Linux x64 and macOS arm64 as both senders and recipients. | Record all six directed handoffs, including any unsupported combination. | [MAP-160] · [MAP-174] |

Record the reference version, test data, platforms, expected result and observed result for each workflow. Distinguish **planned**, **untested**, **partial**, **verified** and **unsupported**. Only publish a comparison for the exact versions and cases tested. The milestone beside each task identifies its release parent.

### Saved archives and case identity

- [x] [MAP-101] **M2** · Create two saved delivery snapshots with seven named cases, a versioned field selection and [independently reviewed expected answers](fixtures/delivery-v1/README.md).
- [x] [MAP-102] **M2** · Exercise importer compatibility with optional page references, vendor fields and reordered JSON members in [saved files](docs/har-v1.md#exporter-layouts).
- [x] [MAP-103] **M2** · Separate whole-file rejection from recoverable entry exclusions and offer a [corrected-file retry](docs/project.md#importing-a-corrected-file) as a new revision.
- [x] [MAP-104] **M2** · Keep the [selected example ID](docs/har-v1.md#approved-case-ids) separate from the source ordinal and record its originating field and import policy version.
- [x] [MAP-105] **M2** · Preserve per-side field names, value occurrences, source positions and absence reasons for [permitted request and response data](docs/har-v1.md#selected-saved-fields).
- [x] [MAP-106] **M2** · Record whether [approved content](docs/har-v1.md#body-representation) came from preserved bytes, exported text or a derived display transformation.
- [x] [MAP-107] **M2** · Store original timing precision, offset and phase availability alongside a [normalized local timeline](docs/har-v1.md#approved-timing) for saved entries.
- [x] [MAP-108] **M2** · Implement a [versioned comparison](docs/http-fields-v1.md) for selected saved fields with explicit name matching, value ordering and missing-value rules.
- [x] [MAP-109] **M2** · Compare [approved byte sequences](docs/preserved-bytes-v1.md) by offset and expose changed spans, length differences and unavailable ranges without inferring original wire data.
- [x] [MAP-110] **M2** · Build a [deterministic one-to-one pairing table](docs/project.md#pairing-saved-cases) for named cases with separate missing, duplicate and unexpected groups.
- [x] [MAP-167] **M2** · Define an [offline transcript format](docs/events-v1.md) for saved WebSocket and server-sent event observations from the sample application. Apply the same approved field policy as the archive importer.

### Inspection and comparison

- [x] [MAP-111] **M3** · Add a [read-only inspector](docs/desktop.md#inspect-saved-fields) that connects each displayed value or omission to the approved occurrence and its transformation history.
- [x] [MAP-112] **M3** · Show preserved bytes in [paged hexadecimal and text columns](docs/desktop.md#compare-preserved-bytes) with synchronized selection and explicit end-of-input markers.
- [x] [MAP-113] **M3** · Provide an [HTTP field comparison table](docs/desktop.md#compare-saved-fields) with the effective matching rules and a link from each result to the corresponding inspector row.
- [x] [MAP-114] **M3** · Define the supported numeric range and object and array equality rules, then expose the first divergent value path or precision limitation. [JSON values v1](docs/desktop.md#json-values-v1)
- [x] [MAP-115] **M3** · Add a phase breakdown for each saved exchange with a shared time scale and a tabular alternative. [Shared time axis](docs/desktop.md#shared-time-axis)
- [x] [MAP-116] **M3** · Pin profile versions and normalized options per input representation, and explain incompatible profile choices before comparison. [Pinned comparison profiles](docs/project.md#pinned-comparison-profiles)
- [x] [MAP-117] **M3** · Show all expected case IDs side by side, including gaps and conflicts, and let readers inspect them without altering either snapshot. [Pair saved cases](docs/desktop.md#pair-saved-cases)
- [x] [MAP-118] **M4** · Compute a versioned result for the whole named selection and expose each case, required observation, omission and aggregate conclusion in the desktop workspace. [Compare delivery snapshots](docs/desktop.md#compare-delivery-snapshots)
- [x] [MAP-168] **M3** · Group approved event transcripts by conversation and direction. Keep their contents inert and provide a keyboard-accessible chronological view. [Event conversations](docs/desktop.md#event-conversations)
- [x] [MAP-169] **M3** · Provide bounded, read-only formatting, folding and path navigation for local structured documents with precise reasons for fallback. [Inspect a document](docs/desktop.md#inspect-a-document)
- [x] [MAP-170] **M3** · Provide a local scratch view of approved excerpts with explicit character encoding and line-ending choices. Preserve original bytes and label derived views. [Inspect text representations](docs/desktop.md#inspect-text-representations)

### Settings and preferences

- [x] [MAP-119] **M3** · Define a versioned registry for appearance, shortcuts, table layouts and project defaults with explicit user and project scopes. [Headless registry and validation](docs/settings.md)
- [x] [MAP-120] **M3** · Resolve built-in defaults, user preferences and permitted project overrides independently for each open project. [Preferences](docs/desktop.md#preferences)
- [x] [MAP-121] **M3** · Add staged edits with Apply and Cancel, plus a preview of the effective changes when restoring one setting or a whole category.
- [x] [MAP-122] **M3** · Export selected preferences as versioned data and show per-key differences, conflicts and destination scope before applying an import. [Portable preferences](docs/desktop.md#portable-preferences)
- [x] [MAP-123] **M3** · Provide a deterministic migration for the first settings schema change with recovery tests for interrupted writes and newer schemas. [Preferences migration](docs/desktop.md#settings-schema-migration)
- [x] [MAP-124] **M3** · Build a searchable settings window with category navigation, scope filters, modified-only results and a visible source for each effective value. [Search preferences](docs/desktop.md#search-preferences)

### Search and filters

- [x] [MAP-125] **M3** · Build a project-local text index over permitted saved observations, labels and annotations with incremental updates and a rebuild operation. [Project text index](docs/project.md#project-text-index)
- [x] [MAP-126] **M3** · Add cancellable literal search with explicit selection, snapshot and project scopes, case options, result counts and a visible incomplete state. [Search text](docs/desktop.md#search-text)
- [x] [MAP-127] **M3** · Provide a keyboard-accessible filter builder with grouped all-or-any conditions, exclusions, inclusive ranges and explicit handling of unavailable values. [Build a history filter](docs/desktop.md#build-a-history-filter)
- [x] [MAP-128] **M3** · Let users name, rename, duplicate and delete project searches while retaining their criteria, scope and snapshot selection independently of result rows. [Saved searches](docs/desktop.md#saved-searches)
- [x] [MAP-129] **M3** · Add keyboard navigation between hits, jump directly to an approved record or note, and support returning to the same search. [Navigate search results](docs/desktop.md#navigate-search-results)

### Workspace and review notes

- [x] [MAP-130] **M3** · Let users choose history columns and persistent multi-column sorting with deterministic tie handling and a reset to the default layout.
- [x] [MAP-131] **M3** · Restore project-specific tabs, pane proportions, selected occurrences and window placement with a keyboard-accessible reset.
- [x] [MAP-215] **M3** · Restore the completed comparison and selected pairing when reopening a project after switching profiles. [Reproduction and expected result in #372](https://github.com/stamp-red/MAPP/issues/372)
- [x] [MAP-132] **M3** · Detect a second writer, offer a read-only session and describe how to recover from an abandoned project lock.
- [x] [MAP-133] **M3** · Use a shared command registry for menus, shortcuts and the command palette with contextual availability and conflict resolution. [Keyboard shortcuts](docs/desktop.md#keyboard-shortcuts)
- [x] [MAP-134] **M4** · Build project-local collections of references to observations, comparison revisions and notes with ordering and clear handling of unavailable sources. [Collections](docs/desktop.md#collections)
- [x] [MAP-135] **M4** · Provide a notebook review queue with open and resolved states, links to cited occurrences and a separate indication of outdated evidence. [Review notes](docs/desktop.md#review-notes)
- [x] [MAP-136] **M4** · Add project-scoped undo and redo for reversible organizational edits with action names in the menu and no changes to immutable observations. [Undo and redo project edits](docs/desktop.md#undo-and-redo-project-edits)

### Privacy, backups and recovery

- [x] [MAP-137] **M3** · Show what MAPP stores, where it lives and how much space each category uses. Preview a retention change before applying it. [Storage and retention](docs/desktop.md#storage-and-retention)
- [x] [MAP-138] **M3** · Add confirmation, cancellation and retry for partial deletion. State what remains outside MAPP and avoid physical erasure claims. [Delete a local project](docs/desktop.md#delete-a-local-project)
- [x] [MAP-139] **M3** · Support explicit copy actions with a plain-text preview, field exclusions and a warning for user-written content. [Review clipboard text](docs/desktop.md#review-clipboard-text)
- [x] [MAP-140] **M3** · Offer a minimal diagnostic file with versions, counts and reason codes. Explain omissions before the user saves it. [Review diagnostics](docs/desktop.md#review-diagnostics)
- [x] [MAP-141] **M3** · Provide on-demand backup, validation and restore without overwriting an open project. Identify backups separately from portable evidence. [Revision backups](docs/desktop.md#revision-backups)
- [x] [MAP-142] **M3** · Exercise write failures, renamed project folders and missing backup volumes, including project files in synchronized folders. [Interrupted storage](docs/desktop.md#interrupted-storage)
- [x] [MAP-143] **M4** · Document local paths, defaults, retention changes, diagnostics, clipboard behavior, backups, deletion and third-party folder synchronization before desktop distribution. [Storage and deletion](docs/storage.md)
- [x] [MAP-144] **M4** · Extend the early marker corpus through the real desktop, diagnostic and export surfaces, including crash recovery and stale background jobs. [Desktop marker lifecycle](fixtures/har-v1/README.md#desktop-marker-lifecycle)

### Evidence, exports and reports

- [x] [MAP-145] **M4** · Let reviewers organize a local packet by question and include only the approved evidence necessary to reproduce it. [Prepare a review packet](docs/bundle-v1.md#prepare-a-review-packet)
- [x] [MAP-146] **M4** · Add a read-only recipient experience with a manifest summary, compatibility status and a direct route from each conclusion to its source. [Open a received bundle](docs/desktop.md#open-a-received-bundle)
- [x] [MAP-147] **M4** · Provide offline print styling, headings, pagination and a plain-text alternative for a reviewed report. [Print a reviewed report](docs/bundle-v1.md#print-a-reviewed-report)
- [x] [MAP-216] **M4** · Keep Unicode line and paragraph separators and NEL visible as content in [offline evidence reports](docs/bundle-v1.md#read-an-offline-report). Preserve one labeled logical line per Lines v1 occurrence and the intended line breaks in approved commentary.
- [ ] [MAP-148] **M5** · Connect aggregate report measures to a read-only row-level explanation with filters for unpaired, ambiguous and confirmed records.
- [ ] [MAP-149] **M5** · Include report definitions, row associations, assumptions and attainable examples in portable evidence.
- [x] [MAP-171] **M4** · Give recipients portable tabular and structured exports with visible selection scope, omissions and a documented schema. [Observation exports](docs/observations-v1.md)
- [ ] [MAP-172] **M5** · Produce a printable change summary with evidence links and uncertainty notes for developers and reviewers.

### Command line and continuous integration

- [ ] [MAP-150] **M6** · Automate the complete saved-archive comparison and recipient handoff. Compare canonical results and separate scope changes from genuine differences.
- [ ] [MAP-151] **M6** · Read a local manifest of named file pairs and emit per-case statuses, machine-readable summaries and a documented aggregate exit code.
- [ ] [MAP-152] **M6** · Exercise a release comparison using local build outputs, explicit artifact selection and a documented retention window.

### Native packages and compatibility

- [x] [MAP-154] **M1** · Add named cross-platform CI jobs for the C++ core. Record runner architecture and compiler versions and preserve the headless build without Qt. [Cross-platform core CI](docs/toolchain.md#cross-platform-core-ci)
- [x] [MAP-155] **M3** · Run a repeatable native GUI smoke test across the supported OS matrix. Keep separate evidence for keyboard and assistive-technology checks. [Installed smoke matrix and missing Windows coverage](docs/verification/map155-installed-workspace.md)
- [ ] [MAP-218] **M3** · Keep the CLI beside the desktop executable in sync when only the CLI changes. Test incremental and unchanged builds and preserve the installed layout.
- [ ] [MAP-156] **M6** · Package the native Windows build and document the installation, update and removal paths for standard users.
- [ ] [MAP-157] **M6** · Prepare a macOS application bundle and DMG with required Qt assets, installation instructions and an explicit distribution status.
- [ ] [MAP-158] **M6** · Package the application for Linux, declare a supported distribution baseline and test desktop integration for each shipped format.
- [ ] [MAP-159] **M7** · Review the exact candidate packages before distribution. Keep release credentials and approval responsibilities with maintainers.
- [ ] [MAP-160] **M7** · Move approved bundles between installed builds on different systems and verify conclusions without opening the source project.
- [ ] [MAP-161] **M7** · Exercise local package updates and rollback for every distribution format. Record project compatibility and ownership of user backups.
- [ ] [MAP-162] **M8** · Document and independently exercise a clean source build without unpublished dependencies or access to private research files.
- [ ] [MAP-174] **M7** · Run project setup, search, comparison and report review under different regional settings and display layouts. Record clipping, focus and data-format regressions.

### Agent delivery and review

- [x] [MAP-164] **M0** · Add regression coverage for issue publication and transitive prerequisites. Include a clean rerun that creates no duplicates. Run the [offline publication tests](tests/roadmap.test.mjs) with `node --test tests/roadmap.test.mjs`.
- [ ] [MAP-165] **M6** · Bind a separate review record to the base and head under consideration, retain test evidence and expire the record when either revision changes.
- [ ] [MAP-166] **M6** · Validate issue selection through reviewed merge and cleanup without modifying production projects. Include dry-run instructions for contributors.

### Coverage, migration and release claims

- [x] [MAP-153] **M0** · Maintain a public register of covered live proxy and offline workflows and settings. Track task outcomes separately from claims about features or performance. [Coverage register](docs/coverage.md)
- [ ] [MAP-173] **M6** · Document moving approved records into and out of MAPP using public formats. Include a short example for each reader and representative unsupported cases.
- [ ] [MAP-163] **M8** · Replace planning statuses in the coverage register with measured results. Require maintainer review before making public equivalence or performance claims.

## Six STAMP contracts

The research input is the **28 December 2026 private review edition of STAMP Mathematical Foundations**. Its index lists 373 results across six expanded papers, accompanied by proof audits and 59 check programs. The authors describe AI-assisted review and finite checks, with no external peer review or formal certification claimed. The counts describe the collection. They say nothing about the correctness or speed of MAPP.

The references below use the expanded edition's volume and result numbers. Each example defines a proposed public test using invented data. The repository should remain buildable without the archive. Keep the private manuscripts, audit material, source code and transcripts out of public releases unless separately cleared for publication.

| Volume | Product decision | First checkpoint | Later work |
| --- | --- | --- | --- |
| I · Log retention | What survives when the history budget fills? | M2 import accounting | Composable summaries after measurement |
| II · Text comparison | Which occurrence matches can we justify? | M1 exact comparison | Profile sensitivity and larger inputs |
| III · Link expiry | What can we claim about exported copies? | M4 export receipts | Optional managed inventories |
| IV · Site permissions | Which actions apply to each resource? | M4 sharing specifications | Team policy editor after 1.0 |
| V · Report changes | What if identities were lost? | M5 comparison bounds | Multiple snapshots and restricted pairings |
| VI · Project isolation | What can a reader in one project observe about another? | M0 design, M3 tests | Broader observers and independent review |

### I. Count what actually survived

**References** · I 1.2, 1.3, 2.1 and 12.1

Define a bounded log by admission policy, arrival order, a fixed positive integer charge for each admitted record and an integer budget. Every admitted charge must fit individually. Evict whole records from the oldest end until the sum fits. A view predicate applies to the survivors. The charge is a unit of the declared model. Measure process memory and disk usage separately.

**RET-01** · Budget 3. Admit three records with charges 1, 3 and 1. Only the first and last are tagged.

| After arrival | Surviving records | Visible with the tag filter |
| --- | --- | --- |
| A · charge 1 | A | A |
| B · charge 3 | B | None |
| C · charge 1 | C | C |

Applying the tag filter before retention would incorrectly leave A and C. Trimming the blocks `[A]` and `[B,C]` separately and concatenating their survivors makes the same mistake. This example blocks an attractive but incorrect parallel import optimization.

- [x] [MAP-030] Use a simple ordered queue as the reference. Compare every prefix of a generated stream against it. [Reference traces](docs/retention.md)
- [x] [MAP-014] Define how oversize records are rejected before admission. Keep the rejection visible in the import summary.
- [x] [MAP-034] Require any compact summary to specify the queries and future operations it supports. Keep original permitted rows when arbitrary future predicates are part of the promise. [Query limits and collision checks](docs/retention.md#query-limits-of-compact-summaries)
- [x] [MAP-015] Disable chunk merging until every tested split point agrees with processing in order.

### II. Explain repeated text

**References** · II 2.2, 2.5, 2.6, 11.2 and 11.3

For the first exact profile, a match pairs equal tokens in increasing order on both sides. Retain the maximum number of pairs. Within that model a pair is **forced** if it occurs in every optimal alignment, **optional** if it occurs in some but not all, and **excluded** if it occurs in none. The interface renders one optimal alignment and explains which of its decisions can change.

**DIFF-01** · In the delivery example the two possible links for `standard` are (1,1) and (2,1). The link (3,2) for `express` is forced. The common sequence of labels is unique even though the occurrence correspondence is ambiguous.

- [x] [MAP-006] For short sequences enumerate all maximum alignments. Use their intersection and union to check the engine's classifications. [Standalone reference](fixtures/lines-v1/README.md#run-the-reference)
- [x] [MAP-008] Explain a forced pair by showing that excluding it lowers the best attainable length. Explain an optional one with an equally good alternative.
- [x] [MAP-035] Recompute classifications when tokenization or equality changes. A looser comparison can invalidate previously forced pairs. [Changing comparison profiles](docs/lines-v1.md#changing-comparison-profiles)
- [x] [MAP-002] Keep shortest edit paths, distinct common sequences and distinct positional alignments separate in documentation and statistics.
- [x] [MAP-002] Reserve the word “forced” for exact results under the displayed model. Never infer historical authorship or origin from alignment alone.

### III. Say precisely what expired

**References** · III 1.1, 1.3, 6.3 and 9.2

An export can leave a workspace. A local receipt records what MAPP wrote and when. A future share service might know when access ended. Neither observation establishes what a recipient still has.

**COPY-01** · A synthetic register records one copy acquired on day 2. Access ends on day 8. Disposal could happen on day 9 or day 12. At day 10 the feasible inventory is zero or one. If those are the only possibilities and disposal takes effect on its recorded day, this register is empty by day 12. Without a trusted latest disposal date the application must leave the upper date unknown.

- [x] [MAP-059] Use separate labels for exported, access ended, disposal reported and whereabouts unknown. Show the source of each statement.
- [x] [MAP-059] In 1.0, track local exports only. Removing a receipt must explain that copies outside the project may remain.
- [ ] [MAP-097] Require a named inventory, closed intake and bounded disposal windows before making a claim that the register is empty.
- [ ] [MAP-098] For future multi-day estimates, require one compatible history before combining daily maxima. A mathematical inventory cannot establish physical erasure.

### IV. Preview permissions before applying them

**References** · IV 1.1, 5.1, 5.2 and 5.3

For future team workspaces, evaluate a specific member, action and resource together. Under the proposed group model one applicable group must supply both the action and the resource scope. Keep workspace-wide actions separate. An offline file already delivered to a recipient is outside the workspace's control.

**PERM-01** · One group lets Ada read project East. Another lets Ada annotate project West. These memberships alone cannot grant annotation on East or reading on West.

**PERM-02** · Three existing folders contain approved examples. Giving access to the three folders individually and inheriting access from their parent agree today. A fourth folder added tomorrow exposes the difference.

- [x] [MAP-061] Publish a policy preview table for current resources and a hypothetical new child under every editable parent. [Current and future grants](docs/permission-preview.md#perm-02-and-a-fourth-folder)
- [ ] [MAP-099] Default new resources to private unless inheritance is explicitly selected and previewed.
- [x] [MAP-061] Require an explanation of the applicable rule for each grant. Show global actions independently. [Rule explanations](docs/permission-preview.md#perm-01-and-two-memberships) · [Workspace actions](docs/permission-preview.md#workspace-actions)
- [ ] [MAP-100] Check whether the required permissions can be expressed before attempting to minimize the number of rules. Reject a simplification that changes a required future answer.

### V. Show which report changes are possible

**References** · V 2.3, 2.4, 5.1, 5.4, 5.6, 7.2 and 7.4

Rows are distinct occurrences. A proposed link consumes one row on each side. The overlap is how many pairs must be formed. Define a score for a pair, such as whether its review label stayed equal. State which pairs are allowed and whether the overlap is known. A change in the recorded labels is a statement about the reports.

**LINK-01** · Both reports contain one row each labeled A, B and C. The original identities are missing. Assume all three rows have partners and all pairings are permitted.

| New labels paired with old A, B, C respectively | Agreements | Why it matters |
| --- | --- | --- |
| B, C, A | 0 | All three can change. |
| A, C, B | 1 | One can stay the same. |
| A, B, C | 3 | All can stay the same. |

Exactly two agreements are impossible. Once two partners are fixed, the third is determined. A display of “0 to 3” is a valid bound, but a slider that implies every integer is possible would mislead the reader.

- [ ] [MAP-066] Show the overlap premise next to the result. With zero linked rows the agreement percentage is undefined.
- [ ] [MAP-063] Preserve joint fields within each row. When only separate totals survive, record the lost association in the result.
- [ ] [MAP-067] Verify endpoint examples independently. For small inputs compare the full feasible set with exhaustive enumeration.
- [ ] [MAP-065] Explain contradictions using the affected row references. Never select one favorable matching as the historical truth.

### VI. Test the complete project experience

**References** · VI 1.2, 1.4 and 10.3

Define the observer and what they are permitted to see. Hold project A, shared settings, the application version and the action sequence fixed. Vary only project B. Compare the entire sequence visible from A, including intermediate states. Start with deterministic operations. List excluded channels such as operating-system timing in the test report.

**ISO-01** · Open A, search, save a view, switch to B, switch back to A, trigger a validation error, reopen A and export. Compare every A-visible result across runs with different B content. Include autocomplete, counts, task progress, error details, recent items, accessibility announcements and bundle contents. Deliberate user actions inside B are outside the A transcript.

**ISO-02** · Verify the test harness itself with two synthetic distributions. One emits 00 or 11 equally often. The other emits 01 or 10 equally often. Individual positions have identical frequencies. Complete pairs distinguish them every time. A harness checking columns independently must fail this control.

- [x] [MAP-036] Partition caches, indexes, job queues, local settings, temporary files and recent searches by project. [Project lifetime contract](docs/desktop.md#project-lifetime-and-background-imports-map-036)
- [x] [MAP-019] Close a project while work is pending and verify that no result appears in the next project.
- [x] [MAP-019] Publish tested observers, sequences, horizons and known omissions. Mark missing cases untested. [ISO-01 and ISO-02 report](docs/verification/map019-project-isolation.md)
- [x] [MAP-019] Treat passing finite checks as evidence for those checks. Any broader isolation claim needs a separate model and review.

### How a research result enters a release

A proposed result gets a short public specification, an independent reference calculation, positive and negative examples, and a list of conditions that invalidate the claim. Someone other than the implementer should review the specification against the examples.

| Evidence label | Required support |
| --- | --- |
| Model result | A public statement with assumptions, reasoning and a review record |
| Verified example | Inputs, expected output, independent calculation and a reproducible test |
| Measurement | Pinned build, environment, corpus, protocol, raw observations and limitations |
| Open question | An explicit unknown and a proposed way to resolve it |

If a paper cannot be redistributed, publish an independently written, reviewable explanation for the feature or narrow the claim to the evidence available. A private citation alone cannot be the acceptance test for public software.

## Desktop experience

The workbench should feel like a fast editor. A user can move from a row to a comparison and back without losing scroll position, selection or filter state. Keep the active project, snapshot, comparison profile and export scope visible whenever they affect the answer.

### Visual direction from STAMP and MAPP

[Explore the desktop concepts](concept-art/README.md) for the updated [Welcome](concept-art/welcome-v2.png), [History](concept-art/history-v2.png) and [Proxy interception](concept-art/proxy.png) screens. The workbench navigation includes Intruder. These mockups show proposed screens using fictional data.

The [STAMP profile](https://github.com/stamp-red) frames one luminous moth between two reaching hands. In the [MAPP README](README.md), the dark disc stays fixed while white moths cross the corona. Both compositions use deep black, grainy light, generous space and a single focal point. Both banners measure 1152 × 432 pixels, run for eight seconds and have still alternatives. The README adds one bold question, a short explanation and a quiet attribution line.

Use the eclipse as MAPP’s own visual signature. The hands belong to the parent organization. In the application, carry the same hierarchy from the welcome screen into the work itself.

| Surface | Proposed treatment |
| --- | --- |
| Welcome | Show the [eclipse artwork](mapp-still.webp) at its original 8∶3 ratio on black. Below it state **Inspect, test and compare your web traffic.** Show **Proxy · Replay · Intruder · Compare**, then **New project**, **Open project**, **Compare files** and **Try the example**. Keep text and controls outside the image. |
| Returning user | Lead with recent projects and a compact eclipse mark. Opening a file goes directly to its contents without a splash delay. |
| History | Use a flat charcoal table, fine separators and a bright selection edge. Give the selected row the strongest emphasis. Keep grain and animation out of the data. |
| Compare | Let the two sides frame a narrow central gutter. Align changed lines across that gutter and mark the active change with a small outlined circle. Keep full text labels for required and optional matches. |
| Report | Follow the README’s reading order. Lead with the question, put the answer and its limits immediately below it, then show the evidence. Keep attribution and version details at the foot. |

**Proposed dark palette** · Use `#000000` for the artwork surround, `#101010` for working surfaces, `#1C1C1C` for raised controls, `#B8B8B8` for secondary text and `#F5F5F5` for primary text and focus. These are starting values for Qt. Validate every selected, disabled, focused and high-contrast state. Reserve color for meaningful changes and pair it with symbols and words.

Use the platform UI typeface for labels, a single bold heading for the current question and a fixed-width face for source text, line numbers and aligned counts. Keep texture inside the artwork. Use Qt palette roles and shared spacing rules so system light and high-contrast themes can override the dark defaults.

**Design checks for MAP-018**

- [ ] [MAP-037] Compare the welcome prototype side by side with the [STAMP banner](https://github.com/stamp-red/.github/blob/main/profile/stamp-still.webp) and [MAPP banner](mapp-still.webp). Keep the central disc circular and the primary action visible on a small laptop.
- [ ] [MAP-037] Offer pause and replay for the [MAPP animation](mapp.webp). When reduced motion is enabled, show the still from the first paint. Stop playback when the welcome view closes.
- [x] [MAP-050] Test History and Compare in grayscale at 100% and 200% scaling. The active row, keyboard focus and the difference between required and optional matches must remain clear. [Display matrix](docs/desktop.md#focus-and-selection-matrix)
- [x] [MAP-050] Review the same delivery example in dark, light and system high-contrast themes. Confirm that zooming or switching theme preserves selection and reading position. [Selection and anchors](docs/desktop.md#focus-and-selection-matrix)

### Workspace map

| Area | Primary action | Detail that makes the answer trustworthy |
| --- | --- | --- |
| Home | Open a project or try the built-in exercise | A visible stopped or running proxy state and a way to clear recent projects |
| Proxy | Start a listener and intercept, edit, forward or drop traffic | Live queue counts, connection state and explicit original and transmitted revisions |
| Replay | Edit and resend a selected request | Visible destination, deliberate send action and a linked new response |
| Intruder | Vary selected request positions across supplied payloads | Preview request count and substitutions, control the run and trace every result to its inputs |
| History | Find a saved exchange | Separate counts for admitted, retained, hidden and visible entries |
| Inspector | Read one permitted request or response | Field-level source, transformation and absence markers |
| Compare | Pin two occurrences and step through changes | Profile selector, optional links and a way to inspect another alignment |
| Reports | Compare snapshots and saved review tables | Pairing assumptions and examples supporting each bound |
| Notebook | Attach a note or decision to evidence | The exact snapshot and result revision the author saw |
| Export | Review the file a colleague will receive | Recipient preview and a list of any conclusions that changed |
| Project settings | Manage storage, privacy, formats and recovery | Consequences of each change before applying it |

### The comparison screen

```text
Delivery demo    /    release 18 → release 19       Local project

History    Compare    Reports    Notebook             Review export
─────────────────────────────────────────────────────────────────
delivery-07     Lines v1     1 deletion     1 ambiguous pairing

Before                     After                    Explanation
 1  standard                1  standard             Either old line
 2  standard                                        can match line 1.
 3  express                 2  express              Required match

Previous change    Next change    Show another alignment    Rules
─────────────────────────────────────────────────────────────────
2 of 2 inputs available     Exact under Lines v1     View evidence
```

- [x] [MAP-046] Give the change list, the before/after panes and the explanation pane distinct keyboard regions. Restore focus after a dialog closes. [Keyboard regions](docs/desktop.md#comparison-keyboard-regions)
- [x] [MAP-045] Keep line numbers stable when folding unchanged text. Provide a linear reading mode for narrow windows and screen readers. [Reading view](docs/desktop.md#appearance-and-reading)
- [x] [MAP-047] Include a text label and shape for each state. Never require red/green discrimination or hovering to understand a change. [Match labels](docs/desktop.md#match-labels)
- [x] [MAP-048] Let users pin A and B, swap sides, jump to a source occurrence and return to the same difference. [Follow a line](docs/desktop.md#follow-a-line-to-its-source)
- [x] [MAP-043] Preserve alternate alignments when saving a note. Mark the note as referring to an older result if the profile changes. [Reopen a saved result](docs/desktop.md#project-notebook)
- [x] [MAP-049] Explain empty views with specific recovery actions such as clearing a filter, selecting a different profile or reviewing import exclusions. [Empty views](docs/desktop.md#empty-views)

Use [WCAG 2.2](https://www.w3.org/TR/WCAG22/) Level AA as a design target for HTML exports. Check the native controls with keyboard navigation and screen readers in the shipped desktop packages. Keep the eclipse and moth artwork for onboarding and empty states, with the existing still image for reduced motion.

### Comparison profiles

Every profile has a stable name, version and published examples. Applying an option produces a new result with a recorded rule change. Keep the original result accessible.

| Profile | What counts as equal | Cases to explain |
| --- | --- | --- |
| Preserved bytes | Identical available byte sequences | A reconstructed text representation cannot establish equality of original wire bytes. |
| Lines v1 | Same ordered line tokens under the named terminator policy | Repeated lines can have several optimal pairings. |
| JSON values v1 | Equal parsed values under specified number and object-key rules, with ordered arrays | Refuse ambiguous duplicate keys. Explain unsupported numeric precision. |
| HTTP fields v1 | Same selected saved fields under per-field rules | Preserve repeated values. Expose which fields were missing or removed. |
| Distinct values v1 | Same set of tokens | Show the lost order and multiplicity prominently. |
| Review labels v1 | Pairwise label agreement under the declared overlap | Equal category totals alone do not identify corresponding rows. |

**Default rule** — A missing required observation yields an incomplete comparison. Two identical redaction placeholders cannot establish that the original values matched. A profile may omit a field on purpose if the report declares that omission and limits its conclusion accordingly.

## Architecture

Read the [design decisions](docs/decisions/README.md) for the current build, ownership of data and criteria for pending choices.

Start with one local application, a C++ proxy service, one shared comparison engine and two clients. Keep the algorithms independent of the desktop framework. A contributor should be able to reproduce a reported comparison bug from a tiny fixture without starting the GUI.

### C++ implementation plan

| Layer | First choice | Decision test |
| --- | --- | --- |
| Network transport | C++20 with maintained asynchronous I/O, HTTP, TLS and HTTP/2 libraries selected in [MAP-175] | Forward the local protocol fixture on all three platforms without Qt. |
| Comparison and import engine | C++20 libraries with narrow public headers | Build a streaming importer and exact small-input comparator. Measure build time, memory and contributor setup. |
| CLI | Native C++ executable linked to the shared engine | Run the complete public comparison corpus on a machine without Qt. |
| Desktop | C++ and Qt 6 Widgets using [Qt model/view](https://doc.qt.io/qt-6/model-view-programming.html) | Prototype a 100,000-row list, accessible diff and cancellable background job on each target platform. |
| Storage | SQLite per project with versioned migrations | Interrupt an import, reopen, rebuild derived indexes and compare the prior committed snapshot. |
| Exchange | JSON manifests, UTF-8 data and documented schemas | Verify an example with a standalone C++ reader built from the public specification. |
| Independent checks | Small C++ programs using only the standard library and public fixtures | Compare outputs without linking the engine or using private review scripts. |
| Build and release | CMake, Ninja, CTest and GitHub Actions | Reproduce each mandatory CI check from a checkout using pinned tools. |

Keep Qt types inside the desktop client. If the Qt prototype fails keyboard navigation or memory targets, reevaluate the C++ UI toolkit before expanding the interface. The engine and formats should survive that decision.

### C++ library boundaries

| CMake target | Responsibility | Dependency rule |
| --- | --- | --- |
| `mapp_proxy` | Listener, connection, protocol, interception and forwarding lifecycles | Owns network I/O. Emits typed exchanges and accepts explicit commands. No Qt dependency. |
| `mapp_intruder` | Immutable run plans, payload generation, scheduling and typed results | Uses the shared transport through explicit commands and results. No Qt dependency. No second HTTP or TLS stack. |
| `mapp_capture` | Project exchanges into history and retain original and sent revisions | Uses `mapp_model` and the history writer. Capture projection never silently changes traffic sent to an endpoint. |
| `mapp_model` | Value types for occurrences, profiles, statuses and evidence | C++ standard library only |
| `mapp_compare` | Deterministic sequence and field comparisons | Depends on `mapp_model`. Takes inputs from memory. |
| `mapp_import` and `mapp_history` | Parse approved file formats and account for retained rows | Keep format-specific code in the importer. |
| `mapp_reports` | Pairing constraints, attainable scores and witnesses | Takes typed records with explicit assumptions. |
| `mapp_project` | Transactions, migrations and project-scoped jobs | Owns database handles and the lifetime of project work. |
| `mapp_evidence` | Project approved data into a portable result and verify it | Accepts a frozen selection. No access to unrelated project state. |
| `mapp` and `mapp_desktop` | CLI and native GUI entry points | Share the same core targets. Only the desktop target links Qt. |
| `mapp_reference` | Exhaustive checks for tiny synthetic cases | Standalone executable. Exchange fixtures and expected results through files. |

Use ordinary value types for results, RAII for owned resources and read-only views for synchronous operations. Any job that can outlive a call must own or share an immutable snapshot. A worker must never keep a view into a released UI buffer.

- [x] [MAP-009] Make input size, token count and comparison work explicit budgets. Check products and sums before allocating dynamic-programming tables.
- [x] [MAP-005] Define source locations in bytes and token ordinals. Translate to display coordinates in the client and test non-ASCII text, combining marks and mixed line endings.
- [x] [MAP-036] Use cancellable workers with `std::jthread` and `std::stop_token` where suitable. Return immutable result objects to the UI thread and discard work for closed project revisions.
- [x] [MAP-027] Use typed results for missing data, unsupported profiles, cancellation and limit errors. Map them to CLI exit codes and desktop explanations in one place. [Outcome rules](docs/lines-v1.md#outcomes)
- [x] [MAP-028] Add a debug CI configuration with AddressSanitizer and UndefinedBehaviorSanitizer on a supported Clang toolchain. Check parsing, cancellation, project close and migration tests. [Sanitizer preset and current coverage](docs/toolchain.md#linux-clang-sanitizers)
- [ ] [MAP-038] Pin dependencies, inventory each license and review [Qt distribution options](https://doc.qt.io/qt-6/licensing.html) for the selected modules before shipping binaries.

### Native build and test workflow

Commit [CMake presets](https://cmake.org/cmake/help/latest/manual/cmake-presets.7.html) for a headless developer build, a desktop build, a sanitizer build and release packaging. Keep machine-specific paths in ignored user presets. Use the [headless toolchain](docs/toolchain.md) for the following contributor workflow.

```sh
cmake --preset core-debug
cmake --build --preset core-debug
ctest --preset core-debug --output-on-failure
```

The equivalent single command is `cmake --workflow --preset check-core`. The `core-debug` configuration must work without Qt. Add `desktop-debug` in M3 and run the same contract tests before any Qt-specific checks.

| Platform | Toolchain | Earliest gate |
| --- | --- | --- |
| Windows x64 | MSVC, CMake and Ninja | M0 core build, M1 core CI, M3 desktop smoke test, M6 installer, M7 upgrade tests |
| Linux x64 | GCC and a separate Clang check | M0 GCC build, M1 core CI and sanitizer tests, M3 desktop smoke test, M6 AppImage, DEB and RPM, M7 upgrade tests |
| macOS arm64 | Apple Clang and CMake | M1 core CI, M3 desktop smoke test, M6 application bundle and DMG, M7 upgrade tests |

Set the language standard per target and disable compiler-specific language extensions in portable code. Run `clang-format` and focused `clang-tidy` checks on project sources. Keep compiler warnings from vendored dependencies separate from the project's own warning policy.

### Live traffic flow

```text
Configured browser or client
  -> project listener
  -> HTTP forwarding / CONNECT / configured HTTPS termination
  -> scope and interception rules
  -> queued inspection and explicit edits
  -> upstream connection
  <- response through interception and capture
  -> immutable original and transmitted revisions
  -> project history -> saved snapshot -> comparison -> reviewed evidence
```

[MAP-175] defines the network boundary. [MAP-182] integrates capture with the existing history model. Disk retention, redaction and view filters must remain independent of forwarding decisions. Closing the project cancels its network work as well as comparison jobs.

### Data flow

```text
User-selected local files
         │
         ▼
Bounded reader ──→ validation and privacy policy ──→ exclusion counts
                                  │
                                  ▼
                       approved occurrences
                                  │
                    ┌─────────────┴─────────────┐
                    ▼                           ▼
             project snapshots          bounded history
                    │                           │
                    └─────────────┬─────────────┘
                                  ▼
                 selection + profile + assumptions
                                  │
                                  ▼
                       comparison engine
                         │            │
                         ▼            ▼
                    CLI / desktop    export projection
                                          │
                                          ▼
                                 recompute and preview
                                          │
                                          ▼
                                  portable evidence
```

The reader may handle source values transiently. Only policy-approved values may reach storage, search, logs, previews or client renderers. Import reports should use stable reason codes and source positions instead of echoing rejected content.

### Proposed repository layout

```text
MAPP/
├── README.md
├── ROADMAP.md
├── CMakeLists.txt
├── CMakePresets.json
├── libs/                 # C++ targets with include/mapp/ and src/
│   ├── model/            # occurrences, profiles, observations and results
│   ├── proxy/            # listeners, protocols, interception and forwarding
│   ├── capture/          # live exchange projection and revision tracking
│   ├── import/           # local formats, validation and policy projection
│   ├── history/          # admission, FIFO retention and accounting
│   ├── compare/          # exact alignments and structured comparisons
│   ├── reports/          # correspondence constraints and attainable scores
│   ├── project/          # storage, revisions, jobs and migrations
│   └── evidence/         # portable bundles and verification
├── apps/
│   ├── cli/              # native C++ executable
│   └── desktop/          # C++ Qt Widgets application
├── tests/                # CTest suites and cross-client checks
├── schemas/              # language-independent contracts
├── fixtures/             # small public inputs and reviewed expected answers
├── reference/            # standalone C++ enumerators
├── benchmarks/           # generators, protocols and published results
└── docs/
    ├── decisions/
    ├── research/
    ├── guides/
    └── formats/
```

Create directories when their first working feature lands. M0 needs the build files, model, comparison library, CLI, test harness, public fixtures and the first decision records.

### Data model and invariants

| Object | Identity | Invariant |
| --- | --- | --- |
| [MAP-016] Project | Local opaque identifier | Every read, write and background job has an explicit [project context](docs/project.md). |
| [MAP-016] Snapshot | Project and immutable revision | Changing admission or redaction creates a new revision. A bounded history must be frozen before comparison. |
| Occurrence | Snapshot and source ordinal | Identical records remain independently addressable. Sorting cannot change identity. |
| Observation | Occurrence and field path | A value has a declared representation or an explicit absence reason. |
| Profile | Name, version and normalized options | Changing any rule invalidates cached results based on the previous rule. |
| Comparison | Inputs, selection, profile and assumptions | The result includes its scope, evidence and completion state. |
| Annotation | Author label, result revision and selected occurrence | Commentary cannot mutate evidence or silently move to another pairing. |
| Bundle | Format version and manifest | Every included file has a declared purpose. Unexpected content triggers review. |

Keep stable comparison data separate from run metadata such as machine paths, local project IDs, wall-clock times and environment details. Two clean runs can then agree on the canonical result while preserving distinct local diagnostics.

### CLI contract

The profile, comparison and [offline import commands](docs/har-v1.md#compare-saved-records) are available in the [headless build](docs/toolchain.md). Bundle verification remains planned.

```console
$ mapp compare before.txt after.txt --profile lines-v1 --explain
Different under lines-v1
3 lines before, 2 after, 2 retained
Chosen (1,1) (3,2)
Required (3,2)
Optional (1,1) (2,1)
Alternative (2,1) (3,2)
Forbidding any one required pair reduces the optimum from 2 to 1.

$ mapp import fixtures/har-v1/bodies.har --policy review-v1 --project delivery.db --approve 1 GET delivery approve --approve 6 GET delivery approve
$ mapp compare-saved delivery.db 1 1 1 6
$ mapp compare before.txt after.txt --profile lines-v1 --format json
$ mapp verify delivery.mappbundle
$ mapp profile describe lines-v1
```

| Comparison exit | Meaning | CI treatment |
| --- | --- | --- |
| `0` | Required observations agree under the selected profile | Pass the declared comparison. |
| `1` | A required difference is established | Present the difference for review. |
| `2` | Input, profile or assumption error | Correct the invocation or conflicting constraints. |
| `3` | Incomplete, indeterminate or over budget | Require review and keep the baseline unchanged. |
| `4` | Internal or storage failure | Preserve the previous committed state and report a safe diagnostic. |

The codes above apply to a comparison with an explicit agreement criterion. A bounds report can complete successfully while the answer to a particular criterion is indeterminate. Store computation status separately from the conclusion. For mixed cases, report every known difference but return incomplete when any required observation remains unresolved.

### Portable evidence format

A `.mappbundle` is a proposed self-contained package. The minimum reproducible bundle has a manifest, permitted input excerpts sufficient for the declared comparison, versioned rules, an expected result and a human-readable explanation. For a global alignment, a few nearby lines may be insufficient. Include the complete approved sequences or narrow the claim.

- [x] [MAP-051] Specify deterministic ordering, encoding, size limits and supported format versions. Include content digests for detecting accidental changes. [Canonical frame](docs/bundle-v1.md#canonical-frame)
- [x] [MAP-052] Use local bundle-relative IDs. Exclude absolute paths, workstation names, unrelated project identifiers and unreviewed annotations. [Bundle-local references](docs/bundle-v1.md#bundle-local-references)
- [x] [MAP-053] Validate file counts, expanded sizes, names and duplicates before opening content. Render text as inert data. [Validate before display](docs/bundle-v1.md#validate-before-display)
- [x] [MAP-058] Distinguish structural validity, content integrity, recomputation and author identity in the verifier. Matching a saved digest alone cannot establish authorship. [Verification findings](docs/bundle-v1.md#verify-a-frame-offline)
- [x] [MAP-054] Support read-only inspection when possible for newer versions. Never discard unknown fields and save over the original. [Inspect newer bundles](docs/bundle-v1.md#inspect-newer-bundles)

### Privacy and recovery

| Boundary | Default | Required failure behavior |
| --- | --- | --- |
| Import | Retain approved metadata only. Omit raw query values, cookies, authorization data and free-form bodies by default. | Reject or omit unsupported fields with a visible reason. |
| Local storage | Keep project databases, indexes and temporary work separate. Document the protection assumed from the host account and filesystem. | Cancel partial imports transactionally. Do not retain source snippets in diagnostics. |
| Display | Treat saved markup, links and attachments as inert. | Use a safe text fallback or show unavailable. |
| Clipboard | Copy only the reviewed selection on explicit action. | Warn when a selection includes user-authored free text. |
| Export | Build a fresh allowlisted package from the chosen revision. | If review and output differ, invalidate approval and regenerate the preview. |
| Diagnostics | Local counts, version and error codes. No automatic uploads. | Give users a complete preview before they save a diagnostic file. |
| Upgrade | Check compatibility and create a recoverable copy before migration. | Keep the prior project readable if migration fails. |

Before the first public desktop release, publish exactly where MAPP stores data, how long each category remains, what deletion does, and what remains in source files, backups and exports. Include a warning for project directories managed by external sync software. MAPP cannot control what the host does with an exported file.

## How we measure progress

A feature earns a place in the default workflow by making a real task faster, clearer or more reliable. Publish the evidence for each claim. Keep the numbers below labeled **targets** until the team has measurements.

### Public datasets

| Corpus | Contents | Purpose |
| --- | --- | --- |
| Tiny | Hand-reviewed empty, repeated, incomplete and contradictory examples | Explain semantics in one screen. |
| Exhaustive | All binary token sequences up to length 6, small retention streams and small pairing tables | Detect disagreement with independent reference calculations. |
| [MAP-013] Everyday | 10,000 synthetic saved HTTP entries with known duplicates, missing fields and varying durations | Measure typical navigation, filtering and import. [Generator and counts](fixtures/har-v1/README.md) |
| [MAP-013] Large | 100,000 synthetic metadata entries, approximately 100 MiB on disk, with a fixed generator seed | Measure responsiveness, memory and cancellation. [Reproduction steps](fixtures/har-v1/README.md) |
| Ambiguous | Long runs of repeated labels, reordered groups and profiles that merge labels | Verify limits and truthful fallback behavior. |
| [MAP-039] Privacy | Unique fictional markers in omitted fields, filenames, notes and separate projects | Check storage, logs, indexes, previews, exports and recovery artifacts. [Synthetic marker test](fixtures/har-v1/README.md#privacy-marker-corpus) |
| [MAP-076] Compatibility | One small project and bundle per supported format version | Verify migrations, read-only fallback and canonical output. [Fixtures and replay](fixtures/compatibility-v1/README.md) |

### Proposed performance budgets

[MAP-075] Build a reproducible harness covering every task in the table below. Use a documented reference machine with four CPU cores, 16 GiB RAM and an SSD. Record the processor model, OS build, storage, power mode and application revision. Keep cold and warm runs separate. Report median and 95th percentile over at least 30 runs per configuration, with raw observations available.

| Task | Initial target | How to count it |
| --- | --- | --- |
| Open an existing Everyday project | p95 under 2 s | Process launch to keyboard-ready first rows |
| Filter Large by indexed status | p95 under 150 ms | Last input to correct rows and count painted |
| Open one approved 100 KiB text item | p95 under 150 ms | Selection to readable content |
| Compare two 500-line files in exact mode | p95 under 500 ms | Include required-pair classification on a fixed repeated-line fixture |
| Import Large | p95 under 15 s | First read through committed, searchable snapshot |
| Browse Large | Peak below 512 MiB | Sum the application and its dedicated rendering processes under the published measurement method |
| Cancel a long comparison | UI acknowledges within 100 ms, worker stops within 1 s | Check both the interface and outstanding work |

Record the first baseline before optimizing. If a target is unrealistic, publish the measurement and the revised budget together. Skipping work, losing rows or silently changing the comparison model invalidates the run.

### Comparison with existing workflows

Run a small, counterbalanced usability study once the desktop beta is stable. Aim for at least 12 participants across the intended user groups. Use matched synthetic examples and the same permitted inputs for each tool. Rotate tool order and example variants to reduce practice effects.

1. Find a specific saved response and explain why the visible count differs from the original total.
2. Compare two text samples with repeated lines and identify which match is certain.
3. Give another participant a minimal reviewed artifact and ask them to reproduce the conclusion.

Record completion, time to a correct answer, incorrect certainty, help requests and the recipient's success. Publish task scripts, versions, editions, permitted preparation time and anonymized aggregate results. If a tool lacks a directly comparable workflow, describe the gap separately. Do not assign an invented time penalty.

**Beta decision** — Aim for at least 10 of 12 participants to complete each core task without assistance. Seek a 25% reduction in median time on at least one matched task with no reduction in correct completion. Treat a small study as directional evidence. Limit public claims to the tested tasks and report regressions alongside improvements.

### Release checklist

- [ ] [MAP-086] Every public example has a reviewed expected result. The independent small-case calculations agree with the release build.
- [ ] [MAP-086] CLI, desktop and CI produce matching canonical results under the same profile.
- [ ] [MAP-082] No known false agreement, unintended project crossover, silent data loss or unauthorized export remains open for the supported workflows.
- [ ] [MAP-080] Every supported format can be opened, migrated or rejected with an actionable explanation. Recovery has been tested from a failed migration.
- [ ] [MAP-087] The public example works with networking unavailable. The application makes no automatic network requests in the supported offline workflow.
- [ ] [MAP-079] Every benchmark includes the build, machine, data generator, sample count and known limitations.
- [ ] [MAP-088] Each supported platform has a completed keyboard walkthrough, assistive-technology review and clean installation test.
- [ ] [MAP-090] Release artifacts include source, checksums, dependency inventory, build instructions, compatibility notes and recovery instructions.
- [ ] [MAP-085] The release notes distinguish new behavior, changed assumptions, known limitations and unresolved research questions.

## Open source project

**Proposed commitment** — Everything needed to build, use, inspect, extend and verify the local workbench is available under an open-source license. The proxy, CLI, desktop, evidence verifier, importers, schemas, test data and migration utilities ship together. Core privacy and comparison features stay available to everyone.

### Before accepting outside code

The [contribution guide](CONTRIBUTING.md) explains the current research phase. Outside pull requests open with the first usable release. Until then, the issue claim workflow is for the project team.

- [x] [MAP-001] Publish the [MIT License](LICENSE) for MAPP’s software and accompanying software documentation. The research collection, artwork and STAMP branding are excluded.
- [ ] [MAP-022] Confirm redistribution rights separately for the existing artwork, documentation, examples and any future research releases.
- [x] [MAP-021] Complete [CONTRIBUTING.md](CONTRIBUTING.md) and add `CODE_OF_CONDUCT.md`, `SECURITY.md` and a short governance document with decision owners and a verified private reporting channel. [Governance](GOVERNANCE.md) · [Conduct](CODE_OF_CONDUCT.md) · [Private reporting](SECURITY.md)
- [x] [MAP-024] Provide contributor setup on supported operating systems, a single local test command and a guide to adding a fixture without installing the desktop stack. [Contributor quickstart](docs/guides/quickstart.md)
- [x] [MAP-217] **M8** · Correct the [contributor quickstart](docs/guides/quickstart.md) so contributors know which tools to install and when the headless build needs network access for OpenSSL.
- [x] [MAP-023] Use issue templates that request synthetic reproductions and explicitly discourage uploading customer archives, private projects or unreviewed diagnostics. [Bug report](.github/ISSUE_TEMPLATE/bug_report.md) · [Feature request](.github/ISSUE_TEMPLATE/feature_request.md)

### Maintainer responsibilities

| Area | Owns | Evidence required for approval |
| --- | --- | --- |
| Product and design | Workflow priorities, terminology and accessibility | Task walkthrough and user feedback |
| Core and research | Profiles, models, reference calculations and correctness | Assumptions, examples and independent checks |
| Data and privacy | Imports, storage, deletion, isolation and exports | Field matrix, privacy fixtures and recovery results |
| Release engineering | Builds, compatibility, packaging and rollback | Clean build log, upgrade test and artifact inventory |
| Documentation and community | Tutorials, public decisions and contributor experience | A contributor can follow the guide from a clean checkout. |

These are roles, not staffing commitments. One person may cover several areas. For changes to comparison meaning, data disclosure or stored project formats, seek a second reviewer and record the reason for the decision.

### Contribution paths after the first usable release

- **First contribution** — Improve a confusing explanation, add a small synthetic example or document a platform-specific setup issue.
- **Format contributor** — Supply a public sample, field map, handling of missing data, privacy defaults and expected output.
- **Research contributor** — Identify a claim, state its assumptions, provide an example that fails when an assumption is removed and compare two independent calculations.
- **Performance contributor** — Reproduce a published benchmark, identify the bottleneck and demonstrate unchanged results before presenting a speedup.
- **Accessibility contributor** — Document one complete task with the platform, assistive technology, observed problem and expected reading order.

Review the roadmap after each milestone. Link completed items to the pull request, the public example and the release containing them. Keep unimplemented proposals open and visible.

## Working on GitHub

[All roadmap issues](https://github.com/stamp-red/MAPP/issues?q=is%3Aissue+label%3Aroadmap) · [Ready for an agent](https://github.com/stamp-red/MAPP/issues?q=is%3Aopen+label%3Astate%3Aready+no%3Aassignee) · [Waiting for a maintainer](https://github.com/stamp-red/MAPP/issues?q=is%3Aopen+label%3Astate%3Amaintainer) · [Milestones](https://github.com/stamp-red/MAPP/milestones) · [Task workflow](https://github.com/stamp-red/MAPP/actions/workflows/roadmap.yml)

The [11 tracking issues](https://github.com/stamp-red/MAPP/issues?q=is%3Aissue+label%3Akind%3Atracking) group published tasks by milestone. The catalog lists 198 tasks through 1.0, 10 installed Linux service tasks and 10 future proposals. Keep parents unassigned. Claim individual sub-issues and use the parent's progress indicator to review the milestone.

Each **MAP** link identifies one unit of work. Several checkboxes can belong to the same issue. The MAP key is stable even if the GitHub issue number differs. GitHub tracks current ownership and progress. Check a roadmap box in the pull request that delivers its evidence. Keep the key in place.

**Where to start** · Read [AGENTS.md](AGENTS.md) and follow the [quickstart](docs/guides/quickstart.md). Check the [coverage register](docs/coverage.md) for evidence and gaps. Maintainers own the decision in [MAP-022].

### Claim one task

For a team agent with GitHub write access, ask **“Work a bit on this project.”** The [agent instructions](AGENTS.md) start a batch of up to three tasks in the current session. A more specific request sets the scope. The agent picks the highest-priority eligible work, uses a dedicated worktree per issue and completes one review and merge before taking the next task. If the queue is empty, the batch ends. Nothing runs on a timer.

The local helper needs Git, Node.js 22 or newer and a signed-in GitHub CLI that returns workflow run URLs. Configure the repository with your own GitHub noreply email. Use `node .github/work.mjs preview` to see the queue without claiming anything. The agent uses `next`, `submit` and `land` for the full lifecycle. The coding session implements and tests the change, then a separate reviewer checks the final commit. GitHub approvals and required checks still apply.

The manual equivalent for a single task follows.

1. Choose an unassigned `state:ready` issue. Read the acceptance test and check that all direct and indirect prerequisite issues closed as completed. Reopening any prerequisite blocks dependent work again. A closed duplicate or canceled task needs maintainer review. `state:later` means the proposal still needs promotion. `kind:decision` requires a human decision.
2. With repository write access, run the **MAPP roadmap** workflow on `main`. Choose `claim`, supply the MAP key and a unique, non-sensitive agent identifier. Use a distinct identifier for each agent even if they share a GitHub login. The workflow serializes claims and records the agent on the issue.
3. Wait for success and reread the issue. Start only if the claim names your agent and GitHub login. If another agent won, pick another task. Contributors without write access can request assignment in a comment and wait for confirmation.

Example for an available MAP-002, using a distinct agent identifier for this run. Replace `editor-42` with your own identifier and check the returned workflow run before starting.

```sh
gh workflow run roadmap.yml --ref main -f operation=claim -f task=MAP-002 -f agent=editor-42
```

### Branch, work and open a pull request

Use a clean checkout or a separate worktree for each issue. Fetch the latest default branch. The branch name must identify this task and be yours alone. If a branch already exists, check for ongoing work before continuing.

```sh
git fetch origin main
git switch -c work/map-002-lines-spec origin/main
# Implement the scoped change and run the checks described in the issue.
git add -- docs/formats/lines-v1.md ROADMAP.md
git commit -m "MAP-002 Define Lines v1 comparison semantics"
git push -u origin work/map-002-lines-spec
gh pr create --base main --title "MAP-002 Define Lines v1" --body-file ../review-notes.md
```

Use the actual paths for your change and prepare the PR notes before running `gh pr create`. Include `Closes #<issue-number>` using the GitHub number, a summary, verification commands and results, remaining risks and any affected fixtures. Use synthetic data. Run `node .github/roadmap.mjs check` for roadmap edits and the native test preset. Do not mark checks as passed if they were unavailable.

- **Review** · Link the PR in the issue and run `review` with the same task and agent inputs. Resolve feedback on the same branch. A claim grants no additional repository permissions.
- **Handoff** · If work stops, comment with progress, tests, branch, PR and remaining blockers. Use `release` with the same inputs to free your claim. Preserve unfinished work. For a confirmed abandoned claim, a maintainer can remove the assignee, claim line and active state label before running `refresh`.
- **Merge** · An authorized maintainer or agent may merge after required checks and independent review pass, the acceptance test is met and any human approvals are recorded. Respect repository rules. Never approve your own change. Use `gh pr merge <pr-number> --squash --delete-branch` for the reviewed task branch when authorized.
- **Cleanup** · Verify the PR is merged into `main`, the issue closed as completed and the remote task branch is gone. Fetch with `git fetch --prune origin`. Return to `main` and update with `git pull --ff-only` in a clean checkout. Only remove the merged task's own branch. Keep unrelated branches and worktrees intact.
- **Unblock** · Closing or reopening a tracked issue refreshes eligibility. If an automated closure produces no workflow run, use `refresh` on `main`. Check the dependent issues before claiming the next task.

### Maintaining the backlog

The [task catalog](.github/roadmap.tsv) supplies area, kind, prerequisites and acceptance tests. The roadmap supplies the scope. Priority P0 covers the foundation and CLI, P1 covers history, P2 covers the later releases and P3 covers proposals after 1.0. Milestones organize the release sequence. Tasks can proceed in parallel when their prerequisites allow it.

Use `publish` after a reviewed catalog change to create missing bot-authored issues, milestones and labels. It attaches tasks to the matching parent without replacing an existing parent. Existing tasks keep their discussion and edited descriptions. Only the generated prerequisites line of an unclaimed open task is synchronized. Preserve the hidden MAP marker. Add the returned GitHub issue links to this file before agents pick up new tasks. Use `refresh` to recalculate availability without publishing new work.

The roadmap workflow has read access to repository contents and write access to issues. The PR checks run with read-only repository permissions. The local agent uses its authorized GitHub identity to push, open a PR, merge the reviewed commit and delete the matching task branch. Changes to the automation itself stay open for maintainer review.

## First implementation backlog

The first twenty issues establish the core workflows. Each link opens its GitHub task. **P0** blocks the first CLI release. **P1** starts the HTTP workbench. **P2** prepares the desktop and export work.

| ID | Priority | Deliverable | Depends on | Acceptance test |
| --- | --- | --- | --- | --- |
| [MAP-001] | P0 | Approve scope, licensing and contribution rules | — | Public checkout contains the approved policies and build prerequisites. |
| [MAP-002] | P0 | Write Lines v1 specification | — | Empty, repeated, missing and final-newline examples have explicit answers. |
| [MAP-003] | P0 | Publish the delivery exercise | 002 | One required pair and two optional pairs are documented by hand. |
| [MAP-004] | P0 | Bootstrap C++20 targets, CMake presets and CTest | 001 | A single workflow builds and tests the project on MSVC and GCC without Qt. |
| [MAP-005] | P0 | Define occurrence IDs and result schema | 002, 004 | A simple reader can distinguish missing text from an empty file. |
| [MAP-006] | P0 | Build the standalone C++ alignment enumerator | 002, 003, 004 | The reference calculation passes hand-reviewed examples without linking the engine. |
| [MAP-007] | P0 | Implement the bounded exact engine | 005, 006 | All 16,129 ordered binary-sequence pairs agree with the reference. |
| [MAP-008] | P0 | Add alternative alignment explanations | 007 | The delivery example shows both valid choices and the same required pair. |
| [MAP-009] | P0 | Add computation limits and cancellation | 007 | A stopped comparison yields an incomplete result and no stale conclusion. |
| [MAP-010] | P0 | Implement terminal and JSON output | 005, 008, 009, 026, 027 | Exit status and structured result match for all documented cases. |
| [MAP-011] | P0 | Publish a CLI walkthrough and packages | 010, 022, 023, 024, 025, 028, 029, 153, 154, 164, 176 | A new user reproduces the example from the release download. |
| [MAP-012] | P1 | Document HAR subset and privacy policy | 005 | Every known field has a retention or omission decision. |
| [MAP-013] | P1 | Generate the synthetic HTTP datasets | 012 | Entry counts, marker positions and expected outcomes are reproducible. |
| [MAP-014] | P1 | Implement bounded import and exclusion reporting | 012, 013 | The 100-entry accounting example reconciles before retention. |
| [MAP-015] | P1 | Implement FIFO retention and reversible filters | 014, 030 | RET-01 and every tested stream prefix match the reference queue. |
| [MAP-016] | P1 | Create project storage and snapshot revisions | 005, 012 | An interrupted import leaves the last committed revision intact. |
| [MAP-017] | P1 | Compare two selected HTTP observations | 010, 015, 016, 031, 032, 033 | A removed body yields incomplete when body equality is required. |
| [MAP-018] | P2 | Prototype Qt Widgets history and comparison | 003, 013 | Users can navigate the exercise without a mouse. |
| [MAP-019] | P2 | Add project isolation transcript tests | 016, 018, 036 | ISO-01 passes and ISO-02 detects the known discrepancy. |
| [MAP-020] | P2 | Specify the minimal bundle and verifier | 005, 012 | A second reader reproduces an approved example and flags a missing input. |

### First four pull requests

1. **Project agreement** · MAP-001. Establish what contributors can build and redistribute.
2. **The answer before the algorithm** · MAP-002 and MAP-003. Review the expected results without implementation details.
3. **A build and a data contract** · MAP-004 and MAP-005. Produce the first valid result object from a fixed fixture.
4. **An independent reference** · MAP-006. Make the smallest examples executable before optimizing anything.

After these merge, the exact engine, terminal design and HTTP field mapping can proceed in parallel. Delay a polished desktop shell until the CLI explains the central example correctly.

## Decisions and risks

### First release decision

On 29 December 2026, [@niklasxi](https://github.com/niklasxi) approved [MAP-001] and took ownership of release 0.1.

The 0.1 release remains a C++20 command-line tool that compares two local UTF-8 text files. The product scope also includes a live intercepting proxy, required by the maintainer and developed from M2 with desktop controls in M3. In [the delivery example](#the-first-five-minutes), it must show why either copy of `standard` could have survived and why the `express` match is required. Live capture, HTTPS interception, saved HTTP history and the desktop interface follow in M2 and M3.

We apply the [MIT License](LICENSE) to MAPP’s software and accompanying software documentation. The research collection, artwork and STAMP branding remain outside that grant.

We welcome research feedback now and outside pull requests after the first usable release. The [contribution guide](CONTRIBUTING.md) lists the current rules and [build prerequisites](CONTRIBUTING.md#build-prerequisites). See [governance](GOVERNANCE.md) for decision owners and [security reporting](SECURITY.md) for the private channel.

### Decisions to record

| Decision | Working proposal | Decide by | Revisit when |
| --- | --- | --- | --- |
| Code license | [MIT](LICENSE) for software and accompanying software documentation | Approved in M0 | Distribution or contributor requirements change. |
| First supported platforms | Windows x64, Linux x64 and macOS arm64 for the first CLI and desktop releases | M0 | Maintainers lack reliable testing on a platform. |
| First data source | Local text in M1, live proxy capture and HAR in M2 | Proxy contract and fixtures in M0, transport in M2 | Early users cannot complete the core exercise with these formats. |
| C++ standard and desktop toolkit | C++20 for the CLI and Qt 6 Widgets proposed for the desktop | CLI standard approved in M0, toolkit decision in M3 | Compiler support or the UI prototype falls short of published requirements. |
| Retention | Immutable approved snapshots by default, bounded history by choice | M2 | Disk usage or expected query behavior conflicts with the model. |
| Sharing | Explicit offline bundles, no mandatory service | M4 | Reviewers demonstrate a need for managed access and a viable privacy model. |
| Extension ecosystem | Deferred without a target release or backlog tasks | Unscheduled | Maintainers explicitly reopen the scope. |

### Risks worth acting on early

| Risk | Early signal | Response |
| --- | --- | --- |
| Trying to match an entire commercial suite before shipping | A new panel lands while the first example remains unexplained. | Freeze additional panels until the next end-to-end demonstration works. |
| Research claims outrun the implementation | A result is labeled exact without a stated profile or independent check. | Downgrade the label and add a counterexample before restoring it. |
| Exact comparison consumes too much memory | Repeated inputs cause unbounded allocations or a stalled window. | Enforce work budgets, make cancellation reliable and show incomplete results. |
| Privacy filtering changes the answer | A recipient sees agreement where the local comparison showed a difference. | Recompute after projection and display the changed scope before writing the file. |
| Formats become a maintenance burden | A contributor needs private knowledge to interpret a bundle. | Require a second reader and public compatibility examples before freezing the format. |
| Too few maintainers can release | Only one machine or person can build a package. | Rehearse a release from another environment and document each manual step. |

### If capacity is limited

Protect the proxy, the exact CLI, the privacy boundary, count reconciliation and the ability to reopen evidence. Defer advanced timelines, additional import formats, visual customization and multi-date report statistics first. If the team has only one active developer, publish M1 as a complete standalone tool and gather feedback before committing to desktop packaging.

### After 1.0

[Track the ten future proposals](https://github.com/stamp-red/MAPP/issues/110). Each needs a maintainer decision before promotion.

| Candidate | Start only when | First experiment |
| --- | --- | --- |
| [MAP-091] Application diagnostics | Teams need a simpler way to supply approved records. | Read a local append-only file emitted by a sample application, with the same admission policy as imported history. |
| [MAP-092] Additional formats | Two independent contributors provide a public example and expected mapping. | Add a single new reader against the existing compatibility suite. |
| [MAP-093] Large-project summaries | Published measurements show storage or query cost is a real bottleneck. | Compare one fixed family of count queries against the full ordered reference from STAMP I. |
| [MAP-094] Multi-release reports | Users can explain two-snapshot bounds reliably. | Show which three-date histories are compatible with all observed rows. |
| [MAP-095] Team workspaces | The local bundle workflow has clear unmet needs and a separate privacy review. | Prototype the STAMP IV permission preview and STAMP III inventory on fictional projects. |
| [MAP-096] Research releases | Publication rights and independent review are documented. | Publish one self-contained model, its limitations and public reproduction package. |

---

**The first public proof of value is small.** Give someone the two delivery files and the C++ CLI. Let them see what changed, what remains ambiguous and how to verify the answer themselves. Build the rest of MAPP around that experience.

<!-- Published tasks. Preserve the MAP keys when updating checkboxes. -->

[MAP-001]: https://github.com/stamp-red/MAPP/issues/1
[MAP-002]: https://github.com/stamp-red/MAPP/issues/2
[MAP-003]: https://github.com/stamp-red/MAPP/issues/3
[MAP-004]: https://github.com/stamp-red/MAPP/issues/4
[MAP-005]: https://github.com/stamp-red/MAPP/issues/5
[MAP-006]: https://github.com/stamp-red/MAPP/issues/6
[MAP-007]: https://github.com/stamp-red/MAPP/issues/7
[MAP-008]: https://github.com/stamp-red/MAPP/issues/8
[MAP-009]: https://github.com/stamp-red/MAPP/issues/9
[MAP-010]: https://github.com/stamp-red/MAPP/issues/12
[MAP-011]: https://github.com/stamp-red/MAPP/issues/17
[MAP-012]: https://github.com/stamp-red/MAPP/issues/18
[MAP-013]: https://github.com/stamp-red/MAPP/issues/19
[MAP-014]: https://github.com/stamp-red/MAPP/issues/20
[MAP-015]: https://github.com/stamp-red/MAPP/issues/22
[MAP-016]: https://github.com/stamp-red/MAPP/issues/23
[MAP-017]: https://github.com/stamp-red/MAPP/issues/27
[MAP-018]: https://github.com/stamp-red/MAPP/issues/28
[MAP-019]: https://github.com/stamp-red/MAPP/issues/30
[MAP-020]: https://github.com/stamp-red/MAPP/issues/31
[MAP-021]: https://github.com/stamp-red/MAPP/issues/13
[MAP-022]: https://github.com/stamp-red/MAPP/issues/32
[MAP-023]: https://github.com/stamp-red/MAPP/issues/33
[MAP-024]: https://github.com/stamp-red/MAPP/issues/14
[MAP-025]: https://github.com/stamp-red/MAPP/issues/34
[MAP-026]: https://github.com/stamp-red/MAPP/issues/10
[MAP-027]: https://github.com/stamp-red/MAPP/issues/11
[MAP-028]: https://github.com/stamp-red/MAPP/issues/15
[MAP-029]: https://github.com/stamp-red/MAPP/issues/16
[MAP-030]: https://github.com/stamp-red/MAPP/issues/21
[MAP-031]: https://github.com/stamp-red/MAPP/issues/24
[MAP-032]: https://github.com/stamp-red/MAPP/issues/25
[MAP-033]: https://github.com/stamp-red/MAPP/issues/26
[MAP-034]: https://github.com/stamp-red/MAPP/issues/35
[MAP-035]: https://github.com/stamp-red/MAPP/issues/38
[MAP-036]: https://github.com/stamp-red/MAPP/issues/29
[MAP-037]: https://github.com/stamp-red/MAPP/issues/39
[MAP-038]: https://github.com/stamp-red/MAPP/issues/40
[MAP-039]: https://github.com/stamp-red/MAPP/issues/41
[MAP-040]: https://github.com/stamp-red/MAPP/issues/36
[MAP-041]: https://github.com/stamp-red/MAPP/issues/42
[MAP-042]: https://github.com/stamp-red/MAPP/issues/37
[MAP-043]: https://github.com/stamp-red/MAPP/issues/43
[MAP-044]: https://github.com/stamp-red/MAPP/issues/44
[MAP-045]: https://github.com/stamp-red/MAPP/issues/45
[MAP-046]: https://github.com/stamp-red/MAPP/issues/46
[MAP-047]: https://github.com/stamp-red/MAPP/issues/47
[MAP-048]: https://github.com/stamp-red/MAPP/issues/48
[MAP-049]: https://github.com/stamp-red/MAPP/issues/49
[MAP-050]: https://github.com/stamp-red/MAPP/issues/50
[MAP-051]: https://github.com/stamp-red/MAPP/issues/51
[MAP-052]: https://github.com/stamp-red/MAPP/issues/52
[MAP-053]: https://github.com/stamp-red/MAPP/issues/53
[MAP-054]: https://github.com/stamp-red/MAPP/issues/54
[MAP-055]: https://github.com/stamp-red/MAPP/issues/55
[MAP-056]: https://github.com/stamp-red/MAPP/issues/56
[MAP-057]: https://github.com/stamp-red/MAPP/issues/57
[MAP-058]: https://github.com/stamp-red/MAPP/issues/58
[MAP-059]: https://github.com/stamp-red/MAPP/issues/59
[MAP-060]: https://github.com/stamp-red/MAPP/issues/60
[MAP-061]: https://github.com/stamp-red/MAPP/issues/61
[MAP-062]: https://github.com/stamp-red/MAPP/issues/62
[MAP-063]: https://github.com/stamp-red/MAPP/issues/63
[MAP-064]: https://github.com/stamp-red/MAPP/issues/64
[MAP-065]: https://github.com/stamp-red/MAPP/issues/65
[MAP-066]: https://github.com/stamp-red/MAPP/issues/66
[MAP-067]: https://github.com/stamp-red/MAPP/issues/67
[MAP-068]: https://github.com/stamp-red/MAPP/issues/68
[MAP-069]: https://github.com/stamp-red/MAPP/issues/69
[MAP-070]: https://github.com/stamp-red/MAPP/issues/70
[MAP-071]: https://github.com/stamp-red/MAPP/issues/71
[MAP-072]: https://github.com/stamp-red/MAPP/issues/72
[MAP-073]: https://github.com/stamp-red/MAPP/issues/73
[MAP-074]: https://github.com/stamp-red/MAPP/issues/74
[MAP-075]: https://github.com/stamp-red/MAPP/issues/75
[MAP-076]: https://github.com/stamp-red/MAPP/issues/76
[MAP-077]: https://github.com/stamp-red/MAPP/issues/77
[MAP-078]: https://github.com/stamp-red/MAPP/issues/78
[MAP-079]: https://github.com/stamp-red/MAPP/issues/79
[MAP-080]: https://github.com/stamp-red/MAPP/issues/80
[MAP-081]: https://github.com/stamp-red/MAPP/issues/81
[MAP-082]: https://github.com/stamp-red/MAPP/issues/82
[MAP-083]: https://github.com/stamp-red/MAPP/issues/83
[MAP-084]: https://github.com/stamp-red/MAPP/issues/84
[MAP-085]: https://github.com/stamp-red/MAPP/issues/85
[MAP-086]: https://github.com/stamp-red/MAPP/issues/86
[MAP-087]: https://github.com/stamp-red/MAPP/issues/87
[MAP-088]: https://github.com/stamp-red/MAPP/issues/88
[MAP-089]: https://github.com/stamp-red/MAPP/issues/89
[MAP-090]: https://github.com/stamp-red/MAPP/issues/90
[MAP-091]: https://github.com/stamp-red/MAPP/issues/91
[MAP-092]: https://github.com/stamp-red/MAPP/issues/92
[MAP-093]: https://github.com/stamp-red/MAPP/issues/93
[MAP-094]: https://github.com/stamp-red/MAPP/issues/94
[MAP-095]: https://github.com/stamp-red/MAPP/issues/95
[MAP-096]: https://github.com/stamp-red/MAPP/issues/96
[MAP-097]: https://github.com/stamp-red/MAPP/issues/97
[MAP-098]: https://github.com/stamp-red/MAPP/issues/98
[MAP-099]: https://github.com/stamp-red/MAPP/issues/99
[MAP-100]: https://github.com/stamp-red/MAPP/issues/100
[MAP-101]: https://github.com/stamp-red/MAPP/issues/149
[MAP-102]: https://github.com/stamp-red/MAPP/issues/150
[MAP-103]: https://github.com/stamp-red/MAPP/issues/160
[MAP-104]: https://github.com/stamp-red/MAPP/issues/161
[MAP-105]: https://github.com/stamp-red/MAPP/issues/156
[MAP-106]: https://github.com/stamp-red/MAPP/issues/151
[MAP-107]: https://github.com/stamp-red/MAPP/issues/154
[MAP-108]: https://github.com/stamp-red/MAPP/issues/157
[MAP-109]: https://github.com/stamp-red/MAPP/issues/152
[MAP-110]: https://github.com/stamp-red/MAPP/issues/162
[MAP-111]: https://github.com/stamp-red/MAPP/issues/163
[MAP-112]: https://github.com/stamp-red/MAPP/issues/153
[MAP-113]: https://github.com/stamp-red/MAPP/issues/164
[MAP-114]: https://github.com/stamp-red/MAPP/issues/158
[MAP-115]: https://github.com/stamp-red/MAPP/issues/155
[MAP-116]: https://github.com/stamp-red/MAPP/issues/159
[MAP-117]: https://github.com/stamp-red/MAPP/issues/165
[MAP-118]: https://github.com/stamp-red/MAPP/issues/166
[MAP-119]: https://github.com/stamp-red/MAPP/issues/117
[MAP-120]: https://github.com/stamp-red/MAPP/issues/118
[MAP-121]: https://github.com/stamp-red/MAPP/issues/135
[MAP-122]: https://github.com/stamp-red/MAPP/issues/136
[MAP-123]: https://github.com/stamp-red/MAPP/issues/137
[MAP-124]: https://github.com/stamp-red/MAPP/issues/138
[MAP-125]: https://github.com/stamp-red/MAPP/issues/125
[MAP-126]: https://github.com/stamp-red/MAPP/issues/126
[MAP-127]: https://github.com/stamp-red/MAPP/issues/127
[MAP-128]: https://github.com/stamp-red/MAPP/issues/128
[MAP-129]: https://github.com/stamp-red/MAPP/issues/130
[MAP-130]: https://github.com/stamp-red/MAPP/issues/139
[MAP-131]: https://github.com/stamp-red/MAPP/issues/140
[MAP-132]: https://github.com/stamp-red/MAPP/issues/146
[MAP-133]: https://github.com/stamp-red/MAPP/issues/141
[MAP-134]: https://github.com/stamp-red/MAPP/issues/129
[MAP-135]: https://github.com/stamp-red/MAPP/issues/131
[MAP-136]: https://github.com/stamp-red/MAPP/issues/132
[MAP-137]: https://github.com/stamp-red/MAPP/issues/119
[MAP-138]: https://github.com/stamp-red/MAPP/issues/120
[MAP-139]: https://github.com/stamp-red/MAPP/issues/121
[MAP-140]: https://github.com/stamp-red/MAPP/issues/122
[MAP-141]: https://github.com/stamp-red/MAPP/issues/123
[MAP-142]: https://github.com/stamp-red/MAPP/issues/147
[MAP-143]: https://github.com/stamp-red/MAPP/issues/124
[MAP-144]: https://github.com/stamp-red/MAPP/issues/148
[MAP-145]: https://github.com/stamp-red/MAPP/issues/133
[MAP-146]: https://github.com/stamp-red/MAPP/issues/167
[MAP-147]: https://github.com/stamp-red/MAPP/issues/134
[MAP-148]: https://github.com/stamp-red/MAPP/issues/168
[MAP-149]: https://github.com/stamp-red/MAPP/issues/169
[MAP-150]: https://github.com/stamp-red/MAPP/issues/170
[MAP-151]: https://github.com/stamp-red/MAPP/issues/171
[MAP-152]: https://github.com/stamp-red/MAPP/issues/172
[MAP-153]: https://github.com/stamp-red/MAPP/issues/114
[MAP-154]: https://github.com/stamp-red/MAPP/issues/115
[MAP-155]: https://github.com/stamp-red/MAPP/issues/142
[MAP-156]: https://github.com/stamp-red/MAPP/issues/143
[MAP-157]: https://github.com/stamp-red/MAPP/issues/144
[MAP-158]: https://github.com/stamp-red/MAPP/issues/145
[MAP-159]: https://github.com/stamp-red/MAPP/issues/182
[MAP-160]: https://github.com/stamp-red/MAPP/issues/183
[MAP-161]: https://github.com/stamp-red/MAPP/issues/184
[MAP-162]: https://github.com/stamp-red/MAPP/issues/186
[MAP-163]: https://github.com/stamp-red/MAPP/issues/187
[MAP-164]: https://github.com/stamp-red/MAPP/issues/116
[MAP-165]: https://github.com/stamp-red/MAPP/issues/173
[MAP-166]: https://github.com/stamp-red/MAPP/issues/174
[MAP-167]: https://github.com/stamp-red/MAPP/issues/175
[MAP-168]: https://github.com/stamp-red/MAPP/issues/176
[MAP-169]: https://github.com/stamp-red/MAPP/issues/177
[MAP-170]: https://github.com/stamp-red/MAPP/issues/178
[MAP-171]: https://github.com/stamp-red/MAPP/issues/179
[MAP-172]: https://github.com/stamp-red/MAPP/issues/180
[MAP-173]: https://github.com/stamp-red/MAPP/issues/181
[MAP-174]: https://github.com/stamp-red/MAPP/issues/185
[MAP-175]: https://github.com/stamp-red/MAPP/issues/230
[MAP-176]: https://github.com/stamp-red/MAPP/issues/231
[MAP-177]: https://github.com/stamp-red/MAPP/issues/232
[MAP-178]: https://github.com/stamp-red/MAPP/issues/233
[MAP-179]: https://github.com/stamp-red/MAPP/issues/234
[MAP-180]: https://github.com/stamp-red/MAPP/issues/235
[MAP-181]: https://github.com/stamp-red/MAPP/issues/236
[MAP-182]: https://github.com/stamp-red/MAPP/issues/237
[MAP-183]: https://github.com/stamp-red/MAPP/issues/238
[MAP-184]: https://github.com/stamp-red/MAPP/issues/239
[MAP-185]: https://github.com/stamp-red/MAPP/issues/240
[MAP-186]: https://github.com/stamp-red/MAPP/issues/241
[MAP-187]: https://github.com/stamp-red/MAPP/issues/242
[MAP-188]: https://github.com/stamp-red/MAPP/issues/243
[MAP-189]: https://github.com/stamp-red/MAPP/issues/244
[MAP-190]: https://github.com/stamp-red/MAPP/issues/245
[MAP-191]: https://github.com/stamp-red/MAPP/issues/246
[MAP-192]: https://github.com/stamp-red/MAPP/issues/247
[MAP-193]: https://github.com/stamp-red/MAPP/issues/248
[MAP-194]: https://github.com/stamp-red/MAPP/issues/249
[MAP-195]: https://github.com/stamp-red/MAPP/issues/250
[MAP-196]: https://github.com/stamp-red/MAPP/issues/251
[MAP-197]: https://github.com/stamp-red/MAPP/issues/252
[MAP-198]: https://github.com/stamp-red/MAPP/issues/253
[MAP-199]: https://github.com/stamp-red/MAPP/issues/259
[MAP-200]: https://github.com/stamp-red/MAPP/issues/260
[MAP-201]: https://github.com/stamp-red/MAPP/issues/261
[MAP-202]: https://github.com/stamp-red/MAPP/issues/262
[MAP-203]: https://github.com/stamp-red/MAPP/issues/263
[MAP-204]: https://github.com/stamp-red/MAPP/issues/264
[MAP-205]: https://github.com/stamp-red/MAPP/issues/290
[MAP-206]: https://github.com/stamp-red/MAPP/issues/291
[MAP-207]: https://github.com/stamp-red/MAPP/issues/292
[MAP-208]: https://github.com/stamp-red/MAPP/issues/293
[MAP-209]: https://github.com/stamp-red/MAPP/issues/294
[MAP-210]: https://github.com/stamp-red/MAPP/issues/295
[MAP-211]: https://github.com/stamp-red/MAPP/issues/296
[MAP-212]: https://github.com/stamp-red/MAPP/issues/297
[MAP-213]: https://github.com/stamp-red/MAPP/issues/298
[MAP-214]: https://github.com/stamp-red/MAPP/issues/299
[MAP-215]: https://github.com/stamp-red/MAPP/issues/374
[MAP-216]: https://github.com/stamp-red/MAPP/issues/381
[MAP-217]: https://github.com/stamp-red/MAPP/issues/385
[MAP-218]: https://github.com/stamp-red/MAPP/issues/394
