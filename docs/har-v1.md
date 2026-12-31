# Saved archives · review-v1

This is the field policy for a local, offline subset of HAR 1.2. The [historical HAR draft](https://webperfwg.org/specs/HAR/Overview.html) supplies the field names. This policy defines MAPP's own acceptance rules. It does not claim general HAR compatibility. The [checkout archive](../fixtures/har-v1/checkout.har) is entirely fictional.

## Compare saved records

Start with a new project file for this [synthetic example](../fixtures/har-v1/bodies.har). Use the revision number printed by import if the project already contains snapshots.

```sh
mapp import fixtures/har-v1/bodies.har --policy review-v1 --project delivery.db --approve 1 GET delivery approve --approve 3 GET delivery omit --approve 6 GET delivery approve
mapp compare-saved delivery.db 1 1 1 6
mapp compare-saved delivery.db 1 3 1 6
```

Each `--approve` gives one source ordinal, expected method, local label and body decision for this file. Labels accept 1–128 ASCII letters, digits, dots, underscores or hyphens. Use `approve`, `omit`, `redacted` or `truncated` for the body. Review decisions apply to this invocation only. Without any decisions, all valid entries are excluded. The summary gives the saved revision, admitted and skipped counts, and each skipped ordinal and reason. Protect the local database because it contains approved text.

The four numbers after the database name select the left revision and original ordinal, then the right revision and original ordinal. Both may come from the same revision. The first comparison above finds different bodies at positions 1 and 6. The second reports an incomplete comparison because position 3 has a removed body. The command displays source positions, statuses and body states. It never prints saved text or follows a URL.

Both status and exact saved body text must agree for exit 0. A known difference with complete evidence returns 1. Unavailable selections or required bodies return 3, even if a status differs. Invalid arguments or archives return 2. Storage or read failures return 4. A successful import returns 0 even if some entries were excluded.

## Before retaining a row

Read UTF-8 JSON with one `log` object, version `1.2` and an `entries` array. Use the original one-based array position as the source ordinal, including rejected and excluded positions. Process in source order. Never open a URL or modify the source. Stop on malformed JSON or an unsupported archive version. Refuse ambiguous duplicate object keys.

1. Reject an invalid entry before applying the selection policy. Require request and response objects, a method token, an integer status from 100 through 599 and a finite nonnegative duration in milliseconds. Reject invalid types for selected fields. Other HAR fields are optional for this subset.
2. Exclude an otherwise valid row unless the local review for this exact input approves its ordinal, route label and method. The method vocabulary is GET, HEAD and POST. An unsupported method is excluded. No archive member grants permission. Never derive a label by copying a URL or a path segment.
3. Build a new record from the allowlist below. Approve body text separately for each ordinal. Revoke prior approvals when the source changes. The default is no approval. Approval to retain a value locally does not authorize export.

Apply the same exclusions to storage, indexes, caches, previews and diagnostics. Diagnostics may count reasons and identify source ordinals. Never include a rejected value, unknown key name, source path or raw JSON fragment. Treat approved text as inert data. No automatic uploads.

## Selected saved fields

The default review and CLI still omit all headers. The optional C++ `DetailReview` selects individual header positions for an exact local archive. It requires the ordinary row approval as well. A nonempty detail selection uses the `review-details-v1` policy. Do not select sensitive fields.

Key the selection by one-based entry ordinal. For each request or response header, specify its one-based array position, exact name and either `FieldPermission::keep` or `FieldPermission::redact`. The latter is the default. Match names exactly at import. A name mismatch or absent position leaves the reviewed name marked missing. The redacted state keeps only the reviewed name and position. A present value can be the empty string. An unselected field leaves no record. Order comes from the source array, even if several positions share the same name.

The importer always removes values for `Authorization`, `Proxy-Authorization`, `Cookie`, `Set-Cookie` and `X-API-Key`, regardless of case. It also removes values for non-token names. A malformed selected name or a non-string value selected for retention rejects the row.

## Approved case IDs

To retain a case ID, set `details[ordinal].case_id = true` in the C++ `DetailReview` for the reviewed input and approve the row as usual. The default importer and CLI omit IDs. Approval of the body, timing or headers alone does not select an ID.

Only the direct `entry._mappCaseId` extension is eligible. A selected value must be a string of 1–128 ASCII letters, digits, dots, underscores or hyphens. Keep its exact spelling and case. A malformed selected value rejects the row. A missing member leaves the row without an ID. Never derive one from a URL, route, timestamp or ordinal.

After reopening, `row.case_id` contains the value, source field and `review-details-v1` policy when present. Two records may have the same ID. Each keeps its own revision and one-based source ordinal. Run `ctest --preset core-debug -R '^saved_case_ids$' -V` to verify the pinned [delivery examples](../fixtures/delivery-v1/README.md), sorted views and omitted values on disk.

## Approved timing

The default importer omits absolute times and individual phases. For a separately approved saved entry, set `details[ordinal].timing = true` alongside ordinary row approval. This selects only `startedDateTime` and the seven standard phases. Each may be absent.

Use an explicit offset in `YYYY-MM-DDThh:mm:ss[.fraction]Z` or replace `Z` with `±hh:mm`. The importer checks calendar dates, hours 00–23 and minutes and seconds 00–59. It accepts one to nine fractional digits when a fraction is present. It keeps the spelling, precision and offset, and aligns times using UTC seconds and nanoseconds independently of the computer's time zone.

Phase values are in milliseconds. An omitted phase or `-1` means unknown. Zero records a measurement. A malformed selected time, nonnumeric phase or other negative phase rejects the entry. `Timing::phase_total_ms()` sums blocked, DNS, connect, send, wait and receive only when all six are known. SSL is part of connect and remains separately inspectable. The recorded `entry.time` stays independent even if the phase total is unknown or differs. Run `ctest --preset core-debug -R '^saved_timing$'` for the offline acceptance test.

## Field matrix

`entry` abbreviates one member of `log.entries`. A container decision applies to all descendants unless a more specific row overrides it. The table covers the [example](../fixtures/har-v1/checkout.har) and the remaining standard fields. Unlisted fields are unsupported at every depth. Unsupported values never enter the saved record.

| Source | Decision | Saved representation or reason |
| --- | --- | --- |
| `log`, `log.version`, `log.entries` | Transform | Validate the envelope. Record the policy version and source ordinals. |
| `log.creator`, `log.browser`, `log.pages`, `log.comment` | Omit | Drop software names and versions, page groups, titles, page timings and comments. |
| `entry.request`, `entry.response`, `entry.response.content` | Transform | Traverse these containers only for the selected fields below. |
| `entry.request.method` | Retain | Keep the approved uppercase token unchanged. |
| `entry.request.url` | Omit | Keep only the independently assigned local route label. Discard all address components. |
| `entry.response.status` | Retain | Keep the integer status. |
| `entry.time` | Retain | Keep elapsed milliseconds. Zero is observed. |
| `entry.response.content.mimeType` | Transform | Take the part before the first semicolon, trim ASCII spaces and tabs and lowercase ASCII. Keep only text/plain or application/json. Other types are unsupported. Absence means unavailable. |
| `entry.response.content.text` | Conditional | Use the body rules below. Store only explicitly approved, supported, complete text. |
| `entry.response.content.encoding` | Unsupported | Any explicit encoding, including base64, prevents text retention. Do not decode. |
| `entry.response.content.size`, `entry.response.content.compression` | Omit | Size metadata cannot prove that the text is present or complete. |
| `entry.startedDateTime` | Omit | Absolute times require separate [timing approval](#approved-timing). |
| `entry.pageref`, `entry.serverIPAddress`, `entry.connection`, `entry.cache`, `entry.timings` | Omit | Drop page and connection links, addresses, cache data and individual timing phases. |
| `entry.request.httpVersion`, `entry.response.httpVersion`, `entry.response.statusText`, `entry.response.redirectURL` | Omit | No protocol labels, reason phrases or redirect targets. |
| `entry.request.headers`, `entry.response.headers`, `entry.request.cookies`, `entry.response.cookies` | Omit | Drop every name, value and attribute, including repeated values. |
| `entry.request.queryString`, `entry.request.postData` | Omit | Drop names, values, text, file names, formats and parameter metadata. |
| `entry.request.headersSize`, `entry.request.bodySize`, `entry.response.headersSize`, `entry.response.bodySize` | Omit | No request or response byte totals. |
| `entry.comment` and every nested `comment` | Omit | Free text may identify the source. |
| `entry._mappCaseId` | Conditional | Omit unless the exact entry has [case ID approval](#approved-case-ids). |
| `entry._note` and all unrecognized extensions | Unsupported | Drop the entire subtree. Never treat vendor fields as approval. |

## Body decisions in order

1. If the review records a prior redaction, mark the body **removed**. Never infer removal from placeholder spelling.
2. If content or text is absent, mark the body **unavailable**.
3. If the review withholds body permission, mark the body **removed**.
4. An approved but explicitly encoded body or one without a supported media type is **unsupported**.
5. If the review flags truncation, record **truncated** without keeping a prefix.
6. Otherwise retain the decoded JSON string exactly as UTF-8. An approved empty string is **present and empty**.

Only present text participates in a required body comparison. Any other state leaves that comparison incomplete, even when both sides have the same reason.

The [six-row comparison fixture](../fixtures/har-v1/bodies.har) uses the minimal review-v1 subset. Its local review approves GET and the label `delivery-options` on all six rows. Withhold text on row 3, mark row 5 truncated and approve text elsewhere. The expected results in order are present empty, unavailable, removed, unsupported, truncated and present `express`. The two present values differ. Each agrees with itself. All 32 other ordered pairs are incomplete. `compare_body_text` tests exact saved text without normalizing line endings.

## Body representation

`Record::representation()` describes the source of approved text. The usual HAR import gives `exported_text`. Code that reviews a separate byte-preserving export may supply its independently approved octets in `details[ordinal].evidence = PreservedBytes{bytes}`. Bind both inputs to the exact same saved entry. Use `DerivedDisplay{}` when the export contains a transformed display string. These decisions come from the trusted caller. No archive member grants them.

`compare_body_text` still compares just the printed strings. Only `preserved_bytes` provides a borrowed view through `original_bytes()`. A zero-length view means the source supplied an empty body. An absent view means no original bytes are available. Never reconstruct bytes from text. Missing, removed, unsupported and truncated bodies discard all supplied evidence. Explicit encoding in the HAR remains unsupported.

The per-entry and whole-archive byte ceilings also bound the supplied byte evidence separately. An oversized original excludes that row. Exceeding the aggregate evidence budget rejects the import. Run `ctest --preset core-debug -R '^body_source$'` to exercise these rules after reopening a project.

## Hand-checked example

For this exact fixture the local reviewer approves all four rows with the label `delivery-options`, and body text on rows 1, 3 and 4 only. Each retained row has method GET, status 200, duration 12 ms and media type text/plain. The source ordinals distinguish otherwise identical metadata.

| Ordinal | Body state | What remains |
| --- | --- | --- |
| 1 | Present | The seven letters of `express` and a final LF. The extra vendor note is unsupported. |
| 2 | Removed | The field exists, but is redacted by policy. No text or replacement string survives. |
| 3 | Unavailable | No text was supplied. The size of eight is irrelevant. |
| 4 | Unsupported | An encoding was supplied. No encoded or decoded bytes survive. |

Run `ctest --preset core-debug -R har_policy` after the [headless build](toolchain.md). This checks matrix coverage and the four source cases.

## Exporter layouts

The seven fictional delivery observations in [before.har](../fixtures/delivery-v1/before.har)
and [interop-with-pages.har](../fixtures/delivery-v1/interop-with-pages.har) retain the same
entry order and selected values. The second file adds an optional page group, references
that page from the entries, includes synthetic vendor extensions at several depths and
reverses JSON object member order. Array order is unchanged.

Run `ctest --preset core-debug -R '^har_interop$'` after the headless build. The offline
test makes a fresh `review-v1` approval for each exact input, imports both into distinct
projects and reopens them. Both must match all seven independently specified records,
their route index and empty exclusion list. It checks diagnostics and project artifacts
for omitted page and vendor metadata. A separate local control changes one approved
status and must yield that difference. Neither source archive is modified.

This verifies these two fictional layouts against the default field policy, not general
HAR or particular exporter compatibility. No URL is followed, no case ID is approved
for storage, and the distinct layout is not added to the six-file `delivery-v1` field
selection.

## Bounded import

Pass a binary input stream and an ordinal review function to [`mapp::har::import_archive`](../libs/import/include/mapp/har.hpp). The caller must bind the review to the exact file and provide trusted route labels of 1–128 bytes. Do not reuse a review across different inputs. With no review, every valid entry is excluded.

The default ceilings are 128 MiB per archive, 100,000 entries and 1 MiB per entry. Count the raw JSON bytes of each entry, including interior whitespace and omitted fields, excluding adjacent delimiters and whitespace. The reader processes one entry at a time. An entry over its limit gets an `oversize` reason before field validation and approval. The next ordinal stays unchanged. A valid row with no matching approval is `excluded`. A malformed observation in otherwise valid JSON is `invalid`.

Archive limits take precedence over individual rejections. More than 32 nested containers, 4,096 keys per object, 256 decoded bytes per key, 2 MiB per decoded string or 128 bytes per number stops the entire import. Malformed JSON, repeated keys, unsupported versions and stream failures also discard the staged result. The reader accepts UTF-8 without a BOM and requires integer notation for status.

Only approved records, an index of route labels to source ordinals and numeric ordinals with reason codes survive in memory. The API does no disk writes. Run `ctest --preset core-debug -R har_import` to regenerate the [accounting file](../fixtures/har-v1/README.md#accounting), compare every retained field, index and diagnostic against the expected values, and check the original bytes.
