# Authorized HTTP/1.1 forwarding (MAP-178)

**Scope.** The headless `mapp_proxy` library now forwards HTTP/1.1 requests and
responses between an explicitly configured client and an owned, numeric
loopback origin. This is an opt-in extension of the
[listener lifecycle](proxy-listener.md), not the complete proxy or a
self-hosted service. [MAP-179 CONNECT passthrough](proxy-connect.md) adds an
opaque TLS tunnel through the same authorized listener. The listener binds only
to a canonical numeric loopback address. Its lifecycle-only mode closes
incoming data when `ListenerConfig.forwarding_access` is absent, and `status()`
exposes whether forwarding is enabled.

## Authorization and limits

The caller supplies `AccessConfig` for the same 32-character lowercase hex
project ID and nonzero generation as the listener. It provisions a 64-character
lowercase hex bearer secret to the explicitly authorized client. Each HTTP
request must carry exactly one matching `Proxy-Authorization: Bearer ...` field.
The gate accepts only an absolute `http://` target and exactly one `Host`
field; both authorities must agree on the same numeric address and port. The
destination must match one of the configured `127.0.0.1` or `::1` origin grants
exactly. The proxy dials that approved address and port directly, without DNS.
It checks the header and authorization before reading an upload body or
opening the origin socket. It removes the proxy credential before forwarding.
Missing or wrong credentials yield 407, denied destinations yield 403, and
malformed or mismatched authority yields 400. A remote bind remains disabled.

Forwarding uses buffered messages with a configured cap of 16 active client
connections, a 64 KiB header limit, a 1 MiB request-body limit and a 2 MiB
response-body limit. The configured timeout bounds each whole asynchronous
read or write stage; even a continuously progressing slow transfer can time
out. Incremental streaming and progress-aware idle timing remain future work.
Invalid requests fail before an origin dial, and invalid origin responses are
not reported as successful exchanges. A single origin connection serves each
authorized request; the client connection can carry successive keep-alive
requests. Graceful and emergency stop close owned client and origin sockets.

## What the integrated HTTP test checks

`proxy_e2e_http` starts a host executable linked to the actual `mapp_proxy`
library, the purpose-built local HTTP origin and an explicit test client. The
test uses only fictional data and a public synthetic test credential. It
compares the client's returned status, fields and body with the origin's
received request line, ordered repeated fields, trailers and body. Its
assertions cover GET, HEAD, fixed-length and chunked POST, binary upload,
interim `100 Continue`, repeated fields, keep-alive and connection closure.
The proxy rewrites the absolute target to origin form, removes proxy and
connection-specific fields, preserves permitted repeated values, and rejects
ambiguous framing and unsafe hop-by-hop nominations before dialing. It also
checks a chunked response trailer and a close-delimited origin response with
a usable client-side message boundary. Raw persistent-client regressions check
empty chunked requests and responses, HEAD and 304 header-only responses, and
that origin read-ahead cannot become a later request's response.

The negative tests assert that a missing or wrong token, a denied origin,
invalid authority or ambiguous request framing leaves the owned origin's
accepted-connection count unchanged. A malformed origin response returns a
bounded 502 rather than being treated as a successful exchange. Lifecycle
assertions check active connection count, stop with a held client, released
ports, restart and a successful forwarded request after restart. The origin's
test transcript proves what the origin received; it is **not** MAPP live
history. On Linux, the targeted `proxy_e2e_http` CTest passed for this change.
Reproduce from a configured build with
`ctest --preset core-debug -R '^proxy_e2e_http$' --output-on-failure`, or run
the full `cmake --workflow --preset check-core` gate. PR #266's native Windows
x64 MSVC core job also passed all 28 CTests, including `proxy_e2e_http`.

## Remaining product gates

| Capability | Current status |
| --- | --- |
| Linux HTTP/1.1 library forwarding to an owned loopback origin | Verified by the real client-to-MAPP-to-origin local test. |
| Windows HTTP/1.1 forwarding | Verified by PR #266 native Windows x64 MSVC core CI, including the real product-library forwarding test. |
| macOS HTTP/1.1 forwarding | Pending; PingPlus owns platform verification. |
| HTTPS CONNECT passthrough | MAP-179's real client-to-MAPP-to-origin test verifies the opaque tunnel on Linux and native Windows CI; see [CONNECT evidence](proxy-connect.md). |
| HTTPS inspection, trust installation and origin TLS verification by MAPP | Pending MAP-180–181; CONNECT passthrough does not inspect TLS. |
| Paired live request/response history and saved project capture | Pending MAP-182 and later tasks; the fixture transcript is an origin-side test oracle only. |
| HTTP/2, WebSocket, interception and replay | Pending their respective proxy tasks. |
| Authenticated remote ingress and installed self-hosted Linux service | Pending the separate service gate; this loopback bearer gate does not authorize remote deployment. |

The local HTTP forwarding test establishes a real transport milestone. It does
not establish the commissioned end-to-end HTTP/HTTPS and visible-history
demonstration yet.
