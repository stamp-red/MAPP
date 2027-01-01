# MAP-208 private service storage and retention · 2027-01-01

This record covers private service-owned project, trust, spool, diagnostic and
backup paths, as well as explicit retention and operator-confirmed expiry.
Tests used fictional principals and projects in owned native processes and a
network-restricted Debian 12 VM. No remote proxy ingress or deployment was
enabled. The private review bundle contains the exact package, patch, replay
scripts, hashes and complete VM log.

## Installed artifact and upgrade

An offline Debian 12 builder image with SHA-256
`fa62d68502348dbff0ce06954a5ef48f198f008a2bf7f85228afbe4b6a405f09`
produced `mapp-proxy-service-0.4.0-Linux.deb` (amd64), SHA-256
`47c7a7c2c1b54d0e5a3832c6f286c3e88e137fb3ab5ff44be4c8a7aea213c128`.
The VM replay installed the previously reviewed 0.3.0 package (SHA-256
`46245fe28aceea4eb447d4d9db50ccca38b27fbca5902e0bd5e80f3beb1bae04`),
created two fictional projects and independent grants, then upgraded the
active unit to 0.4.0. The package was inactive after upgrade and was started
explicitly. Project IDs, SQLite inodes, grants, revocation and a private trust
marker survived. The daemon owned no TCP listener. The prior installed binary
refused the new schema 3 state with `E_SCHEMA_UNSUPPORTED`.

The isolated replay used `acceptance.py` SHA-256
`6a99989197c24a83ece54df9bad6615978f515cc05d461e687dd5d893c858b1f`
and `guest_retention_acceptance.py` SHA-256
`67eab29be3da200a10b1f65067908cafdced640ac72eb62edb2ef5d9ee6f2cce`.
Its full log `map208-final-47c7a7-logs-acceptance.log` has SHA-256
`90ee1d6fd7672b0a745c177716747ec6f459fc7f2a3b1f511088e66947cf3fba`.
The guest was shut down and the restricted localhost SSH port released.

## Observed acceptance

- The installed service migrated each registered database into a private
  per-project directory, retained the one-writer and project ACL boundaries,
  and kept the inspection CA, client-auth and server-key directories distinct.
  Private directory and file modes were `0700` and `0600`. Unsafe symlinks,
  unknown runtime files and duplicate project databases denied startup.
- A project operator set bounded retention with an expected revision, created
  a private diagnostic and SQLite backup, previewed expired history and
  artifacts, and confirmed a scoped purge. A stale policy revision failed.
  A second project's history, a newer row and an unrelated user source stayed
  intact. Restart retained the new policy and approved backup.
- Fictional proxy and application credential markers were absent from the
  saved project, diagnostic, backup and service journal. Service export is not
  offered in this version; no service export was created. Existing workbench
  export remains governed by its separate capture and projection policy.
- Native recovery tests induced a real SQLite v9 upgrade interruption after
  main-file sync. The registered hot rollback journal was recovered by SQLite
  before admin readiness, then the project reached v11 without changing its
  inode. A duplicate dormant file blocked recovery before database mutation;
  a symlinked journal and unsupported WAL sidecar failed closed. ACL v1 partial
  moves, including a crash after creating an empty destination directory,
  resumed without losing grants.
- A 65th service spool was refused, 64 verified spools were cleaned at restart,
  and a sparse oversized transient spool was removed after a simulated crash.
  Unsafe spool types remained untouched and blocked readiness. Normal stop
  removed service-owned spools; an unsafe cleanup returned nonzero.
- The current-source schema-1 test candidate accepted schema 2 without
  rewriting it and rejected schema 3. Installed rollback evidence uses the
  frozen older package, since a newly built candidate contains current code.

The final Linux native debug run passed 62/62 CTests, including the owned
HTTP/HTTPS product fixture and the service recovery cases. The current-source
candidate's focused `service_rollback` test passed 1/1. `node
.github/roadmap.mjs check` and `node --test .github/work.test.mjs` are part of
the exact branch verification. Linux, Windows, sanitizer, macOS and roadmap CI
results are recorded on the exact PR head separately.

## Limits

The installed daemon still has only local Unix administration. It has no
enrolled remote client, non-loopback data listener, destination grant, remote
forwarding acceptance or deployment authorization. The saved database and
backup remain cleartext to the service account and a compromised host. Retention
is applied only after an authorized preview and confirmed purge; it is not an
automatic startup deletion or a claim of physical erasure. MAP-209 onward and
the separate MAP-214 decision remain open.
