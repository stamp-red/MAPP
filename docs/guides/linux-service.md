# Installed Linux service and project control (MAP-205–209 and MAP-211)

The `mapp-proxy-service` Debian package installs `/usr/sbin/mapp_proxyd`
and `/usr/lib/systemd/system/mapp-proxyd.service`. It creates a dedicated
unprivileged `mapp` account and an empty `mapp-admin` system group. Installation
does not enroll an operator, enable or start the unit. Start it explicitly in
an **isolated, authorized test environment**. Normal startup opens only the
local Unix administration socket. It opens no data listener, enrolls no remote
client and does not authorize deployment.

The unit retains `User=mapp` and primary `Group=mapp`, with
`SupplementaryGroups=mapp-admin`. This keeps existing private
`StateDirectory=mapp` ownership and POSIX ACLs unchanged on upgrade. The
unit creates `RuntimeDirectory=mapp` mode `0750`; after systemd prepares it,
the unprivileged daemon changes only that runtime directory to
`mapp:mapp-admin`. The daemon requires that exact runtime group and leaves
`/var/lib/mapp` private at `mapp:mapp` mode `0700`.
`/run/mapp/admin.sock` is an AF_UNIX `SOCK_SEQPACKET` socket
owned by the same identities with mode `0660`. Package installation enrolls no
admin users; the first admin-capable install rejects a pre-existing group with
members or a numeric GID alias. An explicitly approved operator must be added directly to the
local `mapp-admin` entry in `/etc/group` and acquire the new group credentials
before connecting. The daemon derives the connecting UID with `SO_PEERCRED`
before receiving any project command, checks per-packet sender credentials,
and rechecks current named local group membership before parsing or delivering
status. A numeric GID alias, nested group or remote NSS group grants no access. Root
is not an implicit admin. A proxy token or client certificate cannot authorize
this separate socket. Remote administration is disabled.

The journal reports `MAPP_SERVICE_READY schema=4 listener=stopped admin=ready`
after validating the directories, exclusive service lock, schema and socket.
`systemctl stop mapp-proxyd` sends SIGTERM; the process stops admin access and
calls the proxy listener's bounded stop. It reports `MAPP_SERVICE_STOP` on a
clean stop. A forced drain or invalid state exits nonzero with a typed
`MAPP_SERVICE_ERROR` code. Logs omit project contents and machine-local paths.
Systemd provides process liveness; separate health/readiness remains MAP-212.
Deterministic state errors do not restart endlessly, while abnormal termination
is bounded by the unit's start limit. No project listener restarts after a
crash or package upgrade.

An operator may invoke `--lifecycle-probe` manually with owned test directories.
It opens one ephemeral `127.0.0.1` listener with no forwarding access to test
bounded drain and port release. A held client is force-closed after at most 1.5 seconds
with `E_DRAIN_FORCED`. The systemd unit never uses this flag. The separate
`--lifecycle-only` mode is for the nonroot native process/schema test and opens
neither admin nor data sockets. Both modes are test-only and cannot proxy data.

## Local control contract v1

Each request is one AF_UNIX `SOCK_SEQPACKET` packet of at most 4096 bytes with
six newline-terminated ASCII fields in order: `MAPP/1`, a 32-character
lowercase hexadecimal command ID, `Status`/`Start`/`Stop`/`SubscribeStatus`, a
32-character lowercase hexadecimal project ID, canonical decimal session
generation, and an argument. Service-wide `Status` uses the all-zero project ID,
generation zero and `-` argument; `SubscribeStatus` uses the same scope and an
`<epoch>:<cursor>` argument, where the epoch is the 32-character lowercase
hexadecimal value from `Status` and the cursor is canonical decimal. Project
`Start` and `Stop` use a nonzero ID, positive
generation and `-` argument. Unknown fields, NUL/CR, noncanonical encodings,
oversized packets and unauthorized senders fail closed.

Versioned result and event packets contain only projected service state,
bounded counters, monotonic cursors and a fresh daemon epoch. They never contain captured headers,
bodies, credentials or project data. An authorized service-wide status
result has eleven newline-terminated fields: version, `RESULT` or `EVENT`,
command ID, typed code, current cursor, oldest retained cursor, listener state,
denied Start count, denied Stop count, active admin-client count and epoch. A
new epoch is required after each restart; an old epoch cannot alias a new
numeric cursor. The service-wide status
subscription is a bounded one-event long poll: request the next event with the
last cursor, then repeat. An evicted cursor returns `E_CURSOR_GAP` with the
oldest available cursor; an epoch from a prior daemon start also returns
`E_CURSOR_GAP`. A future cursor and an idle timeout have distinct
typed results. The bounded in-memory event ring can discard old projections
without hiding a gap.

Project `Start` and `Stop` first check the current operator grant. They continue
to return `E_POLICY_UNAVAILABLE` after authorization because MAP-210 has not
supplied an installed remote destination policy. An
unknown project or revoked operator returns `E_ACCESS_DENIED` before any old
receipt is considered. Neither outcome opens a data listener.
The bounded in-memory command receipt key is the peer UID, project ID, session
generation and command ID. An identical canonical packet returns its prior
receipt; changed content with that key returns `E_COMMAND_CONFLICT`. Saturation
rejects new commands rather than evicting active command IDs. Receipts reset
on process restart; no listener is restored. Group membership alone never
grants project access. No desktop control UI or remote admin is claimed here.

## Package lifecycle and verification

The package stops a running unit before upgrade or removal, refuses a transition
if bounded stop fails, and never automatically restarts the unit afterward. A
schema write failure before the atomic rename leaves the old schema intact.
`E_SCHEMA_DURABILITY_UNKNOWN` means rename succeeded but directory sync failed;
an operator must inspect state before retry or rollback. Package removal keeps
`/var/lib/mapp`, the `mapp` account and the admin group. Purging service-owned
data requires a separate reviewed operator action.

The named `0.1.0~candidate1` MAP-205 test package writes state schema v1 and
accepts v2. MAP-205 `0.1.0` migrates v1 to v2 using an fsynced temporary file
and atomic rename. MAP-206 `0.2.0` keeps schema v2. Rehearse an installed
`0.1.0` → `0.2.0` upgrade, including unchanged synthetic project/history/ACL/
trust marker hashes, no auto-start, the new admin group and socket permissions,
authorized service-wide status, outsider denial, fail-closed project commands,
subscription gaps, bounded stop, crash restart and active removal. These opaque
markers prove package byte preservation only; MAP-207 defines actual project
grants and MAP-208 adds private service paths and retention.

## Project control contract v2

The installed `0.3.0` service adds `MAPP/2` on the same restricted Unix
socket. It retains the six-field request envelope and the existing `MAPP/1`
service status contract. `CreateProject` uses the all-zero project ID,
generation `0` and argument `-`. The service creates a private `0600` SQLite
project file, generates its ID, and persists its owner as the connecting local
UID and username. No client-supplied file path, project ID or owner name is
accepted for creation. The result's value field gives the new project ID.

All other v2 commands require a canonical nonzero project ID. `Grant` and
`Revoke` require its current owner. `Grant` takes `<decimal UID>:reader`,
`editor`, `operator` or `replay`; each role is independent and the subject
must currently be a directly listed local `mapp-admin` member. `Revoke` takes
the decimal UID and removes every project role. Both owner and grantee are
bound to their local username as well as UID; changed local identity or group
membership denies access. A successful revoke closes that principal's active
admin sockets so a connected controller clears any transient raw view.
`ProjectStatus` takes `-` and requires `reader`;
it reports the current project listener state. `ReadHistory` takes the last stable
live row ID, starting with `0`, and returns one projected row ID, generation
and outcome or `END`. An evicted row range returns `E_HISTORY_GAP` with a
resumption ID. Project subscription takes `<epoch>:<project cursor>` and
requires `reader` at opening and before each event delivery. A revoked
subscriber is disconnected. Old or future cursors have typed gap/future
results. These project events expose only a change indicator, never content.

`ReadQueuedRaw` takes a positive session generation and
`<item ID>:<item revision>:<original|staged>:<offset>:<length>`. The service
checks the current `editor` grant before and after the worker-serialized queue
read. A successful result has eight newline-terminated ASCII fields
(`MAPP/2`, `RAW`, command ID, `OK`, project ID, revision, display TTL in
milliseconds, byte length), immediately followed by exactly that many binary
bytes. A slice is at most 65536 bytes, and its display TTL is at most 30
seconds or the shorter remaining pause. The controller must clear the view at
expiry, on decision, disconnect or revocation. The listener currently retains
only a normalized staged HTTP header at the pause point. It reports
`E_RAW_UNAVAILABLE` for original wire octets, which the parser did not retain;
body bytes are not represented as if they were available. The installed daemon
has no data listener yet, so no installed paused item exists and an authorized
raw request returns `E_NOT_PAUSED`. The raw slice response is never copied into
a receipt, project event, diagnostic or export. Ordinary capture policy still
controls which separately observed request and response fields enter history.

The private `project-acl.v1` registry binds each generated ID to one file
identity and records owner/grants durably. The daemon inventories every
managed `.mapp` file on startup, rejecting a missing, replaced, symlinked or
duplicated dormant project. A registry-wide OS lease prevents two service
processes from replacing each other's ACL snapshots. It holds the existing
SQLite writer and a separate ID-keyed OS lease for each open project; two
detached readers can coexist.
An owned, regular stale registry temporary file is removed and directory-synced
under the registry lease at restart; an unsafe one fails closed. Registry write
durability uncertainty fails closed for further mutations.
Project creation and access are local administration only. MAP-209/210 still gate
client enrollment and proxy ingress. This version is not a remotely deployed
proxy service.

## Private service paths and retention (0.4.0)

The `0.4.0` service uses schema 3 and keeps the registry filename
`project-acl.v1` so the same exclusive registry lease protects upgrades.
Its registry header advances from `MAPP-ACL/1` to `MAPP-ACL/2`. Under the
service lock, startup checks every legacy registered SQLite ID and inode,
resumes an interrupted move into `/var/lib/mapp/projects/<id>/project.mapp`,
then publishes ACL v2 and schema 3 durably before the admin socket accepts
connections. A registered, private SQLite rollback journal is checked against
the ACL and recovered by SQLite before readiness; unknown or unsafe sidecars,
duplicate, missing or symlinked files and unknown project directories fail
closed. A newly created project
uses a service-generated ID and the same private layout. An old 0.3.0 daemon
rejects migrated schema 3; rollback requires a reviewed pre-upgrade state.
A failed or uncertain migration requires operator inspection. No data listener
starts automatically.

`/var/lib/mapp`, `projects`, each project directory, `trust` and its separate
`inspection-ca`, `client-auth`, and `listener-server` role directories require
service ownership and mode `0700`. Service SQLite, registry, trust files,
diagnostics and backups require regular owner-owned `0600` files. Per-project
runtime directories live under `/run/mapp/projects/<id>/` at `0700`; owned
`spool-<id>` files are removed on normal stop and startup after a crash.
Creation stops at 64 spools per project. Restart removes verified owned spools
even if a crash left one larger than the live capture limit; unsafe spool
types and names block readiness without deleting user sources.
Unexpected runtime files are left untouched and block readiness. Project
commands accept only registered IDs, never arbitrary user paths. Importing a
user-owned file into service mode remains unavailable until an explicit
copy/transfer review exists. The role directories reserve separate key and
trust boundaries; remote client enrollment and listener TLS are MAP-209.

The service-owned SQLite database and its private backups contain approved
history in local cleartext. Host ownership and modes restrict ordinary users;
they do not encrypt against the service account or a compromised host. The
capture projection removes proxy authentication values and redacts application
authorization and cookies by default. This service version has no command to
retain those values or export a backup. Any later exception requires separate
field-level private authorization and an independently reviewed export.
`CreateDiagnostic` writes the project ID, retention policy revision and the
numeric resource snapshot described below. Headers, bodies, credentials and
machine-local paths are excluded.

The project operator grant is required for the following `MAPP/2` commands;
each uses generation `0`. `ReadRetention` takes `-` and returns
`revision:history:spool:diagnostic:backup` in hours. Defaults are
`1:720:24:168:720` (30 days, 24 hours, 7 days, 30 days). `SetRetention`
takes those five canonical numbers, requires the current revision and advances
it atomically. Allowed hour ranges are 1–2160 for history and backups, 1–72
for spools and 1–720 for diagnostics. `CreateDiagnostic` and `CreateBackup`
take `-` and return only an opaque service-owned filename. Backups are bounded
to 256 MiB and never sent over the admin socket.

`PreviewExpiry` takes `-` and returns a command-ID token followed by counts
for terminal live journal rows, whole frozen live revisions, total frozen
rows, collateral frozen rows, older rows held inside mixed-age frozen revisions,
previously expired journal rows, expired private artifacts and their bytes.
An in-flight row is never eligible. A frozen
revision is selected only when all of its rows have expired, so a newer row
is never removed as collateral and immutable snapshots remain intact.
`PurgeExpired` takes the preview token,
rechecks the current operator grant, policy revision, selected row set and
private artifact identities, and requires the project listener to be stopped.
It deletes only the selected live rows/revisions and service-owned expired
diagnostic, backup and runtime-spool files. Imported histories, other projects,
user sources and already approved exports are outside this purge. A partial
storage failure returns `E_PURGE_PARTIAL`; the operator must obtain a fresh
preview before retry. Policy and expired-row count survive restart. Expiry is
evaluated on preview; this release does not silently purge data at startup.
SQLite `secure_delete` overwrites deleted row content in the active file, but
this is no claim of physical erasure on flash media or of removal from earlier
backups and exports. Keep private backups within their separate retention window.

Record exact VM image and package hashes, OS, package metadata, installed
binary dependencies, `systemctl cat/status`, account/group inventory, directory
and socket modes, listener inventory and journal. Use only owned fictional
traffic. The native Linux CTests `service_lifecycle`, `service_admin`,
`service_project`, `service_project_acl`, `service_recovery` and
`service_queued_raw` verify
process/schema, ACL and protocol behavior without systemd; they do not replace the
clean installed Debian VM test. Windows and macOS continue building the
existing Qt-free core, with no service package for those platforms yet.

## Project-bound client certificates (MAP-209 controlled gate)

Version `0.5.0` advances service state to schema 4. Under the existing service
lock it creates the private `trust/client-auth/clients.v1` registry before
publishing that schema. A schema-4 reader requires a valid registry; an older
schema-3 binary refuses the upgraded state. The registry stores public
certificate identifiers, their unique project binding, enrollment receipts
and durable revocation tombstones. It stores no client private key, bearer
token, caller path or captured message. The inbound CA at
`trust/client-auth/inbound-ca.pem`, the server leaf and key at
`trust/listener-server/`, and the inspection CA remain separate private roles.
Admission compares their public-key identities, including the inspection
CA's public certificate inside its private `ca-state.bin` certificate-and-key
file. Reissued certificates with a reused signing key and malformed extra
state bytes are refused; the inspection private key is never accepted as an
inbound trust file or copied into client enrollment.

An authenticated local operator with the current project `operate` grant may
send these `MAPP/2` commands on the existing restricted Unix socket, with
generation zero and a canonical project ID:

| Command | Argument | Result |
| --- | --- | --- |
| `BeginClientEnroll` | `1:<32-hex transaction>:<public PEM byte count>:<SHA-256>` | Starts a bounded volatile public-cert transaction. |
| `ChunkClientEnroll` | `<transaction>:<contiguous offset>:<canonical base64 bytes>` | Adds a public-cert chunk; an exact duplicate is idempotent. |
| `CommitClientEnroll` | `<transaction>` | Durably binds one verified client certificate to this project and returns its 64-hex identity. |
| `RevokeClient` | `<64-hex identity>` | Durably tombstones that identity, then waits for matching ingress and listener sessions to close before success. |
| `ClientIngressStatus` | `-` | Returns only bounded, redacted connection and denial counts to a current project reader. |

Each packet remains at most 4096 ASCII bytes. A public chain is at most
32768 bytes, a decoded chunk at most 2048 bytes, and pending transactions
are bounded by count, total bytes, project/UID and an idle deadline. Private
key blocks, malformed tails, noncanonical encodings, conflicting replays and
cross-project use fail closed. `CommitClientEnroll` has a durable operation
receipt for a lost acknowledgement across restart; `RevokeClient` retries
the same durable command ID and repeats both close barriers. A revoked or
ungranted operator cannot retrieve a prior receipt. A close-barrier failure
returns `E_CLOSE_PENDING` while the durable deny remains in force.

The Linux ingress requires a valid server certificate for `localhost` and
`127.0.0.1`, TLS 1.2 or newer, explicit client certificate verification and
the current project enrollment. The client leaf requires CA:false,
digitalSignature and clientAuth; the inbound CA must be CA:true with
keyCertSign. Issuer, serial and public-key identity must be unique; renewal
uses a new key. Current trust, certificate validity and tombstone state are
rechecked at request/stream admission and before origin writes. Active
revocation, expiry or inbound trust removal closes matching connections.
The internal proxy listener admits only an in-process, one-use, server-derived
principal and still applies its bearer, scope and origin rules. Pending
handshakes and admitted bridges share one per-project connection cap; the
listener separately counts admitted backend sessions under that cap. Only
HTTP/1.1 is advertised on the outer TLS ingress. HTTP/1.1 forwarding,
CONNECT, WebSocket and inspected HTTP/2 inside CONNECT have controlled
owned-target coverage; direct outer HTTP/2 is unsupported.

Normal systemd startup still opens no TCP data listener, and normal project
`Start` remains denied until MAP-210 supplies the installed destination
policy. `--owned-mtls-probe` is an explicit loopback-only, private-state
executable test mode: it pins one operator-selected owned origin at
`127.0.0.1`, reads a private token file, and never accepts the real installed
state/runtime directories. It is not a remotely accessible service mode.
The native service host exercises live local admin revocation against active
HTTP, CONNECT, WebSocket and nested HTTP/2 traffic. The package executable
probe establishes the binary's mTLS forwarding and persisted history on
owned fictional traffic. Installed upgrade/rollback and remote service
acceptance require their separate replay and later roadmap gates.

## Resource limits and measurements

MAP-211 reserves equal, non-borrowable partitions. The first active listener
or transient spool for a project reserves one partition. A second listener
for that ID or a new project beyond capacity fails before bind. A failed
start returns its reservation. The last listener and last spool must both
release their references before another project can use the partition.
Dormant registered projects consume no slots. The registry still holds up
to 64 IDs.

| Setting in order | Default | Allowed range | Service ceiling at defaults |
| --- | ---: | ---: | --- |
| Active projects | 2 | 1–64 | 2 |
| Client connections per project | 128 | 1–128 | 256 |
| Active HTTP/2 streams per project | 1,024 | 1–1,024 | 2,048 |
| Queued items per project | 64 | 1–64 | 128 |
| Header bytes per block | 65,536 | 1–65,536 | 64 KiB per block |
| Retained bytes per direction | 1,048,576 | 1–1,048,576 | 1 MiB per direction per message |
| Temporary spool bytes per project | 268,435,456 | 1–268,435,456 | 512 MiB |
| Idle milliseconds | 60,000 | 1–60,000 | 60 s per connection |
| Queue wait milliseconds | 120,000 | 100–120,000 | 120 s per item |
| Graceful drain milliseconds | 10,000 | 1–10,000 | 10 s grace |

The service total for each count and the spool byte budget is the partition
size times the number of slots. Two slots allow two active projects without
allocating capacity for the entire registry. Per-message bounds and deadlines
apply equally to every project. Existing tighter limits still apply, including
16 connections for local forwarding, 32 streams per HTTP/2 client and the
30-second raw display lifetime. An HTTP/2 exchange occupies one stream slot
even when both legs use HTTP/2. For HTTP/1 to HTTP/2 translation, admission
precedes application writes on the negotiated stream. The installed daemon
keeps remote Start disabled pending client identity and destination policy.

To reduce the limits, set a systemd service environment override and restart
during a planned stop. The following example gives two projects four
connections each, eight streams each and two queue entries each.

```ini
[Service]
Environment=MAPP_RESOURCE_LIMITS=2,4,8,2,65536,1048576,8388608,30000,60000,5000
```

All ten fields are required in table order as canonical positive decimals
without spaces. Invalid settings produce `E_RESOURCE_LIMITS` before state
migration. Remove the override to restore defaults. The unit allows 15 seconds
for the default drain plus teardown. A shutdown cancels outstanding queue
entries, closes remaining sockets at the deadline and cleans runtime files.

A temporary file contains one approved directional range. The service checks
its size, the 64-file cap and the sum of existing logical file sizes while
holding the spool lock. It writes the whole range or reports failure and
attempts cleanup. File metadata and filesystem block rounding are additional
disk costs. Capture still retains zero payload by default. A refusal to stage
a body leaves the queued request unresolved until an explicit decision,
cancellation or timeout. Capture failure after admission leaves incomplete
evidence and lets unmodified endpoint bytes continue.

### Reading counters

A project reader can send `ResourceStatus` using the existing `MAPP/2`
envelope, the project ID, generation 0 and argument `-`. The result value is
a comma-separated list of named decimal values. The first ten fields report
the configured ceilings. Current usage follows in `active_connections`,
`active_streams`, `pending` and `spooled` (logical bytes). The remaining
fields distinguish failed durable admissions, incomplete transfers, capture
errors after admission, resource refusals, storage failures, expiries and
forced drains. A single admin endpoint can sample each active project in
the shared budget. After stop, the attached listener retains counts for its
last generation until restart. Spool counters cover
the daemon lifetime. No other project's activity is included.

Operator-created diagnostics use `MAPP-DIAG/2` and include the same numeric
snapshot. This reader also accepts original `MAPP-DIAG/1` files. Earlier
readers cannot validate the new files, so retain a pre-upgrade state copy
for rollback. No diagnostic is created automatically.

### Reproducing the resource checks

Run the headless build and the following tests as a nonroot Linux user in
a local group with an explicit member entry.

```sh
cmake --preset core-debug
cmake --build --preset core-debug
ctest --test-dir build/core-debug -V -R 'service_|proxy_listener|proxy_ws_resources'
```

The Ubuntu 24.04 arm64 native fixture used two projects sharing one budget,
two connections per project, one HTTP/2 stream, one queue entry, 512-byte
headers, 16-byte retention, a 24-byte spool, 2 s idle, 1 s queue wait and
40 ms grace. Observed results included the following.

- A third connection closed. A second queued request and an expired item
  produced no origin connection. B received its complete response during A's
  saturation and again after A stopped. A refused HTTP/2 stream never reached
  the origin. A subsequent connection reused the released slot.
- The storage test filled both 24-byte reservations (48 logical bytes total),
  rejected an extra byte and recovered empty directories after cleanup.
  A separate synthetic capture sink failed after admission during a binary
  download larger than 2 MiB. Every endpoint byte matched and the capture
  ended incomplete. Failed initial admission produced zero origin connections.
- With a 64 MiB response offered to a stalled client, the origin remained
  backpressured. The warmed listener process showed 0 KiB RSS growth at the
  250 ms sample against a 16 MiB growth budget. Stopping with a pending item
  took 44 ms with a 40 ms grace period. The port was reusable, the queue was
  empty and the origin observed cancellation. This sample measures neither
  peak memory nor production capacity.
- A separate cross-VM check used two host clients through isolated Docker
  standard I/O to the fixture's loopback ports. With both A sockets held and
  an excess connection refused, B completed a request. After two idle
  expiries A served a fresh request. Only those two requests reached the
  fictional origin. No port was published. These are operator-controlled
  connections to the native service components. The separate controlled
  MAP-209 mTLS ingress is described above; installed remote destination
  policy and final package acceptance remain MAP-210 and MAP-213.

The owned `proxy_ws_resources` check uses the same small service budget with
an authorized echo client. It verifies full 20-byte WebSocket forwarding with
16-byte original and transmitted prefixes, fail-closed selected-message and
queue limits, timeout and transfer counters, and rejection of an oversized
origin 101 header before the client upgrade.
