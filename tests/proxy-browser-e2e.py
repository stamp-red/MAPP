"""Opt-in real Firefox + curl acceptance; only disposable profiles and loopback.

Usage: python3 -B tests/proxy-browser-e2e.py MAPP QT_TEST FIREFOX
The Qt test binary emits the production profile preferences. Marionette is
used only by this harness, never by Open browser. No third-party Python modules.
"""
from contextlib import contextmanager
import importlib.util
import json
import hashlib
import base64
from http.client import HTTPConnection
import ssl
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import time

spec = importlib.util.spec_from_file_location("product", Path(__file__).with_name("proxy-product-e2e.py"))
product = importlib.util.module_from_spec(spec)
spec.loader.exec_module(product)
fixture = product.fixture


class Marionette:
    def __init__(self, port):
        deadline = time.monotonic() + 20
        while True:
            try:
                self.sock = socket.create_connection(("127.0.0.1", port), timeout=1)
                break
            except OSError:
                if time.monotonic() >= deadline:
                    raise
                time.sleep(0.1)
        self.sock.settimeout(20)
        self.sequence = 0
        self.read()
        self.command("WebDriver:NewSession", {"capabilities": {"alwaysMatch": {"acceptInsecureCerts": False}}})

    def read(self):
        length = b""
        while not length.endswith(b":"):
            byte = self.sock.recv(1)
            if not byte:
                raise RuntimeError("Firefox control disconnected")
            length += byte
        count = int(length[:-1])
        data = b""
        while len(data) < count:
            chunk = self.sock.recv(count - len(data))
            if not chunk:
                raise RuntimeError("Firefox control disconnected")
            data += chunk
        return json.loads(data)

    def command(self, name, args=None):
        self.sequence += 1
        data = json.dumps([0, self.sequence, name, args or {}]).encode()
        self.sock.sendall(str(len(data)).encode() + b":" + data)
        response = self.read()
        if response[2]:
            # Never log scripts/arguments: they can contain synthetic credentials.
            raise RuntimeError(name + ": " + response[2].get("error", "failed"))
        return response[3]

    def script(self, script, args=None):
        return self.command("WebDriver:ExecuteScript", {"script": script, "args": args or [],
                                                        "newSandbox": True, "sandbox": "default"})

    def chrome(self):
        self.command("Marionette:SetContext", {"value": "chrome"})

    def navigate(self, url):
        self.command("Marionette:SetContext", {"value": "content"})
        self.command("WebDriver:Navigate", {"url": url})
        return self.script("return document.body.textContent;")["value"]


@contextmanager
def browser(executable, profile):
    with socket.socket() as reservation:
        reservation.bind(("127.0.0.1", 0))
        port = reservation.getsockname()[1]
    with (profile / "user.js").open("a") as prefs:
        prefs.write(f'\nuser_pref("marionette.port", {port});\n')
    process = subprocess.Popen([executable, "--headless", "--new-instance", "--profile", str(profile),
                                "--marionette", "about:blank"],
                               env={**os.environ, "MOZ_REMOTE_ALLOW_SYSTEM_ACCESS": "1"},
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    driver = None
    try:
        driver = Marionette(port)
        yield driver
    finally:
        if driver:
            driver.sock.close()
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=5)


def main():
    product.MAPP, qt_test, firefox = map(str, map(Path, sys.argv[1:4]))
    assert shutil.which("curl"), "Install curl before this acceptance test"
    with product.product_directory() as root, fixture.OriginFixture("map188", "inspection_origin_valid") as origin:
        token = root / "token"
        token.write_text(product.TOKEN)
        product.secure_token_file(token)
        ca = root / "public-ca.pem"
        proxy = product.ProductProxy(root / "project.db", token, origin, root / "ca", ca,
                                     fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"])
        profile = root / "dedicated-profile"
        normal = root / "normal-profile"
        profile.mkdir(mode=0o700)
        normal.mkdir(mode=0o700)
        normal_prefs = 'user_pref("network.proxy.type", 0);\nuser_pref("mapp.test.normal", "unchanged");\n'
        (normal / "user.js").write_text(normal_prefs)
        production_prefs = subprocess.check_output([qt_test, "--firefox-prefs", str(proxy.port)])
        (profile / "user.js").write_bytes(production_prefs)
        http = f"http://127.0.0.1:{origin.port('http')}/repeat"
        https = f"https://localhost:{origin.port('https')}/cookie"
        try:
            fingerprint = proxy.command("STATUS", "status")["inspection_ca_sha256"]
            expected = hashlib.sha256(ssl.PEM_cert_to_DER_cert(ca.read_text())).hexdigest()
            assert fingerprint.lower().replace(":", "") == expected
            unauthorized = HTTPConnection("127.0.0.1", proxy.port, timeout=5)
            unauthorized.request("GET", http)
            response = unauthorized.getresponse()
            assert response.status == 407
            assert response.getheader("Proxy-Authenticate") == 'Basic realm="MAPP local proxy"'
            response.read()
            unauthorized.close()
            assert not origin.transcript.snapshot(), "unauthenticated client reached origin"
            # A real curl client, same stdin credential mechanism as the desktop.
            config = f'proxy-user = "mapp:{product.TOKEN}"\n'
            args = ["curl", "-q", "--config", "-", "--noproxy", "", "--proxy",
                    f"http://127.0.0.1:{proxy.port}", "--proxy-basic", "--max-time", "10", "--silent", "--show-error"]
            for url in (http, https):
                result = subprocess.run(args + ["--cacert", str(ca), url], input=config,
                                        text=True, capture_output=True, timeout=15)
                assert result.returncode == 0, "curl connection failed"
                assert result.stdout in ("REPEATED", "COOKIE"), "fixture response absent"
            before = len(origin.transcript.snapshot())
            with browser(firefox, profile) as driver:
                driver.chrome()
                # Test-only credential provisioning in Firefox's memory cache.
                # Production users enter these at Firefox's native proxy prompt.
                driver.script('''Cc["@mozilla.org/network/http-auth-manager;1"]
                    .getService(Ci.nsIHttpAuthManager).setAuthIdentity(
                    "http", "127.0.0.1", arguments[0], "basic", "MAPP local proxy", "", "", "mapp", arguments[1]);''',
                              [proxy.port, product.TOKEN])
                assert "REPEATED" in driver.navigate(http)
                tls_before = sum(r.transport == "https" for r in origin.transcript.snapshot())
                try:
                    driver.navigate(https)
                except RuntimeError as error:
                    assert "insecure certificate" in str(error), str(error)
                else:
                    raise AssertionError("untrusted browser must reject inspection CA")
                assert sum(r.transport == "https" for r in origin.transcript.snapshot()) == tls_before
                driver.chrome()
                pem = ca.read_text().replace("-----BEGIN CERTIFICATE-----", "").replace("-----END CERTIFICATE-----", "")
                driver.script('''Cc["@mozilla.org/security/x509certdb;1"].getService(Ci.nsIX509CertDB)
                    .addCertFromBase64(arguments[0], "C,,");''', ["".join(pem.split())])
                assert "COOKIE" in driver.navigate(https)
            assert len(origin.transcript.snapshot()) >= before + 2
            rows = proxy.command("HISTORY", "history")
            assert "/cookie" in json.dumps(rows), "browser TLS request absent from MAPP history"
            for request in origin.transcript.snapshot():
                assert not any(name.lower() == "proxy-authorization" for name, _ in request.headers)
            assert product.TOKEN not in "".join(proxy.output)
            encoded = base64.b64encode(("mapp:" + product.TOKEN).encode()).decode()
            assert encoded not in "".join(proxy.output)
            shutil.rmtree(profile)
            assert not profile.exists()
            assert (normal / "user.js").read_text() == normal_prefs
            # Normal settings still support a direct browser request after cleanup.
            with browser(firefox, normal) as driver:
                assert "REPEATED" in driver.navigate(http)
            assert (normal / "user.js").read_text().startswith(normal_prefs)
            print("PASS: Firefox HTTP/HTTPS, CA rejection/import, curl, redacted history, profile removal and normal direct browser")
        finally:
            proxy.close()


if __name__ == "__main__":
    main()
