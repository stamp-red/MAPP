# MAP-207 project ACL and writer acceptance · 2027-01-01

This record covers service project ownership, grants, revocation and one
writer per project. The private review bundle retains the commands, installed
package, harnesses and complete VM output. Every test used fictional projects,
local principals and an isolated owned guest. No external proxy service was
deployed.

## Exact installed artifact

The Debian 12 offline builder image was
`sha256:fa62d68502348dbff0ce06954a5ef48f198f008a2bf7f85228afbe4b6a405f09`.
It produced `mapp-proxy-service-0.3.0-Linux.deb` (amd64), SHA-256
`46245fe28aceea4eb447d4d9db50ccca38b27fbca5902e0bd5e80f3beb1bae04`.
The restricted Debian 12 QEMU guest installed the pinned MAP-206 package,
upgraded it while the unit was active, then tested the 0.3.0 executable and
systemd unit. The package was disabled and inactive after upgrade and was
started explicitly. The daemon held no TCP listener. The guest was shut down
after testing.

The installed replay command used the private `acceptance.py` SHA-256
`2f4cd132139c891d362fd85d0bbba691867c417f13b5af47c1f0ce9f178d3505`
and `guest_acl_acceptance.py` SHA-256
`58e0a69fde42a073bc195d391f4f6b10a84f0ea57daac1a910d6791367e65a7d`.
The complete private log `map207-exact-46245f-acceptance.log` has SHA-256
`9962a43b8a042a41021071a318fe87ee0e513a0c2d1403cf30baad19325fd422`.

## Observed acceptance

- Two separately enrolled local owners created private projects. Distinct
  reader, editor, operator and replay grants stayed bound to the named local
  UID and project. Cross-project status/history/subscription and ungranted
  commands failed. The read-only principal could not request queued raw data.
- Revoking the reader closed both an active subscription and an ordinary
  connected admin socket, signaling transient raw-view invalidation. Owner
  and remaining grants persisted across stop/start and the 0.2.0 to 0.3.0
  package upgrade.
- The installed service held ID-keyed OS leases for both open project writers;
  another process could not acquire either. Native tests also opened two
  detached readers while the writer was held and rejected a second SQLite
  writer. A second ACL registry process was denied until the first exited.
- An owned dormant duplicate ID caused startup to fail with
  `MAPP_SERVICE_ERROR E_ADMIN_STATE`. Removing only that injected copy
  restored startup and the existing ACL. The registry and project files were
  `0600`, the state directory `0700`, and fictional history/trust marker hashes
  remained unchanged.
- Native restart tests removed an owned, regular stale ACL temporary file
  under the registry lease, then completed a grant and revocation. An unsafe
  symlinked temporary file prevented startup.
- In a separate native loopback test, an authorized synthetic request paused
  in the actual listener. A project-scoped editor read a binary staged header
  slice of more than 60 KiB, with a TTL no greater than 30 seconds. The slice
  omitted the proxy credential. A different project, stale generation or
  revision, invalid offset and a decided item could not yield the bytes. A
  same-project generation change advanced the project event cursor.

The complete native debug suite passed 61/61 CTests on the current base,
including its compatibility library test and the service
tests, owned proxy listener and product HTTP/HTTPS tests. `node
.github/roadmap.mjs check` passed with 214 unique tasks and an acyclic graph;
`node --test .github/work.test.mjs` passed 11/11. Native tests do not substitute
for the installed package replay above.

## Limits of this result

`ReadQueuedRaw(original)` reports `E_RAW_UNAVAILABLE`: the current HTTP parser
does not retain original wire octets. The positive bounded read covers the
staged normalized header, not a request body. This is labeled in the control
contract and tested explicitly; no unavailable bytes are reconstructed. The
installed daemon still exposes no data listener or remote client enrollment.
Private service trust, retention and purge belong to MAP-208. Remote mTLS,
destination grants, installed forwarding and deployment remain later S1 gates.
