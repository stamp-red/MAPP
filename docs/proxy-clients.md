# Connect a browser or command-line client (MAP-188)

The local Proxy page now has **Connect clients** alongside Intercept, HTTP
history, WebSocket history and Settings. Start the listener using the
[local proxy setup](proxy-product-demo.md#native-proxy-workspace-map-187).
The page displays the accepted session's actual loopback address, HTTP and
optional HTTPS origin, private token-file path and public inspection-CA path.
Editing Settings while the listener runs does not change this session.

This workflow supports the existing explicitly configured loopback origins.
It does not grant arbitrary Internet destinations or enable a remote service.

## Open a dedicated Firefox profile

1. Start the listener, then open **Connect clients**. Check the displayed origin
   and proxy address. Choose the absolute Firefox executable path if the
   suggested installed path is different. MAPP does not install a browser.
2. Choose **Open browser**. MAPP creates a new private temporary profile and
   starts a separate Firefox instance with that explicit profile. Its `user.js`
   sets both HTTP and HTTPS proxy endpoints, permits proxying loopback origins,
   clears the bypass list, disables direct failover, DNS-over-HTTPS and HTTP/3,
   and disables automatic OS-root import and password saving. It contains no
   token. MAPP never changes the default browser, normal profile or system
   proxy configuration.
3. Firefox opens the configured HTTP origin. At its proxy authentication
   prompt enter username **mapp** and the 64-character contents of the private
   token file as password. Keep this value out of command arguments and logs;
   do not save it in the browser. The browser's in-memory authentication cache
   is scoped to this dedicated process.
4. For HTTPS inspection, compare the exported public CA fingerprint with the **CA SHA-256**
   value on Connect clients. It comes from the running proxy's CA API. For
   example, inspect the public file with `openssl x509 -in PUBLIC-CA.pem
   -noout -fingerprint -sha256` (one command); see the
   [trust guide](proxy-trust.md). In this Firefox profile open **Settings →
   Privacy & Security → Certificates → View Certificates → Authorities →
   Import**. Select only the displayed public inspection CA and explicitly
   allow it to identify websites. Navigate to the displayed HTTPS origin.
   Do not import the private CA directory or add certificate exceptions.
   MAPP separately verifies the origin with its configured origin CA.
5. Check **HTTP history** for the captured request. **Test HTTP connection**
   and **Test HTTPS connection** run an independent curl check; they do not
   assert that Firefox has the correct trust configuration. Each sends one
   `GET /`, with no redirects or retries, and has a ten-second timeout. Turn
   interception off or forward the pending request before this timeout.
   A non-success HTTP status, authentication failure, trust failure or
   unreachable endpoint is shown on the page. The response body is discarded.
6. Choose **Close browser and remove profile** when finished. This closes only
   the process launched by this page and removes its dedicated directory,
   including cookies, cache and profile-local CA trust. Stopping the listener,
   switching projects and normal desktop shutdown also perform this cleanup.
   If Firefox has not exited or deletion fails, MAPP retains the directory
   and shows its path. The listener stops even when cleanup fails; project
   switching stays blocked until the retained profile is removed.

A desktop crash can leave a temporary `mapp-browser-*` directory. Close the
corresponding dedicated Firefox instance before removing that exact directory.
Never delete the normal Firefox profile directory. Reopening **Open browser**
after cleanup creates a new profile and requires explicit trust setup again.
MAPP cannot remove a CA that an operator separately installed in another
browser profile or the system store.

Firefox's [explicit profile and new-instance options](https://source.firefox.dev/docs/browser/CommandLineParameters.html)
and [loopback proxy preference](https://learn.microsoft.com/en-gb/microsoft-cloud/dev/dev-proxy/how-to/intercept-localhost-requests)
are the basis of this setup. Browser preferences and policies can change;
managed installations may reject these settings. The acceptance below names
the actual tested browser rather than claiming every browser version works.

## External clients

For an external Firefox instance, create a separate profile yourself. In its
network settings choose a manual proxy, enter the displayed address and port
for HTTP and HTTPS, clear **No proxy for**, and set
`network.proxy.allow_hijacking_localhost` to `true` in `about:config` for these
loopback fixtures. Apply the profile-local trust procedure above. Restore the
previous proxy settings and remove the matching CA when finished.

Chrome and Edge accept an explicit proxy and a separate `--user-data-dir`;
loopback needs `--proxy-bypass-list="<-loopback>"`. Unlike Firefox's explicitly
isolated CA store, Chromium trust handling differs by OS and browser release.
On Windows or macOS an imported local root can affect other applications even
with a separate browser data directory. Safari uses system proxy settings and
Keychain trust on macOS and is not launched by this workflow. Read the
[platform trust and removal instructions](proxy-trust.md) before making any
external trust change. Chrome, Edge and Safari are external setup options,
not verified Open browser targets for this issue.

For curl, replace `PORT` and `HTTP_ORIGIN_PORT` with the displayed values:

```sh
curl -q --noproxy "" --proxy http://127.0.0.1:PORT \
  --proxy-basic --proxy-user mapp http://127.0.0.1:HTTP_ORIGIN_PORT/ok
```

curl prompts for the proxy password: enter the private token. `-q` is first to
ignore a personal `.curlrc`; the empty `--noproxy` prevents environment settings
from bypassing MAPP for localhost. For inspected HTTPS use:

```sh
curl -q --noproxy "" --proxy http://127.0.0.1:PORT \
  --proxy-basic --proxy-user mapp --cacert PUBLIC-INSPECTION-CA.pem \
  https://localhost:HTTPS_ORIGIN_PORT/ok
```

Never use `-k`/`--insecure`. `--cacert` supplies trust to this command only.
The desktop check passes its credential to curl over stdin, never through
process arguments or a temporary curl configuration file. It requires curl on
PATH and reports an unavailable executable. It displays no response bodies
or curl stderr.

The proxy advertises a standard Basic challenge so browsers can prompt. Basic
uses username `mapp` and the existing bearer token as password; it is an
alternative representation of the same credential, not a second account or
weaker destination grant. Existing Bearer clients keep working. Both HTTP and
CONNECT apply the same project, generation, duplicate-credential and pinned
origin checks before forwarding. Credentials are removed before origin I/O
and are absent from captured history. This local HTTP proxy transport is
loopback-only; Basic is not encrypted and is not remote-client authentication.

## Reproduce the acceptance

The regular native preset includes `proxy_access` (valid and invalid Basic,
existing Bearer, session and destination checks) and, when `MAPP_DESKTOP=ON`,
`desktop_proxy_product_e2e`. The latter uses the actual packaged sibling CLI
and curl against an owned origin, verifies history and stripped credentials,
checks frozen session settings, and exercises executable arguments, fresh
profile creation, removal, and cleanup during project switching with a
controlled browser-process stub. It does not silently install Firefox in CI.

For actual browser evidence, install Firefox and curl, build with desktop
tests, then run the opt-in fixture:

```sh
python3 -B tests/proxy-browser-e2e.py \
  "$PWD/build/core-debug/mapp" \
  "$PWD/build/core-debug/apps/desktop/test_desktop_proxy_product" \
  /Applications/Firefox.app/Contents/MacOS/firefox
```

Use the corresponding executable paths on Linux or Windows. This
standard-library Python harness asks the Qt test executable for the production
profile preferences, launches headless Firefox in disposable profiles, and
uses Marionette only in those test processes. It provisions the synthetic
proxy credential in Firefox's memory cache and imports the synthetic CA into
that test profile. The shipped workflow never enables remote browser control.
The test verifies real Firefox HTTP and HTTPS through MAPP, rejection before
CA import, curl HTTP and HTTPS, captured history without proxy credentials,
profile removal, and continued direct access with a separate normal-profile
fixture whose original preferences remain intact.

Verified locally with Firefox 161.0 on macOS arm64, Qt 6.12.0 and curl. Browser
installation, the interactive authentication/trust dialogs and real-browser
coverage on Windows/Linux remain manual; this does not replace MAP-196's
installed cross-platform acceptance gate. A local OpenSSL build produced
existing deployment-target warnings (SDK 27.2 objects linked for macOS 26.0);
this run is functional evidence on the host, not certification for older OSes.
