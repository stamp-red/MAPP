# Authorized local proxy demonstration (MAP-182 acceptance)

The reproducible acceptance run uses the actual `mapp` executable, an owned
fictional HTTP/HTTPS application, a client explicitly configured to use MAPP,
and isolated test trust. From a configured headless build, run:

```sh
ctest --preset core-debug -R '^proxy_product_e2e$' --output-on-failure
```

The Python test starts the owned origin and `mapp proxy serve`, sends seven
HTTP/1.1 requests through the authenticated loopback listener, and checks the
origin's exact responses against MAPP's paired live history. HTTPS clients
trust only the exported public MAPP CA; MAPP separately verifies the pinned
origin's CA and `localhost` certificate. The test checks headers, binary body
transfer, omitted capture ranges, timing, connection IDs, filtering, STOP and
START, a frozen snapshot, and offline reopen. It also checks a partial origin
response, cancellation, project isolation, and that credentials and body
bytes are absent from history output and project storage. The origin fixture's
transcript is only a wire oracle; it is not substituted for MAPP history.

All product E2E cases use `product_directory()` to resolve the existing temporary
root before constructing project, token, or CA paths. Reuse that helper for new
cases: macOS temporary paths can traverse `/var` to `/private/var`, while the CA
store deliberately rejects symlinked ancestors. A POSIX regression supplies an
explicitly symlinked temporary parent, verifies real HTTPS forwarding through the
resolved fixture paths, and checks that an explicitly symlinked CA path still
fails. This also catches the macOS path mistake on Linux.

## Using the headless product command

Use only an origin and client you own or are explicitly authorized to test.
Create a private project directory and a file containing one random 64-character
lowercase hex bearer. Keep that bearer out of command arguments, logs, history,
and evidence exports. On Linux, the directory must be owned by you with mode
`0700` (or stricter), and the bearer file must have mode `0600`. On
Windows, the directory and bearer file must have a protected Current User-only
ACL; the acceptance test's `secure_project_directory` and `secure_token_file`
helpers show the protected Current User-only `Set-Acl` setup for its isolated
test account. MAPP
refuses unsafe project, lock, token, and public CA export paths.

Start the owned HTTP origin first and note its loopback port. For HTTPS,
provide its loopback port and an explicit **public** origin CA PEM. Use an
absolute, symlink-free path for `--ca-store`, and keep that private
installation CA store outside the project file or any review export:

```text
mapp proxy serve --project PROJECT.db --bearer-file PRIVATE-BEARER-FILE \
  --http-origin OWNED-HTTP-PORT \
  --https-origin OWNED-HTTPS-PORT --origin-ca ORIGIN-CA.pem \
  --ca-store PRIVATE-CA-DIR --public-ca MAPP-PUBLIC-CA.crt
```

The HTTPS flags are optional as one group. The command binds only
`127.0.0.1` and prints a JSON `ready` line with the effective port and
configuration summary. Configure the test client to use that address and
port as its explicit HTTP proxy and to send the bearer as
`Proxy-Authorization`. For inspected HTTPS, configure the client to trust only
`MAPP-PUBLIC-CA.crt` for this test and verify `localhost`; do not disable
certificate or hostname verification. The client must send CONNECT for the
configured `localhost:OWNED-HTTPS-PORT`. MAPP dials only the pinned numeric
loopback origin, using `ORIGIN-CA.pem` as its separate origin trust root.
The isolated Python acceptance client implements this setup without putting
the bearer on a command line.

While `mapp proxy serve` runs, enter `STATUS`, `HISTORY`, `FILTER text`, or
`CLEAR` on standard input. The JSON history shows a stable exchange ID,
source, scheme/protocol, destination, start time, duration, connection ID,
original and transmitted requests, origin and delivered responses, outcome,
sanitized ordered headers, and body availability with omitted ranges. `STOP`
drains or cancels connections; `START` opens a new listener generation in the
same project. Stop before `FREEZE`; it prints a revision number. After `QUIT`,
reopen without networking:

```text
mapp proxy reopen --project PROJECT.db --revision REVISION
```

Live capture retains at most 1,024 rows; older terminal rows are counted as
evicted. A project accepts at most 64 frozen live revisions. Body bytes are
omitted by default; URL query values and credential-bearing header values are
redacted. The project file still contains route and timing metadata, so keep
the project directory private. Installing or removing the public MAPP CA in
a browser or operating system is a deliberate manual action described in
[proxy-trust.md](proxy-trust.md). Rotation does not remove previously installed
trust automatically.

Transfer limits are separate from capture omission. The listener parses at
most 64 KiB of headers and forwards request and response payloads
incrementally in 16 KiB blocks, up to 128 MiB each. Slow consumers apply
backpressure; the HTTP capture policy retains no payload bytes. The product
command allows 16 concurrent connections with a 5-second idle timeout that
refreshes on active I/O. See the [streaming contract](proxy-streaming.md) for
cancellation and incomplete-transfer behavior.

This section records the local HTTP/1.1 product demonstration. Later
[HTTP/2](proxy-http2.md) and [WebSocket](proxy-websocket.md) work has separate
acceptance and platform evidence. Replay and the installed authenticated
self-hosted Linux service remain unfinished. macOS compatibility is owned by
PingPlus and remains a separate release gate.

## Native Proxy workspace (MAP-187)

Open a writable private project in `mapp_desktop`, then use **Proxy → Open
Proxy workspace** (`Ctrl+Alt+P`). The Proxy tab has Intercept, HTTP history,
WebSocket history, and Settings views. In Settings, provide an absolute private
bearer-file path and the owned HTTP origin's loopback port. Optional HTTPS
inspection requires all four explicit fields: owned HTTPS origin port, trusted
origin CA PEM, private MAPP CA store, and a public CA export path. Optional
scope and upstream files remain governed by the CLI's existing validation.
Settings stay in this window and no listener starts automatically.

Select **Start listener** with the keyboard or pointer. The desktop launches
only its packaged sibling `mapp` executable. It saves the comparison workspace,
releases its project writer, checks the expected project ID, and opens the same
project read-only while the proxy holds the sole writer. The status line shows
the actual loopback port, active connections, and queued count. Configure an
authorized client explicitly for that port and the private bearer; trust and
scope rules are unchanged. **Stop listener**, project switch, and window close
wait for the child to release the writer. An unexpected exit shows **Failed**,
clears the queue and transient editors, and attempts to restore the writer.

The Intercept view can arm scoped interception, inspect a selected paused
request or response, edit a validated header, status, normalized raw header,
or prepared bounded body, then forward, drop, revert, or jump to its paired
history. Parsed source and staged bytes are separate and expire from the UI
within the pause lifetime, at most 30 seconds. A raw source view may contain
application credentials: use only the private operator desktop. Saved history
continues to redact credentials and omit body bytes by policy.

HTTP history shows recent paired exchanges with destination, protocol, status,
timing, outcome, and separate original/transmitted and received/delivered
views. Its live desktop projection is bounded to 16 recent rows and limited
field lengths; it labels omitted display fields without changing the retained
project history. Capture redaction can make an edited header value appear
identical on both sides. Check delivered bytes at the owned origin when testing
an edit. The WebSocket tab now has a separate bounded logical-message view,
with default payload omission and explicit opt-in retention described in the
[WebSocket contract](proxy-websocket.md).

`desktop_proxy_product_e2e` drives the actual Qt controls, sibling CLI,
listener, authorized synthetic client, and owned origin. It verifies edit,
forward, drop, paired live history, display limits, expiry, Stop, project
switch, and child failure. Run it with Qt 6.5+ and the desktop CMake option;
`desktop_proxy_installed_e2e` additionally exercises a fresh Desktop install
when `MAPP_DESKTOP_SMOKE=ON`: it runs the installed `mapp_desktop --smoke`, then
runs the linked Qt Workspace test from that install's `bin` directory against
the installed sibling `mapp`. The keyboard-driven forwarding flow runs through
the linked Workspace test, not the installed desktop process. Core-only CI
does not run these Qt tests; platform acceptance requires the separate
desktop-enabled Linux and Windows checks. Offscreen Qt testing proves control
behavior and rendered widgets, while a native display session remains a
separate visual check.

### Browser and command-line setup (MAP-188)

Use **Proxy → Connect clients** for a dedicated Firefox profile, visible session
configuration, curl connectivity checks and profile cleanup. See the
[client setup and acceptance guide](proxy-clients.md) for authentication,
profile-local CA trust, external browsers and reproducible real-browser tests.
