# Saved application events v1

The [sample checkout app](../fixtures/events-v1/checkout.py) writes an offline
[JSONL transcript](../fixtures/events-v1/checkout.jsonl). Each physical line
contains one UTF-8 JSON object. Use LF or CRLF. A final LF is optional. Line
numbers start at one and include rejected records. The importer opens no
connections, follows no URLs and treats text as inert data.

## Fields and local review

Supply a new `mapp::events::Review` for the exact input. Each decision names the
line number, expected protocol and approved stream label. Approval covers the
direction. Timing and data require separate decisions. The default admits
nothing. Ignore unknown fields, including URLs, headers, comments and any
claim of approval inside the file.

| Member | Rule |
| --- | --- |
| `format` | Required string `events-v1`. |
| `protocol` | Required string `websocket` or `sse`. |
| `stream` | Required label of 1–128 ASCII letters, digits, dots, underscores or hyphens. Both label and protocol must match the local review exactly. |
| `direction` | Required `sent` or `received`, from the application's perspective. SSE accepts only `received`. |
| `at`, `end` | Optional observation and end timestamps. Set `timing = true` to select them. Use the [HAR time format](har-v1.md#approved-timing). Preserve the spelling, precision and offset. When both are present the end cannot precede the observation. Missing times stay unknown. |
| `data` | Optional string. Apply the [HAR body decisions](har-v1.md#body-decisions-in-order) to text. Only approved, present text is stored. An approved empty string is present. |
| `encoding` | Any explicit string signals unsupported encoding. Never decode it. |

For a local C++ import, open the file in binary mode and supply the review
to `project.import_events(input, review)`. A successful call creates one
immutable `EventRevision` under `review-events-v1`. Calling it again is a
new import. After reopening, use `project.event_revisions()` to list the saved
transcripts in import order, `project.latest_events()` to find the newest one
and `project.load_events(key)` to read it. The desktop [event viewer](desktop.md#event-conversations)
can inspect any of those revisions. `events::import_transcript` also works in memory.
`Transcript::records` holds each event or rejection in source order.
`groups()` returns the admitted ordinals for each protocol and label in that
same order. Neither a timestamp nor a direction can reorder a stream.

## Errors and limits

A malformed object, duplicate key, invalid selected field or blank line
gives `entry.invalid`. A valid line without matching approval gives
`entry.excluded`. A line over the entry budget gives `entry.oversize`.
Only the ordinal and reason survive for these lines. Use `reason_code`
from `mapp/import_revision.hpp` to present them.

The default `har::Limits` allow 128 MiB of input, 100,000 lines and 1 MiB per
line excluding LF. All bytes count toward the total. Oversized lines are
drained within the total budget. Exceeding the total, line count or shared
JSON parser limits aborts the import. A read failure or cancellation also
leaves the previous revision intact.

## Reproduce the checkout example

Run `ctest --preset core-debug -R '^saved_events$' -V`. The setup test checks
the fixture byte for byte against the Python sample app. The [C++ test](../tests/events.cpp)
imports the file once into a new project, then verifies it after reopening.

| Approved stream | Source lines | End recorded on the final event |
| --- | --- | --- |
| WebSocket cart | 1, 3, 5, 7 | `2026-01-02T11:00:04+01:00` |
| SSE shipping | 2, 4, 6 | `2026-01-02T10:00:03.123456789Z` |

Line 3 withholds data and time. Line 4 has no data. Line 5 has an approved
empty string. Line 6 is truncated and line 7 is encoded. A second input
damages line 2 and withholds line 1. Its partial revision retains shipping
lines 4 and 6. The original revision still holds all seven events.
