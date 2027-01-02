# Local WebSocket relay and history (MAP-190)

The local `mapp proxy serve` listener accepts an HTTP/1.1 `ws://` Upgrade from
the explicitly configured, token-authenticated client. Inspected `wss://` uses
an authorized CONNECT, a client-trusted project inspection CA, and separately
verified origin TLS. The origin's certificate chain and hostname must pass the
configured trust policy. The relay completes the origin's valid 101 before
returning a 101 to the client. It does not treat an arbitrary HTTP `Upgrade`
as a WebSocket request. Project scope and the pinned destination apply before
application bytes reach the origin. The direct `ws://` path rejects bad auth,
target/Host mismatch, malformed Upgrade, or denied route before dialing.
Inspected `wss://` may establish its verified TLS origin during CONNECT, but
an excluded inner Host/path sends no origin application request.
The configured header limit counts decrypted origin 101 wire bytes through
the terminating CRLFCRLF, including whitespace that an HTTP parser trims.
An oversized origin response fails before the client upgrade.

Boost.Beast 1.93.0 parses and serializes each hop. Client and origin can
negotiate `permessage-deflate` independently. History and interception operate
on complete **logical** text or binary messages after fragment reassembly and
decompression; forwarding can refragment and recompress. Frame boundaries and
compressed wire octets are not represented as immutable originals. Ping, pong,
and close control frames are handled by the WebSocket streams. Ping/pong and
close reasons are exercised against the owned echo peer; the message journal
does not list control frames as text/binary messages. A received close code and
reason are passed to the opposite hop where a close handshake is possible.
The origin-selected subprotocol must exactly match one case-sensitive client
offer.

`WS HISTORY` exposes project-scoped connection ID, exchange ID, per-connection
message order, direction, text/binary kind, original and transmitted sizes,
availability, outcome, and timing. A separate durable WebSocket journal remains
paired with its HTTP 101 exchange and reopens with `mapp proxy ws-reopen
--project FILE`. Its entries are not imported HTTP exchanges. The native Proxy
tab polls the recent 16 logical messages from the project's sole CLI writer;
selecting a row shows separate original and transmitted availability and, if
retained, UTF-8 text and hex bytes. The desktop opens the project read-only
while the CLI owns its writer. The desktop view is live; offline WebSocket
journal reopen is available through the CLI.

Content retention starts **off**. The private `--ws-retain-payload yes` option
or desktop checkbox opts the project session in to at most 64 KiB of original
and transmitted content per logical message. An installed service may set a
smaller per-direction retained-byte limit; the smaller limit applies to both
fields. A longer authorized transfer continues in full, while history marks
each truncated field
`truncated-by-limit` with its actual logical byte count. Capture exclusion
forwards but stores no payload; request-capture exclusion creates no message
rows. Default omission and response-capture exclusion use
`omitted-by-policy`. A dropped or cancelled message has no invented
transmitted content. The journal retains at most 512 messages, evicts old
terminal entries with the parent exchange, and fails closed if all entries
are in flight. The private project ownership, permissions, expiry purge and
single-writer rules apply on reopen.

The listener bounds each logical message and its decompressed size to 1 MiB,
with one in-flight read and write per direction. A slow consumer backs up its
direction without an unbounded application output queue. The owned burst test
observes origin TCP backpressure and bounded `STOP`; it does not measure a
process RSS ceiling. WebSocket idle expiration increments the service idle
counter once and records an incomplete admitted transfer. The shared
interception queue accepts 1–16 selected items in local mode, or up to the
configured 64-item service ceiling. Each item is at most 1 MiB and no more
than the configured service retained-byte limit per item. A selected message
over that limit or a saturated queue is dropped before application payload
reaches the origin. Unselected authorized messages still forward up to the
1 MiB protocol limit. `INTERCEPT ON` pauses
only messages included by an explicit project rule. `INTERCEPT VIEW ID REV`
shows transient original and staged logical bytes. `INTERCEPT EDIT ID REV
BODY VALUE_B64` or `REVERT` modifies only the selected message body. Text
edits must be valid UTF-8; binary edits may contain any bytes. A stale revision,
handshake/header/status edit, or oversized body is rejected. `FORWARD`,
`DROP`, `OFF`, pause timeout and `STOP` resolve queued items without silently
sending an undecided edit. Original and sent content stay separate in history.
The transient editor can expose owned application material and belongs only
on a private operator console.

HTTP/2 extended CONNECT WebSockets, opaque CONNECT payload inspection,
unsupported extensions, and exact wire-fragment replay are outside this
local mode. The installed authenticated remote-client Linux service remains
a separate acceptance gate. Reproduce the owned, fictional client and echo
tests with `ctest --test-dir build/core-debug -R '^proxy_product_ws$'
--output-on-failure`, and the native desktop path with
`ctest --test-dir build/ws-ui -R '^desktop_proxy_product_e2e$'
--output-on-failure` after configuring the Qt build. Platform and exact-head
CI results belong to the corresponding review receipt.
