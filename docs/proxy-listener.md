# Proxy listener lifecycle (MAP-177)

**Status — listener lifecycle implemented.** The headless C++ API covers the
MAP-177 listener milestone. [MAP-178 HTTP forwarding](proxy-forwarding.md)
adds an explicitly enabled path through this listener. The Linux service
package remains a separate task.

| Platform | Listener lifecycle evidence | Status |
| --- | --- | --- |
| Linux x64 | Local `check-core` and Clang `check-sanitizers` passed 26/26 CTests; PR #257 GCC core and Clang sanitizer checks passed. Tests include IPv4/IPv6 loopback, counts, ownership, limits, shutdown and restart. | Verified for this listener milestone. |
| Windows x64 | PR #257 native MSVC 19.52 build passed 26/26 CTests, including `proxy_listener`; the checked CI head was `b2e0ae4`. | Verified for this listener milestone. |
| macOS arm64 | Local AppleClang 21 build on macOS 27.3.1 passed 26/26 CTests. The listener test includes emergency cancellation during a held-client graceful drain and restart. | Verified locally for this listener milestone. |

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
wakes an ongoing graceful drain and requests closure without a grace period.
The held-client regression checks that an emergency command interrupts a
30-second grace period within two seconds, then checks a fresh generation can
drain normally. A restart uses the caller's project
generation and a newly bound listener.

Without `forwarding_access`, the listener still owns sockets and closes client
data without interpreting or forwarding it. With a valid project- and
generation-bound access gate, it forwards authorized HTTP/1.1 requests to
explicitly granted loopback origins; `status()` reports
`forwarding_enabled`. A non-loopback bind still returns
`remote_auth_unavailable`. The listener has no browser setup, live history,
interception, replay, certificate management, desktop control or installed
daemon yet. The [architecture contract](proxy-architecture.md) and later proxy tasks govern
those features. The [offline fixture](../fixtures/proxy-v1/README.md) supplies
local origin and client inputs for forwarding tests.
