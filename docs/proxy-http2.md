# HTTP/2 inspection in the controlled proxy workspace

MAP-189 adds HTTP/2 to the existing, explicitly authorized CONNECT inspection
path. Each TLS hop selects `h2` or `http/1.1` through ALPN. An H2 client stream
has its own authorization, scope decision, interception item, origin connection,
flow credit, cancellation, and paired exchange. A paused or reset stream does
not authorize or cancel its siblings. HTTP/1.1 clients can reach an H2 origin,
and H2 clients can reach either H2 or HTTP/1.1 origins. The origin's actual
verified ALPN decides the recorded origin protocol before application headers
are sent on that hop.

The local product test is `ctest -R '^proxy_product_h2$' --output-on-failure`
against a built `mapp` executable. Its separate, pinned nghttp2 peer and owned
HTTP/1.1 fixture exercise verified TLS and explicit CA trust, binary upload and
download digests, both protocol translations, concurrent streams, request and
response trailers, informational responses, per-stream editing and drop,
reset, GOAWAY, slow-consumer credit, listener stop, and malformed lengths.
The test uses fictional traffic on loopback. It does not verify an installed
service or remotely authorized clients; those have separate S1 gates.

History uses MXL3 **normalized message projections**, not raw HPACK, TLS, or
HTTP/2 frame octets. Typed method, target, scheme, destination, client stream
ID, origin stream ID, hop protocols, and normalization describe each exchange.
The original regular-header list does not invent an H2 `Host`; an H1 origin
projection includes the synthesized `Host` field with its value redacted.
Terminal trailer fields are forwarded, but H2 message projections do not
persist their names and values as separate revisions. Use the owned endpoint
transcript and client peer for trailer verification. Body `omitted_by_policy`
with a complete outcome means network transfer completed while body bytes
were not retained; an `incomplete_transfer` body or incomplete outcome
indicates a different result.

The client H2 `:authority` is validated against the authenticated CONNECT
authority and project route before an origin request. Its value is deliberately
not retained in the original or transmitted message projection, just as a
regular `Host` value is redacted. `destination` identifies the approved pinned
numeric endpoint, not the client's logical authority. A saved history row
therefore cannot reconstruct the exact `:authority` field from the H2 wire.

The H2 path requires TLS ALPN and the existing loopback client credential,
verified origin certificate, destination pin, project scope, and explicit
interception trust. It does not add plaintext `h2c`, HTTP/3, server push,
extended CONNECT or WebSocket over H2. Remote proxy ingress and installed
service deployment are separate milestones. The current test does not claim
that upstream proxy routing with H2 or every browser profile is verified.
