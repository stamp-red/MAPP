# Local upstream routing and credentials

`mapp proxy serve` accepts a private `--upstream-file FILE`. This file selects
an outbound path for a destination that the project's bearer-bound access gate
has **already authorized**. It cannot grant an arbitrary destination. The
listener and upstream proxy endpoints in this milestone are numeric loopback
addresses; this remains a controlled local product workflow, not an installed
remote service.

Each non-comment line has one of these forms:

```text
http-host LOGICAL_HOST PORT 127.0.0.1
route PIN_ADDRESS PIN_PORT LOGICAL_HOST|* direct * * * IDENTITY_REF|*
route PIN_ADDRESS PIN_PORT LOGICAL_HOST|* http-connect|socks5 PROXY_ADDRESS PROXY_PORT CREDENTIAL_REF|* IDENTITY_REF|*
timeout CONNECT_MS HANDSHAKE_MS
```

`http-host` explicitly permits one HTTP `Host` and absolute-target authority
and pins it to an already authorized `--http-origin` address and port. It cannot
open a new destination through the route file. MAPP performs no DNS lookup for
that name. The current CLI grants only a `127.0.0.1` HTTP origin; a library
caller may grant `::1` separately. `route` matches the approved numeric pin and,
optionally, its logical hostname. A route not selected for an approved pin
cannot open a connection. Without a matching route, an approved destination
uses direct mode. Proxy hops are also numeric loopback pins. HTTP CONNECT and
SOCKS5 negotiate a tunnel to the **approved numeric destination**; they never
delegate DNS resolution to the upstream proxy. Matching the listener or origin
socket as a proxy hop is rejected as a loop. The optional timeouts are each
100–30,000 ms. They cover TCP connect and the complete proxy handshake,
respectively; the existing listener idle limit governs application transfer.
HTTP CONNECT supports Basic proxy authentication; SOCKS5 supports no-auth or
username/password. HTTP Negotiate/NTLM and SOCKS5 GSSAPI are unsupported.

The route file contains opaque credential references, never usernames,
passwords or private keys. It must be a single-link, current-user private
regular file with no symlink. The CLI rejects invalid or shared files. Import
credentials from similarly private source files:

```text
mapp proxy credential put-upstream --project PROJECT --ref ID --source-file FILE
mapp proxy credential put-identity --project PROJECT --ref ID --certificate-file CERT --key-file KEY
mapp proxy credential erase-upstream --project PROJECT --ref ID
mapp proxy credential erase-identity --project PROJECT --ref ID
```

An upstream source file contains `username` on its first line and `password`
on its second. Remove the source file after import. On Linux, stored values
use the current user's kernel keyring and may require reprovisioning after a
reboot. On Windows, the current user's DPAPI protects the stored values in
HKCU. A missing or unavailable store fails the routed request closed. The
macOS credential adapter is pending its platform owner. The future installed
Linux service needs distinct service-account provisioning and recovery.
The route file is read when `mapp proxy serve` starts. `STOP` then `START`
within that process retains the parsed routes; changing route permissions
requires a fresh process. Credential erasure takes effect for new connections
while the listener is running.

An `IDENTITY_REF` selects a client certificate and key for an inspected HTTPS
origin connection. MAPP installs them on that connection only; origin CA and
hostname verification remain mandatory. The interception CA is a separate
trust domain. `STATUS` reports whether an upstream file is configured and a
nonsecret last error, including `authentication_failed`, `timeout`, and
`loop_detected`. Route references and secret contents are excluded from status,
history, project storage and exported evidence. Erasing a credential prevents
new connections from using it; this local control does not claim to terminate
already established tunnels.

The integrated acceptance tests use an explicitly authorized synthetic client,
owned HTTP/HTTPS origins, and owned loopback HTTP CONNECT/SOCKS5 fixtures. They
assert origin transcripts alongside paired product history and verify both
successful routing and fail-closed denial. HTTP/2 and WebSocket upstream
workflows, native desktop controls, remote clients, and the installed
authenticated self-hosted Linux service remain separate roadmap tasks.
