# Project match and replace (MAP-192)

The native Proxy **Rules** tab and `mapp proxy serve` use one ordered rule set
stored in the current project. The serving CLI is the sole writer while the
listener runs. Apply, enable or disable, reorder, undo and redo publish a new
revision for subsequent HTTP requests, HTTP/2 streams or WebSocket messages.
One in-flight message keeps its original revision until it finishes. Rule
state reopens with the project; a stale revision, second writer or invalid
rule is refused. Snapshot history is bounded to 64 revisions and 2 MiB.
Projects migrate transactionally from schema 12 to 13 without replacing their
identity or saved live history. Older binaries refuse the newer schema.

Each rule has a unique ID, target, enabled state, literal find and replace
values, and project-bound host, port, path, method, status and media selectors
where that information exists. Selectors match the **original** message;
later replacements see earlier replacements in the listed order. At most 16
rules are saved, with 256-byte find and replacement values, a 64 KiB selected
text body, and a bounded number of replacements. A find value equal to its
replacement is refused as a no-op. No regular expressions or
backreferences run. Preview uses the same policy engine and reports the
ordered matching IDs, proposed bytes and revision for the supplied complete
fixture. A preview of a field alone does not establish that a live message
has complete safe framing. The runtime validates framing before applying a
body rule.

Automatic header rules reject routing, authentication, connection, framing,
WebSocket handshake and client provenance fields, including Host,
Proxy-Authorization, Content-Length, Forwarded and Sec-WebSocket-*.
They cannot change a destination. HTTP Upgrade request and 101 response
headers are excluded from automatic HTTP rules; a field-only preview for a
GET path can match even when that live GET is a WebSocket Upgrade. WebSocket
**text messages** can be selected in either direction; binary messages and
control frames are unchanged. Invalid UTF-8 text fails before forwarding.

Selected HTTP body rules require a complete, identity-encoded, known-length
text body of at most 64 KiB. Unsafe or incomplete selected bodies fail before
partial publish. Unselected large, binary and SSE transfers retain their
incremental forwarding path. `text/event-stream`, including case and optional
whitespace before parameters, is never selected for body replacement.
Length-changing edits update HTTP/1.1 Content-Length or HTTP/2 DATA length
and remove stale integrity fields. Existing HTTP history stores original and
transmitted request and received and delivered response **headers and body
length metadata**; it does not retain HTTP body content. WebSocket content
appears in its separate original/transmitted journal only after explicit
retention opt-in, subject to the configured limit.

With interception on, the transient VIEW shows the normalized pre-rule
source and the exact rule-staged bytes before FORWARD. A manual edit replaces
those staged bytes; REVERT restores the normalized source, so automatic rules
are not silently applied again after review. Selected HTTP bodies are prepared
and staged while queued before FORWARD can succeed. Preparation, timeout,
drop and stop remain bounded. The transient view can contain application
secrets and belongs on a private operator console; saved history and normal
status keep their existing redaction policy.

These rules operate in the existing authorized local product workflow. The
installed service still requires its separate destination-policy and remote
Start acceptance before nonloopback client forwarding is available.

Use owned fixtures to reproduce the product behavior with
`ctest --test-dir build/core-debug -R '^proxy_(rewrite|product_rewrite)$' --output-on-failure`.
The product test checks request and response H1/H2 bytes, paused review and
revert, WebSocket text and binary behavior, saved revisions, and streaming
preservation. The native desktop test exercises the Rules tab against an owned
origin. Platform and exact-head CI results belong to the review receipt.
