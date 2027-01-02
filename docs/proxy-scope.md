# Project-bound proxy scope (MAP-184)

The local proxy can load a private scope file for one project and listener
generation. The access gate still authenticates the client and fixes the only
origins the listener may dial. Scope can narrow that set. It cannot add an
origin, change a numeric destination, bypass TLS verification, or enable a
remote bind.

`mapp proxy serve ... --scope-file FILE` accepts up to 64 rules in a private,
regular, single-link file of at most 64 KiB. Each nonblank, noncomment line has
ten whitespace-separated fields:

```
id kind phase action host port path_prefix method status media
```

`kind` is `route`, `capture`, or `intercept`; `phase` is `request` or
`response`; `action` is `include` or `exclude`. A `*` selector means any
observable value. Host, port, path prefix, and method select requests; status
and media type select responses. Route rules only select requests. A path
prefix matches a complete path segment and its descendants, without a query.
The rule parser rejects ambiguous selector paths, duplicate IDs, invalid selectors, and
rules that try to use a response-only field in a request phase. It never
accepts a route rule that waits for a response.

The defaults are route and capture included, interception excluded. A matching
exclusion wins over a matching inclusion. When a phase has inclusion rules,
an unmatched input is excluded. A response rule remains pending at request
time; it cannot retroactively change an already authorized route. An opaque
CONNECT exposes its outer authority and `CONNECT` method but cannot reveal its
inner path or HTTP method,
status, or media type. Scope treats unavailable fields conservatively. The
inspected CONNECT checks conclusive outer authority rules before dialing and
checks inner request rules after TLS decryption, before forwarding application
bytes. The status counter `opaque_passthrough` identifies established opaque
tunnels whose application payload is unavailable to history.

`SCOPE phase method host port path status media` previews the effective
route, capture, and interception decisions. Its JSON response contains each
decision, the matching rule ID or default source, unavailable-field bits, and
whether response or inspected inner rules remain pending. It does not echo the submitted host,
path, query, or headers. Route is not applicable for a response preview. The
`STATUS` command exposes scope enablement and counts of route, request-capture,
and response-capture exclusions. A display `FILTER` only changes the visible
history view and never alters those decisions.

Direct HTTP and conclusive outer CONNECT route exclusions return 403 before an
origin dial. An inspected inner request can be excluded only after the
verified origin TLS socket exists; its application bytes are never forwarded.
Request-capture exclusion
still forwards the request but creates no history row; the status counter
keeps the omission visible. Response-capture exclusion still delivers the
origin response and keeps the admitted paired row, status, body byte counts,
outcome, and an explicit `response_capture_excluded` marker. Its received and
delivered response header lists are empty. The project journal saves that
marker in its versioned live payload and can reopen older rows. The HTTP
body policy still retains zero bytes. WebSocket logical-message retention is
a separate explicit opt-in described in the [WebSocket contract](proxy-websocket.md).

An included interception decision can now enter the [bounded local queue](proxy-interception.md)
when the listener's interception switch is on. The local HTTP/2 and
[WebSocket relay](proxy-websocket.md) apply those rules to their parsed
messages. Installed authenticated remote service ingress is a separate
roadmap gate.
