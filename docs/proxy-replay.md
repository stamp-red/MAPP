# Deliberate local request replay (MAP-193)

The native Proxy **Replay** tab opens a terminal HTTP history row as a draft.
Opening, previewing, cancelling an unsent draft, reopening a project and
viewing history do not send network traffic. The operator reviews the pinned
destination, method, target, selected application headers, body bytes and
protocol, then confirms one send. The response is recorded as a new linked
exchange; the source row is not overwritten. The tab compares the projected
original and replay responses after both have terminal outcomes.

History is deliberately incomplete source material. It redacts every query
value and Cookie, Authorization and unapproved header values, and it does not
retain HTTP body bytes. The editor preloads only approved benign header
values. It shows missing header names, leaves the body empty, and blocks a
`?[redacted]` target. The operator must enter chosen query/cookie/header/body
bytes or intentionally omit them, explicitly confirm the final body decision,
and preview the final request before sending. The preview is transient in the
private desktop session. It is cleared with its undo history after a send,
cancel, stop, process failure or project switch. Normal history, frozen
revisions and exports keep the existing redaction policy; they do not claim
to preserve the selected secret bytes. A deliberately re-entered cookie or
benign header is sent to the authorized owned origin and is not copied into
saved history.

The local CLI/controller uses the existing project writer, loopback listener,
client authorization, route scope, destination pin and origin TLS verification.
It issues a separate random one-use replay credential bound to the current
project, listener generation, selected source, exact method/target/authority,
ordered headers and bounded body hash. The captured client's proxy credential
is never reused. The project commits a command/source send intent before the
credential is offered, then atomically links a new capture row before any
origin application byte. If capture scope excludes the request or storage
cannot admit the linked row, forwarding fails. No replay command can widen
the configured route, change Host/CONNECT authority, send a WebSocket Upgrade,
or add framing, proxy-authentication or client-provenance headers.

One command ID authorizes at most one attempt. A valid repeated `REPLAY SEND`
with that ID returns `replay-command-already-used`, even if its draft is
identical; it never resends. An invalid draft is rejected during validation
without a send. `REPLAY STATUS <id>` is a read-only lookup of the
prior project-scoped intent and linked exchange, including after restart. An
unlinked reserved intent is `outcome_unknown`. A linked row that has left
bounded history can still report its ID, while response fields are marked
unavailable. This is at-most-once local submission; a transport failure or
crash can leave the origin outcome uncertain. A new attempt needs a fresh
deliberate confirmation and command ID. Cancelling an in-flight replay closes
the matching client and proxy session and records incomplete history if any
bytes had been admitted; bytes already received by the origin cannot be
retracted. The bounded journal may later evict old comparison rows; replay
admission itself preserves its selected source or fails before forwarding.
This local refusal is a conservative milestone limit. The accepted future
authenticated service control contract in `proxy-architecture.md` still
requires the same canonical payload and command ID to return the prior result
and a changed payload to conflict; it also requires a separate `replay.send`
grant. This local editor does not claim those installed-service capabilities.

Direct HTTP/1.1, verified inspected HTTPS with HTTP/1.1, and verified
inspected HTTPS with a single empty-body HTTP/2 stream are supported in the
local product. HTTP/1.1 body input is capped at 64 KiB and sent only after
complete framing and hash validation. HEAD is handled without waiting for a
body. H2 request bodies, raw CONNECT/tunnel replay, WebSocket handshakes and
frames, redirects and automatic retry are unsupported in this editor. The
normal installed Linux service still refuses nonloopback proxy Start until
the separate MAP-210 destination-policy gate; this milestone does not deploy
remote replay or grant service `replay.send` permissions.

The owned synthetic acceptance runs with
`ctest --test-dir build/core-debug -R '^proxy_product_replay$' --output-on-failure`
and `ctest --test-dir build/desktop-debug -R '^desktop_proxy_product_e2e$'
`--output-on-failure`. It checks exact origin bytes and one application
request, direct and inspected H1/H2, HEAD, cancelled slow response, duplicate
send refusal, restart status, linked paired history, UI double-click and
project-switch privacy. Schema 13 projects migrate transactionally to schema
14, preserving existing rules and history; older binaries reject schema 14.
The Linux/Windows exact-head CI and independent review results belong in the
private review receipt. macOS compatibility remains with PingPlus.
