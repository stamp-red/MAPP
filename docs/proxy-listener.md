# Proxy listener lifecycle (MAP-177)

**Status: in progress.** The roadmap item remains unchecked. This local branch
contains a headless C++ listener lifecycle, with platform acceptance still in
progress. It does not implement HTTP forwarding or the Linux service package.

| Platform | Listener lifecycle evidence | Status |
| --- | --- | --- |
| Linux x64 | Local `check-core` and Clang `check-sanitizers` passed 26/26 CTests; PR #257 GCC core and Clang sanitizer checks passed. Tests include IPv4/IPv6 loopback, counts, ownership, limits, shutdown and restart. | Verified for this listener milestone. |
| Windows x64 | PR #257 native MSVC 19.52 build passed 26/26 CTests, including `proxy_listener`; the checked CI head was `b2e0ae4`. | Verified for this listener milestone. |
| macOS arm64 | Pingplus owns platform work. No listener acceptance evidence is claimed here. | Not done. |

`mapp::proxy::Listener` accepts an explicit numeric IPv4 or IPv6 loopback
address in canonical spelling, requested port in its separate field,
32-character lowercase hexadecimal project ID,
session generation, connection limit and idle timeout. `start()` returns a typed error or the
effective bound address and port. `status()` reports the running, draining,
faulted or stopped state and active connection count. A faulted worker remains
visible with effective port zero until the controller stops the listener and
starts a new generation.
An unexpected accept error closes the listener and its sessions and reports a
faulted state rather than retrying indefinitely.
The connection limit caps admitted sessions and the requested TCP listen backlog;
the operating system may apply a lower effective backlog.
`stop()` waits for active clients within a bounded grace period, then closes the
remainder; `emergency_stop()`
requests closure without a grace period. A restart uses the caller's project
generation and a newly bound listener.

This milestone owns sockets and closes client data without interpreting or
forwarding it. A non-loopback bind returns `remote_auth_unavailable` until
client authentication and destination authorization are implemented and
tested. The listener has no browser setup, history, interception, replay,
certificate management, desktop control or installed daemon yet. The
[architecture contract](proxy-architecture.md) and later proxy tasks govern
those features. The [offline fixture](../fixtures/proxy-v1/README.md) supplies
local origin and client inputs for forwarding tests.
