# Bounded interception queue (MAP-185)

The local proxy starts with interception off. A project-bound private scope
file must explicitly include a request or response for interception; the
authenticated access gate and route policy still decide whether the client
may reach the origin. `INTERCEPT ON` arms those rules. It does not grant a new
destination, change certificate trust, or inspect an opaque CONNECT tunnel.

An authorized request pauses after validation and capture admission, before
origin application bytes are sent. A final origin response pauses after its
headers are received and recorded, before any response bytes are delivered to
the client. Each queued item has a listener-generation-bound ID, phase and a
small projected description. The displayed target is query-redacted, bounded
to 512 ASCII characters, and non-ASCII wire bytes use percent escapes.
`INTERCEPT LIST` shows those descriptions, not body bytes, credentials or raw
headers. The usual capture policy still omits body content from saved history.

## Scoped editing (MAP-186)

The local CLI exposes an explicit, transient editor for a selected paused
message. Queue items include a revision. `INTERCEPT VIEW ID REV` returns the
parsed and normalized source and current staged headers as Base64, plus a
change flag and first differing byte position. It marks source wire octets
unavailable because the HTTP parser does not retain them. This explicit view
may contain application credentials and must be kept on a private operator
console; the queue list and saved history retain their redacted projections.
The view also reports the remaining pause lifetime. A stale ID or revision
cannot read or mutate another queued item.

`INTERCEPT EDIT ID REV HEADER NAME VALUE_B64` sets one end-to-end field;
`REMOVE NAME` removes one; `STATUS CODE` changes a final response code;
`RAW HEADER_B64` replaces the complete parsed HTTP/1.1 header;
`REVERT` restores the normalized source header and any prepared source body.
Each accepted edit advances the revision, so subsequent commands use the
returned value. `~` represents an empty Base64 value. The raw editor is a
header editor; binary body bytes use the separate `BODY BODY_B64` action.
`INTERCEPT VIEW` exposes source and staged bodies and their first differing
byte only after explicit preparation. HTTP editor body bytes are never stored
in project history, diagnostics, or evidence exports. Saved HTTP paired history
records separate original/transmitted and received/delivered metadata with
body lengths and omission ranges, not exact body bytes.

For body editing, issue `INTERCEPT PREPARE ID REV`, then poll `VIEW` until
`body_ready` is true. Preparation reads only a known, nonchunked body of at
most 1 MiB into the private paused session. It never forwards while waiting;
`FORWARD` reports `intercept-body-preparing` until complete. Unknown length,
chunked, trailer-bearing, SSE, HEAD and no-body response formats cannot be
prepared. They remain eligible for header-only edits and ordinary incremental
forwarding. `BODY BODY_B64` replaces a prepared body, rebuilds Content-Length,
and removes stale Content-Encoding and common integrity fields. An encoded
source remains visible in the transient source view. The edited output uses
identity encoding. A failed edit does not advance the revision or forward.

Method, target, Host, proxy credentials, connection controls, transfer
framing, trailers, Expect, Content-Encoding and Content-Range cannot be changed
through the header editors. Invalid field bytes, ambiguous framing, oversized
headers and body edits outside the bounded format are rejected. Final
response status edits exclude informational, no-body and partial-content
status codes, and cannot change an originally bodyless, ranged or HEAD
response status. Route
and project authorization still precede the pause. Timeout, OFF, DROP and
shutdown close a paused item, including one preparing a body. No editor
operation authorizes a new destination or weakens origin certificate checks.
An origin read failure or truncated client upload during preparation records
an incomplete transfer with its observed byte count; a paused-item timeout or
operator cancellation remains a separate outcome.

`INTERCEPT FORWARD ID` and `INTERCEPT DROP ID` resolve one item while the rest
remain paused. The `ALL` forms resolve the current queue in one serialized
operation. Explicit DROP closes the client without inventing an origin
response and records a dropped outcome for an admitted capture. For a
response-phase drop, the actual received origin response stays paired in
history, with no delivered response, when capture was admitted.
`INTERCEPT OFF` drops every queued item and then lets subsequent authorized
traffic proceed without pausing. It never silently forwards a queued item.

The queue is bounded by `--intercept-queue-limit` (1–16, default 16) and by
the listener connection limit. A full queue closes the newly selected
exchange; a request rejected this way has no origin application bytes. Where
request capture was admitted, history records the drop. Capture-excluded
traffic still obeys interception rules but has no saved history row by policy.
`--intercept-timeout-ms` sets the pause limit (100–30000 ms,
default 30000 ms). Timeout and client disconnect cancel the queued item.
Stopping the listener cancels any unresolved items and releases its sockets.
These outcomes are distinct from a successful forward and from capture body
limits. A paused client's disconnect can be recognized by the bounded pause
timeout rather than immediately; the item cannot survive that bound.

The local HTTP/1.1 product path includes verified HTTPS inspection for a
configured test client. The native Proxy tab exposes these controls for that
local project. The [WebSocket relay](proxy-websocket.md) uses bounded logical
message editing under the same explicit scope and interception switch.
The installed authenticated self-hosted Linux service remains a separate
roadmap task. Cross-platform results are recorded in each PR and review package.
