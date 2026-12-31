# Installed Linux service and local administration (MAP-205–206)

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

The journal reports `MAPP_SERVICE_READY schema=2 listener=stopped admin=ready`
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

Until MAP-207, MAP-209 and MAP-210 provide project grants, authenticated proxy
clients and destination policy, every project Start and Stop returns
`E_POLICY_UNAVAILABLE` without opening a data listener or changing a project.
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
markers prove package byte preservation only; MAP-207–208 define actual ACL
and trust stores.

Record exact VM image and package hashes, OS, package metadata, installed
binary dependencies, `systemctl cat/status`, account/group inventory, directory
and socket modes, listener inventory and journal. Use only owned fictional
traffic. The native Linux CTests `service_lifecycle` and `service_admin` verify
process/schema and protocol behavior without systemd; they do not replace the
clean installed Debian VM test. Windows and macOS continue building the
existing Qt-free core, with no service package for those platforms yet.
