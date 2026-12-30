# Local proxy CA trust and HTTPS inspection (MAP-180/181 development)

MAPP's per-installation interception CA is separate from the HTTPS origin CA,
the remote proxy server certificate, and client authentication. Its public PEM
certificate and SHA-256 fingerprint are the only CA values intended for a
client. Keep the CA's private store outside project directories and exports.
MAPP does not install a browser or operating-system trust root for you.
MAP-181's headless listener can inspect an explicitly authorized HTTP/1.1
CONNECT route when the client trusts this public CA and the operator provides
a separate, explicit PEM root for the origin. It verifies the origin's chain
and CONNECT hostname before accepting the tunnel, then presents a short-lived
certificate for that hostname to the client. A client that rejects the local
certificate is reported as a handshake failure; the listener cannot always
prove whether trust was the reason. MAP-179 CONNECT passthrough remains opaque
and does not use the interception CA. The current listener does not inspect
HTTP/2, WebSocket upgrades, or HTTP/3 traffic.

On Linux and macOS, the private directory and state file are owner-only. The
API requires an absolute store path without symlink components. Select a real
installation data directory; it deliberately rejects aliases such as macOS's
`/var` path through `/private/var`. Tests resolve their temporary parent to its
canonical path before creating a store, while retaining symlink rejection tests.

These steps assume a local operator has exported the **public certificate** to
`mapp-local-ca.crt` and received its SHA-256 fingerprint through a trusted
channel. Check that the file contains only a PEM `CERTIFICATE` block, compare
its fingerprint with the CA shown by MAPP's API, and keep a record of every
profile or store in which it is installed. Never install a certificate from
`fixtures/proxy-v1/`: those checked-in credentials are public test data.
Never copy or share the CA's private store as a trust certificate.

## Linux

For a dedicated Firefox profile, open Settings, find the Certificates section,
open View Certificates, choose **Authorities**, and import `mapp-local-ca.crt`
for website identification. Check the displayed certificate and fingerprint
before accepting it. To remove trust, return to **Authorities**, find the
matching fingerprint, and choose **Delete or Distrust**. Firefox's treatment
of roots installed in the operating system can depend on its third-party-root
setting, so check that setting if removing the profile entry does not remove
trust. See [Mozilla's CA setup guidance](https://support.mozilla.org/en-US/kb/setting-certificate-authorities-firefox)
and [third-party-root setting](https://support.mozilla.org/en-US/kb/automatically-trust-third-party-certificates).

On Ubuntu, an operator who deliberately wants broader **system** trust can
place the public PEM in `/usr/local/share/ca-certificates/mapp-local-ca.crt`
and run `sudo update-ca-certificates`. To remove it, delete only that named
file and run `sudo update-ca-certificates --fresh`. This affects applications
that use Ubuntu's system CA bundle; a confined or independently configured
browser may need separate trust setup. See [Ubuntu's trust-store instructions](https://ubuntu.com/server/docs/security-trust-store/).
MAPP does not run these commands or change the system store itself.

## Windows

For an application that uses locally installed Windows roots, open
`certmgr.msc` as the intended user and inspect **Current User → Trusted Root
Certification Authorities → Certificates**. Import `mapp-local-ca.crt` into
that Current User root store only after comparing its fingerprint. To remove
trust, find that exact certificate by fingerprint in the same store and delete
it. This store affects the signed-in user's other applications too; the
**Local Computer** root store has a wider scope. Microsoft Edge also checks
locally installed platform roots. See [Microsoft's certificate-store scopes](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/local-machine-and-current-user-certificate-stores)
and [Edge verification behavior](https://learn.microsoft.com/en-us/deployedge/microsoft-edge-security-cert-verification).

Firefox can instead import the public CA in a dedicated profile through
**Authorities**, as described above. Check its third-party-root setting when
using a Windows store entry so that removing one copy does not leave another
trust path active.

## macOS

Open **Keychain Access**, select the intended user's **login** keychain, and
import only `mapp-local-ca.crt`. Double-click the imported certificate and
compare its SHA-256 fingerprint with MAPP's public fingerprint. Expand
**Trust** and, only if you intend to trust this CA for web traffic, set the
**Secure Sockets Layer (SSL)** policy to **Always Trust**. Leave unrelated
policies unchanged and confirm any macOS authentication prompt yourself.
The **System** keychain has broader scope and is not required for this
per-user setup. See Apple's [certificate import instructions](https://support.apple.com/guide/keychain-access/kyca2431/mac)
and [certificate trust settings](https://support.apple.com/guide/keychain-access/kyca11871/mac).

To remove trust, locate that exact certificate by fingerprint in the same
keychain, reset its custom trust policies to **Use System Defaults**, then
delete the certificate entry. Check for any other copies you deliberately
installed in another keychain or browser profile. Firefox can use a dedicated
profile as described above; inspect its third-party-root setting as well.
MAPP does not import, trust, or remove certificates from Keychain Access.

## Rotation and test trust

Rotation creates a new CA and fingerprint; it does not delete an old public
root from any browser or operating-system store. Remove every old fingerprint
explicitly, then inspect and install the new public certificate where needed.
Closing a project or stopping its listener does not revoke a previously
installed trust root. A client that rejects the local CA should keep rejecting
interception; do not disable certificate checks to make it connect.

Automated tests load only the public test CA into an isolated TLS client trust
store. They do not install synthetic roots in a developer's browser, Windows
certificate store, macOS keychain, or Linux system store. Fixture origin trust remains a
separate root from proxy interception trust.
