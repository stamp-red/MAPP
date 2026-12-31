# MAP-205 installed-service acceptance · 2026-12-31

This record covers the Linux package and lifecycle milestone. It does not
certify authenticated administration, remote clients, project ACLs, remote
forwarding, or an authorized deployment. Those remain MAP-206–214.

## Artifact and environment

The VM-tested package inputs derive from implementation commit
`c431a36adc77725bad818a014b7ffbc775797823`. The branch was then rebased
onto MAP-109. Its service-specific CMake block, service source, package scripts,
unit, and installed guide stayed unchanged; rebuilt packages have byte-identical
extracted payloads and Debian control files. CPack archive bytes differ, so the
two SHA-256 sets are recorded below. Both builds ran offline inside a Debian 12
builder image
`sha256:fa62d68502348dbff0ce06954a5ef48f198f008a2bf7f85228afbe4b6a405f09`
with CMake 3.25.1, GCC 12.2.0, and the pinned OpenSSL source archive SHA-256
`809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03`.

| Package | Version | VM-tested archive SHA-256 | Rebased archive SHA-256 |
| --- | --- | --- | --- |
| `mapp-proxy-service-0.1.0~candidate1-Linux.deb` | `0.1.0~candidate1`, schema v1 writer | `5062193c04a6fc2923d55c095d0eb4cdd67a91186c7d7c3f02e9e751efb1d479` | `a8b9296bc9680752d36c3811af0f364ec0c88090143040ddd94309645902805a` |
| `mapp-proxy-service-0.1.0-Linux.deb` | `0.1.0`, schema v2 writer | `c60b040cc88fb8352d89fded0d73fb1feabbf9f21d255cba02d973dea3d2a553` | `482c0cfc854313f70233f9895d86d9861e69b8dd96ab143e4c83f8382bde1351` |

`dpkg-deb -x` and `dpkg-deb -e` followed by `diff -rq` found no payload or
control-file difference for either version. The extracted daemon SHA-256 was
`79b7f6049f9b41085810e594483234bef7b6f97c62e8bdc68ab81d0b8ecfe4d4`
for the candidate and
`5d27778e14478a1d8d320fdad1e4e1029b2b158a8d8ea572b2cefccccc16842d`
for the release in both builds. The review bundle includes the exact comparison
commands and both package generations.

The disposable QEMU/KVM guest was Debian 12 bookworm x86_64, kernel
`6.1.0-59-cloud-amd64`, systemd `252.39-1~deb12u2`. Its official genericcloud
base image SHA-512 was
`13fdbdd402156a8ba32e985c5fdf25288d6be4e0adb24a99ae3201335d0ccc960cdb484dcb9378ed7706cf56f3294bba74a4e81e2def278f3e7881abbd16d368`.
The VM had no CMake, GCC, G++, or Ninja and could reach the host only through a
localhost-forwarded SSH test port. It used fictional state markers and no
third-party traffic. The VM was shut down after testing.

## Replayed operations and observed results

The private command/result log `MAP205-vm-acceptance.log` has SHA-256
`f7720288ef409b0aa40ee7a14e3b15c60a787a14e1303b8103754287f0964dd8`.
The private replay harness has SHA-256
`5b45f95df28cac942f6d542e00ea9b0f9dabe310b29691db53f8cd9cd09ea6cf`.
Neither artifact contains the VM SSH private key.

1. `sudo dpkg -i candidate.deb`, `dpkg -s`, `dpkg -L`, `ldd`, `systemctl cat`,
   and `/usr/sbin/mapp_proxyd --version` confirmed the installed executable,
   unit, dependencies, control scripts, and schema v1 version. The unit was
   disabled and inactive after package installation. The dedicated `mapp`
   account was uid 104, gid 109, with no extra group members.
2. `sudo systemctl start/stop/restart mapp-proxyd`, `stat`, `journalctl`, and
   `ss` confirmed process liveness, `0700` state and `0750` runtime directories,
   a stopped data listener, clean signal shutdown, and no automatic listener on
   restart. After SIGKILL, systemd restarted a new daemon PID with schema v2,
   no listening data socket, and unchanged fictional marker hashes.
3. The installed executable's explicit `--lifecycle-probe` bound only an
   ephemeral `127.0.0.1` port and could not forward traffic. A local client
   that sent fictional bytes was rejected; the service stopped in 0.206 seconds.
   A held zero-byte client
   produced typed `E_DRAIN_FORCED` in 1.505 seconds. The client closed and the
   port was reusable. No remote client or owned origin was contacted.
4. An existing `.schema.version.next` obstruction made the release fail with
   `E_SCHEMA_MIGRATION` before changing v1 state. After clearing it, the
   release migrated v1 to v2. Downgrading to the named candidate still started
   against v2 because the candidate accepts v2 without mutation. On a small
   isolated state tmpfs, ENOSPC produced `E_SCHEMA_MIGRATION errno=28`; the v1
   schema and fictional state markers remained unchanged. Schema v9 failed
   with `E_SCHEMA_UNSUPPORTED` before mutation.
5. Removing the package while active stopped the unit through `prerm` before
   removing the binary. The account and state data remained after removal.
   A re-install with an unrelated member in the `mapp` group was rejected by
   `postinst` and left the unit inactive.

The Linux core CTest suite passed 40/40, including the actual service process
and the existing proxy product test. The service lifecycle case also passed
three consecutive runs after its held-client timing correction. These tests
do not stand in for the VM installation result.

The project ID, history, ACL, and trust markers above are **opaque fictional
files**. Their hashes prove package-file preservation, not semantic behavior of
future service ACL or trust stores. The daemon holds an exclusive service lock,
but it does not yet own a project SQLite writer; project-writer handoff remains
MAP-207/212 work. Service settings import is not implemented,
so no import path was exercised; the installed daemon cannot start a listener
from settings. Directory-sync failure after a successful schema rename reports
`E_SCHEMA_DURABILITY_UNKNOWN` and needs operator inspection. Authenticated
admin, client enrollment, scope, retention, resource saturation, and full
installed HTTP/HTTPS forwarding remain open S1 tasks.
