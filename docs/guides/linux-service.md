# Installed Linux service and project control (MAP-205–208)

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

The journal reports `MAPP_SERVICE_READY schema=3 listener=stopped admin=ready`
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
bounded drain and port release. A held client is force-closed after 1.5 seconds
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
to return `E_POLICY_UNAVAILABLE` after authorization because MAP-209 and
MAP-210 have not supplied remote client identity and destination policy. An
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
`CreateDiagnostic` writes only the project ID and retention policy revision;
it does not copy headers, bodies, credentials or machine-local paths.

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
