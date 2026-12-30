# Authorized local proxy demonstration (MAP-182 development)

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

The listener's wire limits are separate from capture omission: it accepts at
most 64 KiB of headers, buffers up to 1 MiB per request body and 2 MiB per
response body, and rejects or aborts traffic beyond those transfer limits.
The product command allows 16 concurrent connections with a 5-second idle
timeout. It currently buffers complete HTTP messages; incremental long-stream
handling is later work.

This is a local HTTP/1.1 product demonstration. HTTP/2, WebSocket inspection,
interception/editing, replay, the desktop Proxy tab, and a self-hosted Linux
service are separate unfinished milestones. macOS compatibility is owned by
PingPlus and remains a separate release gate.
