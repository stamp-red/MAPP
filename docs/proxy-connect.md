# Opaque CONNECT passthrough (MAP-179)

**Scope.** The headless `mapp_proxy` library accepts HTTP/1.1 `CONNECT` on an
explicitly enabled, numeric loopback listener. A configured host and port rule
authorizes the **outer** CONNECT authority and pins a numeric loopback origin.
After connecting, MAPP relays bytes in both directions. This extends the
[listener lifecycle](proxy-listener.md) and
[HTTP/1.1 forwarding](proxy-forwarding.md); it is not HTTPS interception.

## Authorization and transport

`ListenerConfig.forwarding_access` supplies an `AccessConfig` whose project ID
and nonzero generation match the listener. A mismatch prevents listener start;
the authorization gate also checks both values for each request. The caller
provisions its 64-character lowercase hex bearer secret to the explicitly
configured client. Each CONNECT request needs exactly one matching
`Proxy-Authorization: Bearer ...` field, one `Host` field, and an explicit
`host:port` CONNECT target. The target and `Host` must agree on host and port
(case-insensitively for the hostname). HTTP/1.1 framing must be unambiguous,
and CONNECT cannot carry a message body or `Expect` request.

An explicit `TlsPassthroughRule` matches that observable host and port. Its
destination is a separately approved, canonical numeric `127.0.0.1` or `::1`
address at the same port. MAPP dials that exact address without DNS, only after
the bearer, project, generation, authority, and destination checks pass. The
outer hostname does not authorize a different port or a different rule. A
non-loopback listener bind remains disabled; this gate does not provide remote
ingress.

The proxy sends `200 Connection Established` **only after** the pinned TCP
connection succeeds. A failed dial yields a bounded `502` response instead of
CONNECT success. Missing, duplicate, or invalid credentials yield `407`;
malformed or mismatched CONNECT authority and invalid framing yield `400`;
an unapproved host or port, or a wrong session, yields `403`. Unsupported
`Expect` and `Upgrade` headers yield `417` and `501`, respectively. Rejected
CONNECT requests do not open an origin socket.

The post-200 stream is opaque. The relay preserves bytes already read with the
CONNECT header, then copies at most 16 KiB per direction per operation with
backpressure and an idle timer. Client and origin can send concurrently;
peer EOF propagates a half-close, and the relay waits for reverse EOF or idle
timeout. Timeout, graceful stop after its bounded drain, and emergency stop
close both owned sockets.
`Listener::status()` reports `tls_passthrough_enabled` and `active_tunnels`,
alongside the listener's active connection count. It reports
`tunnel_payload_available = false`; this is a capability marker, not a saved
per-tunnel record.

## TLS and visibility boundary

The client performs its ordinary TLS handshake **inside** the tunnel and
verifies the origin certificate and hostname using its own trust settings. In
the synthetic test, the client explicitly trusts the fixture origin CA and
rejects a wrong hostname. MAPP does not terminate or intercept this TLS, verify
the origin certificate itself, inspect inner SNI or HTTP `Host`, or enforce an
inner-host rule. The CONNECT authority alone cannot prove the identity of an
encrypted inner request. No inspection CA or trust installation is involved in
passthrough.

MAPP can observe the outer CONNECT authority and aggregate active tunnel count.
Encrypted application requests, responses, and bodies are unavailable for
readable HTTP history in this passthrough mode. The local fixture's origin
transcript is a test oracle, not MAPP live history.

MAP-181 adds a separate, explicitly authorized inspection mode for HTTP/1.1
over CONNECT. It needs the client's deliberate trust in the public MAPP CA and
an explicit origin CA PEM. MAPP verifies the pinned origin's certificate chain
and CONNECT hostname before accepting the tunnel, then checks the decrypted
HTTP authority before forwarding. Client trust rejection cannot always be
distinguished from another client handshake failure. HTTP/2 and WebSocket
inspection are not yet supported. Paired live HTTP/HTTPS capture and saved
project history belong to MAP-182 and later work.

## Verification and remaining gates

`proxy_e2e_http` links a host executable to the actual `mapp_proxy` library and
connects an explicit test client through it to owned loopback fixtures. The
targeted real client-to-MAPP-to-origin test passed on Linux. It checks TLS over
CONNECT with ordinary client-side certificate verification, an exact binary
HTTPS upload at the origin, denied and unauthenticated CONNECT requests with
zero origin accepts, a failed pinned dial returning `502`, early opaque bytes,
active tunnel status, client-close cancellation, and forced stop closing both
legs. Its adversarial inner-host case demonstrates that the outer rule cannot
enforce inner SNI or `Host`.

From a configured build, run
`ctest --preset core-debug -R '^proxy_e2e_http$' --output-on-failure`.
PR #267's native Windows x64 MSVC core job passed all 28 CTests, including the
real `proxy_e2e_http` CONNECT cases. Local macOS arm64 AppleClang verification
also passes all 28 CTests. The refused-dial fixture releases its reserved port
immediately before CONNECT: a bound, non-listening socket can leave connections
waiting on macOS instead of rejecting them. The required macOS CI job remains
the check for the pinned Xcode toolchain. This milestone does not establish the
full user-facing HTTP/HTTPS plus paired live-history acceptance demonstration.
