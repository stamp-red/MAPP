# Installed Linux service (MAP-205)

The `mapp-proxy-service` Debian package installs `/usr/sbin/mapp_proxyd` and
`/usr/lib/systemd/system/mapp-proxyd.service`. It creates a dedicated
unprivileged `mapp` account. Package installation does not enable or start the
unit. Run `systemctl start mapp-proxyd` explicitly in an **isolated, authorized
test environment**. The service starts with no data listener and currently has
no administrative socket or remote-client enrollment. MAP-206–210 will add
those guarded controls. This package alone does not constitute an operable
remote proxy or deployment authorization.

The unit uses `StateDirectory=mapp` (mode `0700`) and
`RuntimeDirectory=mapp` (mode `0750`) under the dedicated account. Its log
reports `MAPP_SERVICE_READY schema=2 listener=stopped` after validating the
directories, exclusive service lock and schema. `systemctl stop mapp-proxyd`
sends SIGTERM; the process calls the proxy listener's bounded stop and reports
`MAPP_SERVICE_STOP`. A forced drain or invalid state exits nonzero with a typed
`MAPP_SERVICE_ERROR` code. Logs omit project contents and machine-local paths.
The current unit provides process liveness through systemd; project and admin
readiness are later MAP-212 work.
Deterministic state errors do not trigger an endless restart loop; abnormal
process termination is bounded by the unit's start limit.

An operator may run the installed binary manually with `--lifecycle-probe`
in an owned test environment. It opens one ephemeral `127.0.0.1` listener
with no forwarding access and reports its port. This exercises listener drain
and port release under SIGTERM: a client that closes during stop drains, while
a client that holds the connection is force-closed after the 1.5-second bound
with `E_DRAIN_FORCED`. It cannot proxy data and the systemd unit never uses
this flag. Authenticated service `Start` is MAP-206 and remote ingress is
MAP-209–210.

The package stops a running unit before upgrade or removal and refuses the
package transition if the bounded stop fails. It never automatically restarts
the unit after an upgrade. A schema write failure before the atomic rename
leaves the old schema intact. `E_SCHEMA_DURABILITY_UNKNOWN` means the rename
succeeded but the directory sync failed; an operator must inspect state before
retrying or rolling back.

For a package acceptance rehearsal, record the exact VM image digest, OS,
package SHA-256, `dpkg-deb --info`, `dpkg-deb --contents`, `ldd` of the installed
binary, `systemctl cat/status`, `id mapp`, `stat` of service directories,
`ss`/process socket inventory, and the service journal. Install, start, stop,
restart and remove the package. Do not delete `/var/lib/mapp` or the service
account on removal or purge. A separate, reviewed operator action is required
to purge service-owned data.

The named `0.1.0~candidate1` test package writes state schema v1 and accepts
v2. The `0.1.0` package migrates v1 to v2 with an fsynced temporary file and
atomic rename. Rehearse candidate install, service start and stop, package
upgrade, and rollback to the candidate, with synthetic project/history/ACL/
trust markers under the service-owned state directory. Compare their hashes
before and after. Block `.schema.version.next` to inject migration failure;
verify the v1 file and markers remain unchanged, then roll back and start the
candidate. Repeat with a low-capacity state filesystem to force a write failure.
An unsupported schema must fail before mutation. These opaque markers test
package preservation only; MAP-207–208 define the actual ACL and trust stores.

The native headless CTest `service_lifecycle` runs without systemd on Linux.
It verifies stopped-by-default startup, exclusive locking, bounded signals,
schema migration and fail-closed errors. It does not replace the installed VM
rehearsal. Windows and macOS continue building the existing Qt-free core;
there is no service package for those platforms at this stage.
