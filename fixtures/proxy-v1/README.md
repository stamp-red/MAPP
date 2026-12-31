# Proxy v1 offline fixture

Run `python3 tests/proxy-fixture.py` from the repository root. The same test is
registered as `proxy_fixture` in the headless CTest preset. It uses Python 3.9+
standard library modules, IPv4 loopback, ephemeral ports, and checked-in
synthetic certificates. It makes no internet connection and needs no TLS tools
at test runtime.

`fixture.py` exposes `OriginFixture(project_id)`, `request_once(...)`,
`request_via_proxy_once(...)`, `origin_client_context()`,
`remote_proxy_client_context()`, `tls_roles()`, and `assert_ports_released(...)`.
Each project fixture starts one HTTP and one HTTPS origin on `127.0.0.1` and
owns its own thread-safe `Transcript`. The transcript
keeps the exact request line, ordered field names and repeated values, decoded
body bytes, HTTP chunk framing bytes, and trailer fields received by that
origin. `write_json()` stores body bytes as Base64 and replaces ephemeral port
numbers with `<port>` in the portable evidence record. Tests compare the live
bytes before normalization. The parser exposes structured header fields; it
does not preserve insignificant raw header whitespace.

| Endpoint | Synthetic response | Acceptance observation |
| --- | --- | --- |
| `/ok` | `200`, body `OK` | Origin-form line, `X-Case: one`, no proxy credential |
| `/upload` | `201`, body `UPLOADED` | Fixed and chunked binary uploads, ordered repeated headers, trailers |
| `/cookie` | `200`, two `Set-Cookie` fields | Cookie input and repeated response fields |
| `/repeat` | `200`, two `X-Repeat` fields | Ordered repeated request and response fields |
| `/binary` | `200`, body bytes `00 ff 4f 4b` | Exact binary request and response bodies |
| `/large-upload` | `201` after a binary upload over 2 MiB | Origin observes the first 16 KiB before the client sends the rest; only this endpoint raises the fixture's body limit to 3 MiB |
| `/large-binary` | `200`, deterministic binary body over 2 MiB | Exact bytes and content length survive HTTP and inspected HTTPS forwarding |
| `/large-binary?gate=first-chunk` | First 16 KiB, then gated remainder | Client receives the first bytes before the origin is released to send the rest |
| `/encoded-binary` | `200`, gzip encoded synthetic binary | Content encoding metadata and the encoded bytes survive forwarding |
| `/slow-stream` | `200`, 64 MiB offered in 16 KiB writes | A client that stops reading backpressures the origin; cancellation closes the transfer before completion |
| `/events` | `200`, two chunked SSE events | First event arrives before the test releases the second |
| `/response-head-huge-length`, `/response-304-huge-length` | No body, advertised length one byte over 128 MiB | Header-only responses are not rejected as oversized transfers |
| `/disconnect` | Advertises 12 bytes, sends `part` | Client sees `IncompleteRead` with exactly four partial bytes |

Both HTTP and HTTPS run the same endpoint checks. The HTTPS client trusts only
the dedicated synthetic origin CA and verifies the server's IP name. The origin
leaf chains to `origin-ca-test.crt`, including on Apple's Python 3.9 with LibreSSL.
A wrong-host TLS
handshake fails before the origin receives any HTTP request. Project A and B
have separate transcripts and listener ports. Teardown joins server threads,
checks that the original listener sockets closed, and starts new listeners on
all released ports. A local header probe verifies the client emits absolute-form
HTTP requests and an HTTPS `CONNECT` preface when a proxy port is explicitly
configured. That probe never forwards traffic. The separate
[`proxy_e2e_http` product-library test](../../docs/proxy-connect.md) now sends
CONNECT through MAPP to this fixture's HTTPS origin.

## Test-only TLS roles

`tls-roles.json` identifies four separate credential pairs: origin, proxy
server, mTLS client, and inspection CA. Every credential filename has a `-test`
stem, and every certificate subject says `MAPP TEST ONLY`. These private keys are public
test data. Never install them as real trust roots, load them in a production
listener, or use them to secure a deployed service. The certificates include
the `localhost` and `127.0.0.1` names where a server role needs them and have
validity through December 2126 to keep offline CI reproducible. The original
origin role completes a TLS handshake in the standalone fixture test and the
MAP-179 CONNECT integration test. `remote_proxy_client_context()`
loads the separate proxy trust and mTLS client identity, but its handshake and
the inspection CA remain for later proxy and Linux service integration tests.

MAP-181 adds separate `origin-inspection-*-test.crt` and `.key` credentials for
the real product HTTPS inspection test. These are fixed, public **test-only**
files; the Python 3.9+ fixture needs no OpenSSL command at runtime.
`origin-inspection-ca-test.crt` is an origin-verification root, separate from
the per-installation MAPP interception CA. Its valid `localhost` leaf verifies;
its expired leaf fails the time check, and its wrong-host leaf fails the DNS SAN
check. The untrusted `localhost` leaf has a different issuer and fails chain
verification. `OriginFixture(..., tls_role=...)` selects one leaf, counts raw
TLS accepts, and records the SNI name supplied by the product proxy. The
fixture transcript records only HTTP requests that reached the owned origin;
it is never a MAPP live-history record.

The standalone fixture harness does not implement MAPP forwarding,
interception, a loopback authentication token, remote outer mTLS, HTTPS
inspection, history events, or storage admission. The separate `proxy_e2e_http`
test exercises MAPP's HTTP forwarding, loopback bearer gate, opaque CONNECT
passthrough, and verified HTTPS inspection through the product listener.
The [`proxy_product_e2e` product test](../../docs/proxy-product-demo.md)
launches the actual `mapp proxy` command and verifies paired HTTP/HTTPS live
history, negative authorization, cancellation, and offline project reopen
against the owned origin transcript. Editing, replay, HTTP/2, and WebSocket
workflow tests remain later tasks. Fixture-only responses are not evidence
that MAPP forwarded an exchange.

The MAP-183 product integration test uses the large and streaming endpoints
through the real proxy host. The fixture retains exact body bytes for assertions;
its memory use is separate from MAPP's bounded capture and transfer limits.
