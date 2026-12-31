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

This milestone covers the local HTTP/1.1 product path, including verified
HTTPS inspection for a configured test client. Message editing, desktop
controls, HTTP/2, WebSocket interception, and the installed authenticated
self-hosted Linux service are later roadmap tasks. The cross-platform test
results for this change are recorded in its PR and review package.
