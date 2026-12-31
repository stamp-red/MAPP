# Bounded HTTP/1.1 streaming (MAP-183)

The explicitly authorized local proxy forwards HTTP and inspected HTTPS
request and response payloads incrementally. It admits the project history row
before contacting an origin, writes the authorized request header, then reads
one body block and waits for its upstream write before reading another. The
response uses the same read/write sequence in reverse. The inspected HTTPS leg
keeps client trust and verified origin TLS from MAP-180/181.

| Limit | Current local behavior |
| --- | --- |
| Parsed header | 64 KiB in either direction |
| Transfer block | 16 KiB in either direction; one block per direction per session |
| Parser read-ahead | At most 64 KiB header plus one 16 KiB block per direction |
| Payload | 128 MiB per request or response, independent of capture |
| Forwarding sessions | At most 16 simultaneously for this bounded local mode |
| Idle wait | Configured listener timeout, default 5 seconds; refreshed on each active I/O |
| Retained payload | Zero bytes under the current project capture policy |

The proxy forwards binary and content-encoded bytes without decoding them.
The projected history admits common `Content-Encoding` values (`gzip`, `br`,
`deflate`, `zstd`, `identity`) as metadata. It does not retain payload bytes or
proxy credentials. Original and transmitted requests, and received and
delivered responses, keep separate monotonically updated byte counts. An
in-flight row can show partial counts. A completed transfer has
`omitted_by_policy` body availability; a broken or cancelled transfer has
`incomplete_transfer` and an incomplete outcome. Capture omission never limits
the bytes sent to the endpoint. Frozen revisions reopen with these distinctions.

A declared request payload above 128 MiB is rejected with 413 before an origin
dial. An oversized declared origin payload is rejected with 502 before a
client response header. If a timeout, disconnect, parser error, or limit occurs
after a response header is committed, the connection closes and history marks
the transfer incomplete; it cannot replace a partially sent 200 with a 502.
The same rule applies to a partial request already sent to an origin. HEAD,
1xx, 204 and 304 send headers without a payload, including when HEAD or 304
advertises the length of a larger representation. Chunked payloads are decoded
and reframed one block at a time; declared trailers are checked before the
terminal frame. Close-delimited origin responses remain close-delimited to the
client. Unknown-length payloads exceeding the cap close as incomplete.

The owned fixture tests hold an upload after its first block, a large download
after its first block, and an SSE stream after its first event. The integrated
client must receive the first block or event before the fixture releases the
rest, over both HTTP and explicitly trusted inspected HTTPS. The tests also
check exact >2 MiB binary bodies, chunked trailers, gzip metadata, stalled
consumer backpressure with a 64 MiB offered response and a warmed Linux proxy
RSS-growth ceiling of 16 MiB, client cancellation, idle timeout, HEAD/304 framing,
body accounting, bounded project DB growth, and frozen offline reopen.
Run `ctest --test-dir build/core-debug --output-on-failure -R
'proxy_e2e_http|proxy_product_e2e|live_history'` after the documented
`core-debug` build.

This is the local HTTP/1.1 milestone. HTTP/2, WebSocket, interception, desktop
controls, and installed authenticated remote service ingress are separate
roadmap tasks. Platform acceptance is recorded independently in the PR and
review evidence; PingPlus owns macOS-specific verification.
