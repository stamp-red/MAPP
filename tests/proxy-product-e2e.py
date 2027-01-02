"""Real mapp CLI -> product listener -> owned HTTP/HTTPS origin acceptance.

The fixture transcript is an origin oracle, not MAPP live history. This test
reads live and frozen paired history from the actual product command.
"""

from __future__ import annotations

from contextlib import contextmanager
from concurrent.futures import ThreadPoolExecutor

import base64
import gzip
import http.client
import json
import os
import queue
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
from typing import Optional
from urllib.parse import urlsplit


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "fixtures" / "proxy-v1"))
import fixture  # noqa: E402
import upstream  # noqa: E402


MAPP = ""
TOKEN = "0123456789abcdef" * 4  # Explicit synthetic test credential.
APP_SECRET = "fixture-application-secret-marker"
QUERY_SECRET = "fixture-query-secret-marker"
HTTP_BODY = b"fictional-http-body\x00fixture-private-payload"
HTTPS_BODY = b"fictional-https-body\xfffixture-private-payload"


def secure_windows_path(path: Path, directory: bool) -> None:
    # A hosted runner can create files owned by Administrators with explicit
    # SYSTEM grants. icacls /inheritance:r and /grant:r do not remove those
    # grants or set the owner, so replace the test ACL with exactly one user ACE.
    script = r"""
$ErrorActionPreference = 'Stop'
$user = [System.Security.Principal.WindowsIdentity]::GetCurrent().User
if ($env:MAPP_TEST_PRIVATE_DIRECTORY -eq '1') {
    $acl = [System.Security.AccessControl.DirectorySecurity]::new()
    $inheritance = [System.Security.AccessControl.InheritanceFlags]::ContainerInherit -bor [System.Security.AccessControl.InheritanceFlags]::ObjectInherit
} else {
    $acl = [System.Security.AccessControl.FileSecurity]::new()
    $inheritance = [System.Security.AccessControl.InheritanceFlags]::None
}
$acl.SetOwner($user)
$acl.SetAccessRuleProtection($true, $false)
$rule = [System.Security.AccessControl.FileSystemAccessRule]::new(
    $user, [System.Security.AccessControl.FileSystemRights]::FullControl,
    $inheritance, [System.Security.AccessControl.PropagationFlags]::None,
    [System.Security.AccessControl.AccessControlType]::Allow)
$acl.AddAccessRule($rule)
Set-Acl -LiteralPath $env:MAPP_TEST_PRIVATE_PATH -AclObject $acl
"""
    environment = os.environ.copy()
    environment["MAPP_TEST_PRIVATE_PATH"] = str(path)
    environment["MAPP_TEST_PRIVATE_DIRECTORY"] = "1" if directory else "0"
    subprocess.run(["pwsh", "-NoProfile", "-NonInteractive", "-Command", script],
                   env=environment, text=True, capture_output=True, check=True)


def secure_project_directory(path: Path) -> None:
    if sys.platform.startswith("linux"):
        path.chmod(0o700)
    elif sys.platform == "win32":
        secure_windows_path(path, directory=True)


def secure_token_file(path: Path) -> None:
    if os.name == "posix":
        path.chmod(0o600)
    elif sys.platform == "win32":
        secure_windows_path(path, directory=False)


@contextmanager
def product_directory(parent: Optional[Path] = None):
    # Resolve the fixture root once before deriving any product paths. macOS
    # temp roots can traverse /var -> /private/var; CA stores reject symlinks.
    with tempfile.TemporaryDirectory(prefix="mapp-product-e2e-", dir=parent) as directory:
        root = Path(directory).resolve(strict=True)
        secure_project_directory(root)
        yield root


class ProductProxy:
    def __init__(self, project: Path, bearer_file: Path, origin: fixture.OriginFixture,
                 ca_store: Optional[Path] = None, public_ca: Optional[Path] = None,
                 origin_ca: Optional[Path] = None, scope_file: Optional[Path] = None,
                 intercept_queue_limit: Optional[int] = None,
                 intercept_timeout_ms: Optional[int] = None,
                 upstream_file: Optional[Path] = None,
                 ws_retain_payload: bool = False):
        self.project = project
        self.public_ca = public_ca
        if (ca_store is None) != (public_ca is None) or (ca_store is None) != (origin_ca is None):
            raise ValueError("HTTPS inspection needs all three explicit trust paths")
        args = [MAPP, "proxy", "serve", "--project", str(project),
                "--bearer-file", str(bearer_file),
                "--http-origin", str(origin.port("http"))]
        if scope_file is not None:
            args += ["--scope-file", str(scope_file)]
        if upstream_file is not None:
            args += ["--upstream-file", str(upstream_file)]
        if intercept_queue_limit is not None:
            args += ["--intercept-queue-limit", str(intercept_queue_limit)]
        if intercept_timeout_ms is not None:
            args += ["--intercept-timeout-ms", str(intercept_timeout_ms)]
        if ws_retain_payload:
            args += ["--ws-retain-payload", "yes"]
        if ca_store is not None:
            args += ["--https-origin", str(origin.port("https")),
                     "--origin-ca", str(origin_ca), "--ca-store", str(ca_store),
                     "--public-ca", str(public_ca)]
        self.process = subprocess.Popen(
            args,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, bufsize=1)
        self.lines = queue.Queue()
        self.output: list[str] = []
        self.reader = threading.Thread(target=self._read_stdout, daemon=True)
        self.reader.start()
        try:
            ready = self.read()
            if ready.get("event") != "ready" or ready.get("state") != "running":
                raise AssertionError(f"product proxy did not start: {ready}")
            self.port = ready["port"]
            if not isinstance(self.port, int) or not 1 <= self.port <= 65535:
                raise AssertionError(f"invalid product listener port: {ready}")
            if ready.get("capture_enabled") is not True or \
                    (public_ca is not None and not public_ca.is_file()):
                raise AssertionError(f"capture or public CA unavailable: {ready}")
        except Exception:
            self.close()
            raise

    def _read_stdout(self):
        assert self.process.stdout is not None
        for line in self.process.stdout:
            self.lines.put(line.rstrip("\r\n"))
        self.lines.put(None)

    def read(self) -> dict:
        try:
            line = self.lines.get(timeout=fixture.SOCKET_TIMEOUT * 3)
        except queue.Empty as error:
            raise AssertionError("product proxy command timed out") from error
        if line is None:
            details = self.process.stderr.read() if self.process.stderr else ""
            raise AssertionError(f"product proxy exited: {self.process.poll()}, {details!r}")
        self.output.append(line)
        try:
            return json.loads(line)
        except json.JSONDecodeError as error:
            raise AssertionError(f"invalid product JSON line: {line!r}") from error

    def command(self, command: str, event: str) -> dict:
        assert self.process.stdin is not None
        self.process.stdin.write(command + "\n")
        self.process.stdin.flush()
        result = self.read()
        if result.get("event") != event:
            raise AssertionError(f"{command} returned {result!r}, expected {event}")
        return result

    def close(self):
        if self.process.poll() is None:
            try:
                self.command("QUIT", "bye")
                self.process.wait(timeout=fixture.SOCKET_TIMEOUT)
            except (AssertionError, BrokenPipeError, OSError, subprocess.TimeoutExpired):
                if self.process.poll() is None:
                    self.process.kill()
                self.process.wait(timeout=fixture.SOCKET_TIMEOUT)
        if self.process.stdin is not None:
            try:
                self.process.stdin.close()
            except OSError:
                # Windows can invalidate this pipe after an early rejected start.
                pass
        self.reader.join(timeout=fixture.SOCKET_TIMEOUT)
        if self.process.stdout is not None:
            self.process.stdout.close()
        if self.process.stderr is not None:
            self.stderr = self.process.stderr.read()
            self.process.stderr.close()
        else:
            self.stderr = ""

    def __enter__(self):
        return self

    def __exit__(self, _kind, _value, _traceback):
        self.close()


def report_proxy_response_timeout(product, origin, scheme, method, path, started, relay=None):
    """Record bounded synthetic state after a failed response, never a credential or body."""
    report = {
        "scheme": scheme, "method": method, "path": path,
        "elapsed_ms": round((time.monotonic() - started) * 1000),
        "proxy_exited": product.process.poll() is not None,
        "origin_http_accepts": origin.accepted_connections("http"),
        "origin_https_accepts": origin.accepted_connections("https"),
        "origin_transcript_rows": len(origin.transcript.snapshot()),
    }
    if relay is not None:
        attempts = relay.transcript.snapshot()
        report["relay"] = {"accepted": relay.accepted_connections(),
                           "dial_attempts": relay.dial_attempts(),
                           "dialed": relay.dialed_connections(),
                           "transcript_rows": len(attempts)}
        if attempts:
            latest = attempts[-1]
            report["relay"]["latest"] = {
                "protocol": latest.protocol, "auth_ok": latest.auth_ok,
                "connected": latest.connected, "denied": latest.denial is not None,
            }
    for label, command, event in (("status", "STATUS", "status"),
                                  ("intercept", "INTERCEPT LIST", "intercept"),
                                  ("history", "HISTORY", "history")):
        try:
            value = product.command(command, event)
        except (AssertionError, BrokenPipeError, OSError) as error:
            report[label] = {"error": type(error).__name__}
            continue
        if label == "status":
            report[label] = {key: value.get(key) for key in
                             ("state", "interception_enabled", "active",
                              "pending_intercepts", "capture_enabled", "generation",
                              "capture_failures", "capture_admission_failures",
                              "last_upstream_error", "response_header_writes_started",
                              "response_header_writes_completed",
                              "response_header_writes_failed")}
        elif label == "intercept":
            report[label] = {"queued_count": len(value.get("queued", [])),
                             "available": value.get("available")}
        else:
            report[label] = {key: value.get(key) for key in
                             ("admitted", "retained", "visible")}
            rows = value.get("rows", [])
            if rows:
                latest = rows[-1]
                report[label]["latest"] = {
                    "outcome": latest.get("outcome"),
                    "has_transmitted_request": bool(latest.get("transmitted_request")),
                    "has_received_response": bool(latest.get("received_response")),
                    "has_delivered_response": bool(latest.get("delivered_response")),
                }
    print("MAPP_PROXY_RESPONSE_TIMEOUT " + json.dumps(report, sort_keys=True),
          file=sys.stderr, flush=True)


def observed_getresponse(connection, product, origin, scheme, method, path, started):
    try:
        return connection.getresponse()
    except TimeoutError:
        report_proxy_response_timeout(product, origin, scheme, method, path, started)
        raise


def strict_client_context(public_ca: Path) -> ssl.SSLContext:
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.load_verify_locations(cafile=str(public_ca))
    assert context.verify_mode == ssl.CERT_REQUIRED and context.check_hostname
    return context


def inspection_connect(proxy_port: int, origin_port: int) -> tuple[socket.socket, int]:
    authority = f"localhost:{origin_port}"
    connection = socket.create_connection((fixture.HOST, proxy_port),
                                          timeout=fixture.SOCKET_TIMEOUT)
    connection.settimeout(fixture.SOCKET_TIMEOUT)
    try:
        connection.sendall((f"CONNECT {authority} HTTP/1.1\r\nHost: {authority}\r\n"
                            f"Proxy-Authorization: Bearer {TOKEN}\r\n\r\n").encode("ascii"))
        with connection.makefile("rb", buffering=0) as stream:
            status_line = stream.readline(4096)
            fields = status_line.split(b" ", 2)
            if len(fields) != 3 or fields[0] != b"HTTP/1.1" or len(fields[1]) != 3:
                raise AssertionError(f"invalid inspection CONNECT response: {status_line!r}")
            status = int(fields[1])
            for _ in range(32):
                field = stream.readline(8192)
                if field == b"\r\n":
                    return connection, status
                if not field.endswith(b"\r\n"):
                    raise AssertionError("invalid inspection CONNECT response header")
            raise AssertionError("inspection CONNECT response has too many fields")
    except Exception:
        connection.close()
        raise


def inspected_request(proxy_port: int, origin_port: int, public_ca: Path,
                      method: str, path: str, body: bytes = b"",
                      include_headers: bool = False,
                      request_headers: tuple[tuple[str, str], ...] = ()) -> tuple:
    authority = f"localhost:{origin_port}"
    connection, status = inspection_connect(proxy_port, origin_port)
    with connection:
        if status != 200:
            raise AssertionError(f"inspection CONNECT failed: {status}")
        with strict_client_context(public_ca).wrap_socket(
                connection, server_hostname="localhost") as tls:
            extra = "".join(f"{name}: {value}\r\n" for name, value in request_headers)
            wire = (f"{method} {path} HTTP/1.1\r\nHost: {authority}\r\n"
                    f"Content-Length: {len(body)}\r\nConnection: close\r\n"
                    f"{extra}\r\n").encode("ascii")
            tls.sendall(wire + body)
            response = http.client.HTTPResponse(tls)
            response.begin()
            result_body = response.read()
            result = ((response.status, tuple(response.getheaders()), result_body)
                      if include_headers else (response.status, result_body))
            response.close()
            return result


def wait_for_idle(product: ProductProxy) -> None:
    deadline = time.monotonic() + fixture.SOCKET_TIMEOUT * 2
    while time.monotonic() < deadline:
        status = product.command("STATUS", "status")
        if status["active"] == 0 and status["state"] == "running":
            return
        time.sleep(0.02)
    raise AssertionError("product listener did not become idle")


def wait_for_intercepts(product: ProductProxy, count: int) -> dict:
    deadline = time.monotonic() + fixture.SOCKET_TIMEOUT * 2
    while time.monotonic() < deadline:
        pending = product.command("INTERCEPT LIST", "intercept")
        if pending.get("available") is not True:
            raise AssertionError(f"interception queue unavailable: {pending!r}")
        if len(pending["queued"]) == count:
            return pending
        time.sleep(0.02)
    raise AssertionError(f"interception queue did not reach {count} items")


def authorized_http_request(origin: fixture.OriginFixture, proxy_port: int,
                            path: str,
                            headers: tuple[tuple[str, str], ...] = ()) -> tuple[int, tuple, bytes]:
    return fixture.request_via_proxy_once(
        origin, "http", proxy_port, "GET", path, headers=headers,
        proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))


def raw_authorized_http_request(origin: fixture.OriginFixture, proxy_port: int,
                                path: str) -> socket.socket:
    authority = f"{fixture.HOST}:{origin.port('http')}"
    client = socket.create_connection((fixture.HOST, proxy_port),
                                      timeout=fixture.SOCKET_TIMEOUT)
    client.settimeout(fixture.SOCKET_TIMEOUT)
    wire = (f"GET http://{authority}{path} HTTP/1.1\r\n"
            f"Host: {authority}\r\nProxy-Authorization: Bearer {TOKEN}\r\n"
            "Connection: close\r\n\r\n").encode("ascii")
    client.sendall(wire)
    return client


def raw_authorized_http_bytes(origin: fixture.OriginFixture, proxy_port: int,
                              target: bytes) -> socket.socket:
    authority = f"{fixture.HOST}:{origin.port('http')}".encode("ascii")
    client = socket.create_connection((fixture.HOST, proxy_port),
                                      timeout=fixture.SOCKET_TIMEOUT)
    client.settimeout(fixture.SOCKET_TIMEOUT)
    client.sendall(b"GET " + target + b" HTTP/1.1\r\nHost: " + authority +
                   b"\r\nProxy-Authorization: Bearer " + TOKEN.encode("ascii") +
                   b"\r\nCookie: " + APP_SECRET.encode("ascii") +
                   b"\r\nConnection: close\r\n\r\n")
    return client


def request_path(target: str) -> str:
    return urlsplit(target).path


def private_scope_file(root: Path, rules: tuple[str, ...]) -> Path:
    path = root / "scope-rules.txt"
    path.write_text("\n".join(rules) + "\n", encoding="ascii")
    secure_token_file(path)
    return path


def private_upstream_file(root: Path, name: str, rules: tuple[str, ...]) -> Path:
    path = root / name
    path.write_text("\n".join(rules) + "\n", encoding="ascii")
    secure_token_file(path)
    return path


def credential_command(project: Path, action: str, reference: str,
                       *source: str) -> dict:
    command = [MAPP, "proxy", "credential", action, "--project", str(project),
               "--ref", reference, *source]
    result = subprocess.run(command, text=True, capture_output=True,
                            timeout=fixture.SOCKET_TIMEOUT * 3)
    if result.returncode != 0:
        raise AssertionError(
            f"synthetic credential {action} failed: {result.returncode}, {result.stderr}")
    response = json.loads(result.stdout)
    if response != {"event": "credential", "action": action,
                    "stored": action.startswith("put-")}:
        raise AssertionError(f"unexpected credential response: {response!r}")
    return response


@contextmanager
def stored_upstream_credential(root: Path, project: Path, reference: str,
                               username: str, password: str):
    source = root / f"{reference}-source.txt"
    source.write_bytes((username + "\r\n" + password + "\r\n").encode("ascii"))
    secure_token_file(source)
    try:
        credential_command(project, "put-upstream", reference,
                           "--source-file", str(source))
    finally:
        source.unlink(missing_ok=True)
    stored = True

    def erase() -> None:
        nonlocal stored
        if stored:
            credential_command(project, "erase-upstream", reference)
            stored = False

    try:
        yield erase
    finally:
        erase()


@contextmanager
def stored_origin_identity(root: Path, project: Path, reference: str,
                           key_name: str = "mtls-client-test.key"):
    certificate = root / f"{reference}.crt"
    key = root / f"{reference}.key"
    certificate.write_bytes((fixture.FIXTURE_ROOT / "mtls-client-test.crt").read_bytes())
    key.write_bytes((fixture.FIXTURE_ROOT / key_name).read_bytes())
    secure_token_file(certificate)
    secure_token_file(key)
    try:
        credential_command(project, "put-identity", reference,
                           "--certificate-file", str(certificate),
                           "--key-file", str(key))
    finally:
        certificate.unlink(missing_ok=True)
        key.unlink(missing_ok=True)
    try:
        yield
    finally:
        credential_command(project, "erase-identity", reference)


def authorized_named_http_request(proxy_port: int, name: str, port: int,
                                  path: str) -> tuple[int, bytes]:
    authority = f"{name}:{port}"
    with socket.create_connection((fixture.HOST, proxy_port),
                                  timeout=fixture.SOCKET_TIMEOUT) as client:
        client.settimeout(fixture.SOCKET_TIMEOUT)
        client.sendall(
            (f"GET http://{authority}{path} HTTP/1.1\r\n"
             f"Host: {authority}\r\nProxy-Authorization: Bearer {TOKEN}\r\n"
             "Connection: close\r\n\r\n").encode("ascii"))
        response = http.client.HTTPResponse(client)
        response.begin()
        result = response.status, response.read()
        response.close()
        return result


def wait_for_tls_diagnostic(product: ProductProxy, expected: str) -> dict:
    deadline = time.monotonic() + fixture.SOCKET_TIMEOUT * 2
    while time.monotonic() < deadline:
        status = product.command("STATUS", "status")
        if status["last_tls_diagnostic"] == expected and status["active"] == 0:
            return status
        time.sleep(0.02)
    raise AssertionError(f"product listener did not report {expected}")


class ProductProxyHistoryTests(unittest.TestCase):
    @unittest.skipIf(sys.platform == "win32", "POSIX symlink-parent regression")
    def test_https_with_symlinked_temporary_parent(self):
        with product_directory() as parent:
            actual = parent / "actual"
            actual.mkdir(mode=0o700)
            alias = parent / "alias"
            alias.symlink_to(actual, target_is_directory=True)
            # Reproduce macOS's aliased temp parent on every POSIX CI runner.
            with product_directory(parent=alias) as root, \
                    fixture.OriginFixture("product-temp-alias-A",
                                          "inspection_origin_valid") as origin:
                token_file = root / "bearer-token.txt"
                token_file.write_text(TOKEN, encoding="ascii")
                secure_token_file(token_file)
                project = root / "project.db"
                public_ca = root / "public-local-ca.crt"
                origin_ca = fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"]
                with ProductProxy(project, token_file, origin, root / "installation-ca",
                                  public_ca, origin_ca) as product:
                    self.assertEqual(inspected_request(product.port, origin.port("https"),
                                                       public_ca, "GET", "/ok"), (200, b"OK"))
                    wait_for_idle(product)
                    self.assertEqual(product.command("HISTORY", "history")["admitted"], 1)

                # Only fixture construction resolves paths. A caller-supplied
                # symlinked CA path must still be rejected by the real CLI.
                unsafe_ca = alias / root.name / "rejected-ca"
                rejected = subprocess.run(
                    [MAPP, "proxy", "serve", "--project", str(project),
                     "--bearer-file", str(token_file),
                     "--http-origin", str(origin.port("http")),
                     "--https-origin", str(origin.port("https")),
                     "--origin-ca", str(origin_ca), "--ca-store", str(unsafe_ca),
                     "--public-ca", str(root / "rejected-public.crt")],
                    input="", text=True, capture_output=True, timeout=fixture.SOCKET_TIMEOUT)
                self.assertEqual(rejected.returncode, 3, rejected.stderr)
                self.assertEqual(rejected.stderr.strip(), "Proxy operation failed.")
                self.assertFalse((root / "rejected-ca").exists())
                self.assertFalse((root / "rejected-public.crt").exists())

    def test_wrong_host_origin_rejected_before_connect_or_capture(self):
        with product_directory() as root, \
                fixture.OriginFixture("product-wrong-host-A",
                                      "inspection_origin_wrong_host") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            origin_ca = fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"]
            with ProductProxy(root / "project.db", token_file, origin,
                              root / "installation-ca", root / "public-local-ca.crt",
                              origin_ca) as product:
                connection, status = inspection_connect(product.port, origin.port("https"))
                connection.close()
                self.assertEqual(status, 502)
                observed = wait_for_tls_diagnostic(product, "origin_name_mismatch")
                self.assertEqual(observed["origin_tls_verification_failures"], 1)
                self.assertEqual(observed["origin_tls_handshake_failures"], 0)
                self.assertEqual(observed["client_tls_handshake_failures"], 0)
                self.assertEqual(origin.accepted_connections("https"), 1)
                self.assertEqual(origin.server_names(), ("localhost",))
                self.assertEqual(origin.transcript.snapshot(), ())
                self.assertEqual(product.command("HISTORY", "history")["admitted"], 0)
                product.command("STOP", "stopped")

    def test_untrusted_client_rejected_before_inner_http_or_capture(self):
        with product_directory() as root, \
                fixture.OriginFixture("product-untrusted-client-A",
                                      "inspection_origin_valid") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            public_ca = root / "public-local-ca.crt"
            origin_ca = fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"]
            with ProductProxy(root / "project.db", token_file, origin,
                              root / "installation-ca", public_ca, origin_ca) as product:
                self.assertTrue(public_ca.is_file())
                connection, status = inspection_connect(product.port, origin.port("https"))
                self.assertEqual(status, 200)
                try:
                    # This client deliberately loads no roots, including MAPP's
                    # exported public CA, while retaining strict verification.
                    untrusted = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
                    self.assertEqual(untrusted.verify_mode, ssl.CERT_REQUIRED)
                    with self.assertRaises(ssl.SSLCertVerificationError):
                        untrusted.wrap_socket(connection, server_hostname="localhost")
                finally:
                    connection.close()
                observed = wait_for_tls_diagnostic(product, "client_handshake_failed")
                self.assertEqual(observed["client_tls_handshake_failures"], 1)
                self.assertEqual(observed["origin_tls_verification_failures"], 0)
                self.assertEqual(observed["origin_tls_handshake_failures"], 0)
                self.assertEqual(origin.accepted_connections("https"), 1)
                self.assertEqual(origin.server_names(), ("localhost",))
                self.assertEqual(origin.transcript.snapshot(), ())
                self.assertEqual(product.command("HISTORY", "history")["admitted"], 0)
                product.command("STOP", "stopped")

    def test_stop_recovers_an_inflight_response_before_freeze(self):
        with product_directory() as root, \
                fixture.OriginFixture("product-stop-recovery-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            project = root / "project.db"
            with ProductProxy(project, token_file, origin) as product:
                def request_waiting_for_second_chunk():
                    connection = http.client.HTTPConnection(
                        fixture.HOST, product.port, timeout=fixture.SOCKET_TIMEOUT * 2)
                    try:
                        authority = f"{fixture.HOST}:{origin.port('http')}"
                        connection.request("GET", f"http://{authority}/events", headers={
                            "Host": authority,
                            "Proxy-Authorization": "Bearer " + TOKEN,
                            "Connection": "close",
                        })
                        response = connection.getresponse()
                        response.read()
                    except (OSError, http.client.HTTPException):
                        pass  # STOP closes the unfinished client leg.
                    finally:
                        connection.close()

                client = threading.Thread(target=request_waiting_for_second_chunk,
                                          name="product-inflight-client")
                client.start()
                try:
                    self.assertTrue(origin.first_event_sent.wait(fixture.SOCKET_TIMEOUT))
                    before = product.command("HISTORY", "history")
                    self.assertEqual(before["admitted"], 1)
                    self.assertEqual(before["rows"][0]["outcome"], "in_flight")
                    stopped = product.command("STOP", "stopped")
                    self.assertEqual((stopped["state"], stopped["active"]),
                                     ("stopped", 0))
                    origin.release_events.set()
                    client.join(timeout=fixture.SOCKET_TIMEOUT)
                    self.assertFalse(client.is_alive())
                    after = product.command("HISTORY", "history")
                    self.assertEqual(after["admitted"], 1)
                    self.assertIn(after["rows"][0]["outcome"], ("cancelled", "incomplete"))
                    revision = product.command("FREEZE", "frozen")["revision"]
                finally:
                    origin.release_events.set()
                    client.join(timeout=fixture.SOCKET_TIMEOUT)
            reopened = subprocess.run(
                [MAPP, "proxy", "reopen", "--project", str(project),
                 "--revision", str(revision)],
                text=True, capture_output=True, timeout=fixture.SOCKET_TIMEOUT)
            self.assertEqual(reopened.returncode, 0, reopened.stderr)
            self.assertEqual(json.loads(reopened.stdout)["rows"], after["rows"])

    def test_project_lease_and_generation_survive_process_restart(self):
        with product_directory() as root, \
                fixture.OriginFixture("product-restart-A") as origin:
            project = root / "project.db"
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            args = [MAPP, "proxy", "serve", "--project", str(project),
                    "--bearer-file", str(token_file),
                    "--http-origin", str(origin.port("http"))]
            with ProductProxy(project, token_file, origin) as first:
                first_generation = first.command("STATUS", "status")["generation"]
                self.assertEqual(first.command("HISTORY", "history")["rows"], [])
                competing = subprocess.run(args, input="", text=True, capture_output=True,
                                           timeout=fixture.SOCKET_TIMEOUT)
                self.assertNotEqual(competing.returncode, 0)
                self.assertNotIn(TOKEN, competing.stdout + competing.stderr)
                aliases = []
                alternate_parent = root / "alias-parent"
                try:
                    alternate_parent.symlink_to(root, target_is_directory=True)
                    aliases.append(alternate_parent / project.name)
                except (OSError, NotImplementedError):
                    pass
                project_hardlink = root / "project-hardlink.db"
                try:
                    os.link(project, project_hardlink)
                    aliases.append(project_hardlink)
                except OSError:
                    pass
                for alias in aliases:
                    alias_args = args.copy()
                    alias_args[4] = str(alias)
                    attempted = subprocess.run(alias_args, input="", text=True,
                                               capture_output=True,
                                               timeout=fixture.SOCKET_TIMEOUT)
                    self.assertNotEqual(attempted.returncode, 0)
                if project_hardlink.exists():
                    project_hardlink.unlink()
                self.assertEqual(first.command("HISTORY", "history")["rows"], [])
            if sys.platform == "win32":
                lock_path = Path(str(project) + ".proxy.lock")
                subprocess.run(["icacls", str(lock_path), "/grant", "*S-1-1-0:R"],
                               text=True, capture_output=True, check=True)
                unsafe_lock = subprocess.run(args, input="", text=True,
                                             capture_output=True,
                                             timeout=fixture.SOCKET_TIMEOUT)
                self.assertNotEqual(unsafe_lock.returncode, 0)
                self.assertEqual(unsafe_lock.stderr.strip(), "Proxy operation failed.")
                secure_windows_path(lock_path, directory=False)
                lock_hardlink = root / "lock-hardlink"
                try:
                    os.link(lock_path, lock_hardlink)
                    linked_lock = subprocess.run(args, input="", text=True,
                                                 capture_output=True,
                                                 timeout=fixture.SOCKET_TIMEOUT)
                    self.assertNotEqual(linked_lock.returncode, 0)
                    self.assertEqual(linked_lock.stderr.strip(), "Proxy operation failed.")
                except OSError:
                    pass  # A filesystem may disallow hard links for this account.
                finally:
                    if lock_hardlink.exists():
                        lock_hardlink.unlink()
            with ProductProxy(project, token_file, origin) as second:
                second_generation = second.command("STATUS", "status")["generation"]
                self.assertGreater(second_generation, first_generation)
                result, _, body = fixture.request_via_proxy_once(
                    origin, "http", second.port, "GET", "/ok",
                    proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))
                self.assertEqual((result, body), (200, b"OK"))
                wait_for_idle(second)
                rows = second.command("HISTORY", "history")["rows"]
                self.assertEqual(len(rows), 1)
                self.assertEqual(rows[0]["generation"], second_generation)
                second.command("STOP", "stopped")
                second.command("FREEZE", "frozen")

    def test_public_ca_export_rejects_private_file_aliases(self):
        with product_directory() as root, \
                fixture.OriginFixture("product-export-path-A",
                                      "inspection_origin_valid") as origin:
            project = root / "project.db"
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            origin_ca = fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"]
            common = [MAPP, "proxy", "serve", "--project", str(project),
                      "--bearer-file", str(token_file),
                      "--http-origin", str(origin.port("http")),
                      "--https-origin", str(origin.port("https")),
                      "--origin-ca", str(origin_ca),
                      "--ca-store", str(root / "installation-ca")]
            aliases = [token_file, project]
            symlink = root / "public-symlink.crt"
            try:
                symlink.symlink_to(token_file)
                aliases.append(symlink)
            except (OSError, NotImplementedError):
                pass  # Windows may not permit unprivileged symbolic links.
            hardlink = root / "public-hardlink.crt"
            try:
                os.link(token_file, hardlink)
                aliases.append(hardlink)
            except OSError:
                pass
            for target in aliases:
                result = subprocess.run(common + ["--public-ca", str(target)], input="",
                                        text=True, capture_output=True,
                                        timeout=fixture.SOCKET_TIMEOUT)
                self.assertEqual(result.returncode, 2, target)
                self.assertIn("Public CA export target is unsafe.", result.stderr)
                self.assertNotIn(TOKEN, result.stdout + result.stderr)
                self.assertEqual(token_file.read_text(encoding="ascii"), TOKEN)
                self.assertFalse(project.exists())
            if sys.platform == "win32":
                broad = root / "broad-token.txt"
                broad.write_text(TOKEN, encoding="ascii")
                secure_token_file(broad)
                subprocess.run(["icacls", str(broad), "/grant", "*S-1-1-0:R"],
                               text=True, capture_output=True, check=True)
                broad_args = common.copy()
                broad_args[6] = str(broad)
                rejected = subprocess.run(broad_args + ["--public-ca", str(root / "safe.crt")],
                                          input="", text=True, capture_output=True,
                                          timeout=fixture.SOCKET_TIMEOUT)
                self.assertEqual(rejected.returncode, 2)
                self.assertIn("Proxy bearer file is invalid or insecure.",
                              rejected.stderr)
                self.assertFalse(project.exists())

    def test_chunked_origin_response_refines_unknown_length(self):
        with product_directory() as root, \
                fixture.OriginFixture("product-chunked-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            origin.release_events.set()
            with ProductProxy(root / "project.db", token_file, origin) as product:
                status, headers, body = fixture.request_via_proxy_once(
                    origin, "http", product.port, "GET", "/events",
                    proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))
                self.assertEqual((status, body), (200, b"data: one\n\ndata: two\n\n"))
                self.assertIn(("Transfer-Encoding", "chunked"), headers)
                wait_for_idle(product)
                row = product.command("HISTORY", "history")["rows"][0]
                self.assertEqual(row["outcome"], "complete")
                for revision in ("received_response", "delivered_response"):
                    measured = row[revision]["body"]
                    self.assertEqual(measured["observed_bytes"], len(body))
                    self.assertEqual(measured["known_total"], len(body))
                    self.assertEqual(measured["retained_bytes"], 0)
                    self.assertEqual(measured["omitted_ranges"],
                                     [{"offset": 0, "length": len(body)}])
                product.command("STOP", "stopped")
                product.command("FREEZE", "frozen")

    def test_http_only_mode_needs_no_local_ca(self):
        with product_directory() as root, \
                fixture.OriginFixture("product-http-only-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            with ProductProxy(root / "project.db", token_file, origin) as product:
                status = product.command("STATUS", "status")
                self.assertIsNone(status["https_inspection_origin"])
                self.assertIs(status["tls_inspection_enabled"], False)
                result, _, body = fixture.request_via_proxy_once(
                    origin, "http", product.port, "GET", "/ok?access=" + QUERY_SECRET,
                    proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))
                self.assertEqual((result, body), (200, b"OK"))
                wait_for_idle(product)
                row = product.command("HISTORY", "history")["rows"][0]
                self.assertEqual((row["scheme"], row["outcome"]), ("http", "complete"))
                self.assertIn("?[redacted]", row["original_request"]["target"])
                self.assertEqual(row["transmitted_request"]["target"], "/ok?[redacted]")
                self.assertEqual(origin.transcript.snapshot()[0].request_line,
                                 ("GET /ok?access=" + QUERY_SECRET + " HTTP/1.1\r\n").encode())
                product.command("STOP", "stopped")
                product.command("FREEZE", "frozen")
            self.assertFalse((root / "installation-ca").exists())
            self.assertNotIn(QUERY_SECRET, "\n".join(product.output))
            for file in root.glob("project.db*"):
                self.assertNotIn(QUERY_SECRET.encode("ascii"), file.read_bytes())

    def test_large_binary_and_encoded_http_https_history_reopens(self):
        payload = fixture.large_binary_body()
        self.assertGreater(len(payload), 2 * 1024 * 1024)
        decoded = b"MAPP synthetic binary\x00\xff" * 128
        with product_directory() as root, \
                fixture.OriginFixture("product-large-history-A",
                                      "inspection_origin_valid") as origin:
            project = root / "project.db"
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            public_ca = root / "public-local-ca.crt"
            origin_ca = fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"]
            with ProductProxy(project, token_file, origin, root / "installation-ca",
                              public_ca, origin_ca) as product:
                def project_storage_bytes() -> int:
                    # Include SQLite's WAL and sidecars on each platform.
                    return sum(path.stat().st_size for path in root.glob("project.db*")
                               if path.is_file())

                initial_storage = project_storage_bytes()
                largest_storage = initial_storage
                expected = []
                for scheme in ("http", "https"):
                    for method, path, request_body, status, response_body in (
                            ("POST", "/large-upload", payload, 201, b"UPLOADED"),
                            ("GET", "/large-binary", b"", 200, payload),
                            ("GET", "/encoded-binary", b"", 200, None)):
                        if scheme == "http":
                            started = time.monotonic()
                            try:
                                actual_status, headers, actual_body = fixture.request_via_proxy_once(
                                    origin, scheme, product.port, method, path, body=request_body,
                                    proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))
                            except TimeoutError:
                                report_proxy_response_timeout(product, origin, scheme, method,
                                                              path, started)
                                raise
                            if path == "/encoded-binary":
                                self.assertIn(("Content-Encoding", "gzip"), headers)
                        else:
                            actual_status, actual_body = inspected_request(
                                product.port, origin.port("https"), public_ca,
                                method, path, request_body)
                        self.assertEqual(actual_status, status)
                        if path == "/encoded-binary":
                            self.assertEqual(gzip.decompress(actual_body), decoded)
                        else:
                            self.assertEqual(actual_body, response_body)
                        expected.append((scheme, method, path, request_body, actual_body))
                        largest_storage = max(largest_storage, project_storage_bytes())

                wait_for_idle(product)
                live = product.command("HISTORY", "history")
                self.assertEqual((live["admitted"], live["retained"], live["visible"]),
                                 (6, 6, 6))
                self.assertEqual(len(origin.transcript.snapshot()), 6)
                for row, (scheme, method, path, request_body, response_body) in zip(
                        live["rows"], expected):
                    with self.subTest(scheme=scheme, path=path):
                        self.assertEqual((row["scheme"], row["outcome"]),
                                         (scheme, "complete"))
                        self.assertEqual(row["transmitted_request"]["method"], method)
                        self.assertEqual(row["transmitted_request"]["target"], path)
                        self.assertEqual(row["received_response"]["status"],
                                         201 if method == "POST" else 200)
                        self.assertEqual(row["delivered_response"]["status"],
                                         row["received_response"]["status"])
                        self.assertEqual(row["transmitted_request"]["body"]["observed_bytes"],
                                         len(request_body))
                        for response_key in ("received_response", "delivered_response"):
                            body = row[response_key]["body"]
                            self.assertEqual(body["availability"], "omitted_by_policy")
                            self.assertEqual((body["observed_bytes"], body["known_total"],
                                              body["retained_bytes"]),
                                             (len(response_body), len(response_body), 0))
                            self.assertEqual(body["omitted_ranges"],
                                             [{"offset": 0, "length": len(response_body)}])
                        if request_body:
                            original_body = row["original_request"]["body"]
                            self.assertEqual((original_body["observed_bytes"],
                                              original_body["known_total"]),
                                             (len(request_body), len(request_body)))
                            body = row["transmitted_request"]["body"]
                            self.assertEqual(body["availability"], "omitted_by_policy")
                            self.assertEqual((body["known_total"], body["retained_bytes"]),
                                             (len(request_body), 0))
                        if path == "/encoded-binary":
                            for response_key in ("received_response", "delivered_response"):
                                fields = row[response_key]["headers"]
                                self.assertIn({"name": "Content-Encoding", "value": "gzip"},
                                              fields)
                received = origin.transcript.snapshot()
                self.assertEqual((received[0].body, received[3].body), (payload, payload))
                self.assertEqual([item.transport for item in received],
                                 ["http"] * 3 + ["https"] * 3)
                product.command("STOP", "stopped")
                revision = product.command("FREEZE", "frozen")["revision"]
                largest_storage = max(largest_storage, project_storage_bytes())
                self.assertLess(largest_storage - initial_storage, 1024 * 1024,
                                "capture-policy omissions must not spool multi-MiB bodies "
                                "into the project database or WAL")

            reopened = subprocess.run(
                [MAPP, "proxy", "reopen", "--project", str(project),
                 "--revision", str(revision)],
                text=True, capture_output=True, timeout=fixture.SOCKET_TIMEOUT)
            self.assertEqual(reopened.returncode, 0, reopened.stderr)
            self.assertEqual(json.loads(reopened.stdout)["rows"], live["rows"])

    def test_sse_live_row_and_capture_omission_distinguish_transfer_failure(self):
        first_event = b"data: one\n\n"
        second_event = b"data: two\n\n"
        with product_directory() as root, \
                fixture.OriginFixture("product-stream-history-A") as origin:
            project = root / "project.db"
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            with ProductProxy(project, token_file, origin) as product:
                authority = f"{fixture.HOST}:{origin.port('http')}"
                connection = http.client.HTTPConnection(
                    fixture.HOST, product.port, timeout=fixture.SOCKET_TIMEOUT)
                try:
                    started = time.monotonic()
                    connection.request("GET", f"http://{authority}/events", headers={
                        "Host": authority,
                        "Proxy-Authorization": "Bearer " + TOKEN,
                        "Connection": "close",
                    })
                    response = observed_getresponse(
                        connection, product, origin, "http", "GET", "/events", started)
                    self.assertEqual(response.status, 200)
                    self.assertTrue(origin.first_event_sent.wait(fixture.SOCKET_TIMEOUT))
                    self.assertEqual(response.read(len(first_event)), first_event)
                    deadline = time.monotonic() + fixture.SOCKET_TIMEOUT
                    while True:
                        in_flight = product.command("HISTORY", "history")
                        row = in_flight["rows"][0]
                        if (row.get("received_response") and row.get("delivered_response") and
                                row["received_response"]["body"]["observed_bytes"] >=
                                len(first_event) and
                                row["delivered_response"]["body"]["observed_bytes"] >=
                                len(first_event)):
                            break
                        self.assertLess(time.monotonic(), deadline,
                                        "first SSE event must appear in paired live history")
                        time.sleep(0.01)
                    self.assertEqual(in_flight["admitted"], 1)
                    self.assertEqual(row["outcome"], "in_flight")
                    self.assertEqual(row["received_response"]["status"], 200)
                    self.assertFalse(origin.release_events.is_set())
                    origin.release_events.set()
                    self.assertEqual(response.read(), second_event)
                    response.close()
                finally:
                    origin.release_events.set()
                    connection.close()

                wait_for_idle(product)
                completed = product.command("HISTORY", "history")["rows"][0]
                self.assertEqual(completed["outcome"], "complete")
                for key in ("received_response", "delivered_response"):
                    body = completed[key]["body"]
                    self.assertEqual(body["availability"], "omitted_by_policy")
                    self.assertEqual((body["observed_bytes"], body["known_total"],
                                      body["retained_bytes"]),
                                     (len(first_event + second_event),
                                      len(first_event + second_event), 0))

                connection = http.client.HTTPConnection(
                    fixture.HOST, product.port, timeout=fixture.SOCKET_TIMEOUT)
                try:
                    started = time.monotonic()
                    connection.request("GET", f"http://{authority}/disconnect", headers={
                        "Host": authority,
                        "Proxy-Authorization": "Bearer " + TOKEN,
                        "Connection": "close",
                    })
                    response = observed_getresponse(
                        connection, product, origin, "http", "GET", "/disconnect", started)
                    self.assertEqual(response.status, 200)
                    with self.assertRaises(http.client.IncompleteRead) as interrupted:
                        response.read()
                    self.assertEqual(interrupted.exception.partial, b"part")
                    response.close()
                finally:
                    connection.close()
                wait_for_idle(product)
                live = product.command("HISTORY", "history")
                self.assertEqual((live["admitted"], live["retained"]), (2, 2))
                self.assertEqual([row["outcome"] for row in live["rows"]],
                                 ["complete", "incomplete"])
                failed = live["rows"][1]["received_response"]["body"]
                self.assertEqual((failed["availability"], failed["observed_bytes"],
                                  failed["known_total"]),
                                 ("incomplete_transfer", 4, 12))
                self.assertEqual([item.request_line for item in origin.transcript.snapshot()],
                                 [b"GET /events HTTP/1.1\r\n",
                                  b"GET /disconnect HTTP/1.1\r\n"])
                product.command("STOP", "stopped")
                revision = product.command("FREEZE", "frozen")["revision"]

            reopened = subprocess.run(
                [MAPP, "proxy", "reopen", "--project", str(project),
                 "--revision", str(revision)],
                text=True, capture_output=True, timeout=fixture.SOCKET_TIMEOUT)
            self.assertEqual(reopened.returncode, 0, reopened.stderr)
            self.assertEqual(json.loads(reopened.stdout)["rows"], live["rows"])

    def test_origin_disconnect_preserves_incomplete_pair(self):
        with product_directory() as root, \
                fixture.OriginFixture("product-disconnect-A", "inspection_origin_valid") as origin:
            project = root / "project.db"
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            origin_ca = fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"]
            with ProductProxy(project, token_file, origin, root / "installation-ca",
                              root / "public-local-ca.crt", origin_ca) as product:
                connection = http.client.HTTPConnection(fixture.HOST, product.port,
                                                        timeout=fixture.SOCKET_TIMEOUT)
                target = f"http://{fixture.HOST}:{origin.port('http')}/disconnect"
                try:
                    started = time.monotonic()
                    connection.request("GET", target, headers={
                        "Host": f"{fixture.HOST}:{origin.port('http')}",
                        "Proxy-Authorization": "Bearer " + TOKEN,
                        "Connection": "close",
                    })
                    response = observed_getresponse(
                        connection, product, origin, "http", "GET", "/disconnect", started)
                    self.assertEqual(response.status, 200)
                    with self.assertRaises(http.client.IncompleteRead) as interrupted:
                        response.read()
                    self.assertEqual(interrupted.exception.partial, b"part")
                    response.close()
                finally:
                    connection.close()
                wait_for_idle(product)
                live = product.command("HISTORY", "history")
                self.assertEqual((live["admitted"], live["retained"], live["visible"]),
                                 (1, 1, 1))
                row = live["rows"][0]
                self.assertEqual(row["transmitted_request"]["method"], "GET")
                self.assertEqual(row["received_response"]["status"], 200)
                self.assertEqual(row["received_response"]["body"], {
                    "availability": "incomplete_transfer",
                    "observed_bytes": 4,
                    "retained_bytes": 0,
                    "known_total": 12,
                    "omitted_ranges": [{"offset": 0, "length": 12}],
                })
                self.assertEqual(row["delivered_response"]["status"], 200)
                self.assertEqual(row["delivered_response"]["body"],
                                 row["received_response"]["body"])
                self.assertEqual(row["outcome"], "incomplete")
                self.assertEqual(origin.transcript.snapshot()[0].request_line,
                                 b"GET /disconnect HTTP/1.1\r\n")
                product.command("STOP", "stopped")
                revision = product.command("FREEZE", "frozen")["revision"]
            reopened = subprocess.run(
                [MAPP, "proxy", "reopen", "--project", str(project),
                 "--revision", str(revision)],
                text=True, capture_output=True, timeout=fixture.SOCKET_TIMEOUT)
            self.assertEqual(reopened.returncode, 0, reopened.stderr)
            self.assertEqual(json.loads(reopened.stdout)["rows"], live["rows"])

    def test_seven_paired_exchanges_filter_freeze_and_reopen(self):
        with product_directory() as root, \
                fixture.OriginFixture("product-history-A", "inspection_origin_valid") as origin:
            project = root / "project.db"
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN + "\n", encoding="ascii")
            secure_token_file(token_file)
            ca_store = root / "installation-ca"
            public_ca = root / "public-local-ca.crt"
            origin_ca = fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"]

            # A bearer value on argv cannot replace the explicit private file.
            invalid = subprocess.run(
                [MAPP, "proxy", "serve", "--project", str(project),
                 "--token", TOKEN, "--http-origin", str(origin.port("http"))],
                text=True, capture_output=True, timeout=fixture.SOCKET_TIMEOUT)
            self.assertEqual(invalid.returncode, 2)
            self.assertNotIn(TOKEN, invalid.stdout + invalid.stderr)
            if sys.platform.startswith("linux"):
                token_file.chmod(0o644)
                insecure = subprocess.run(
                    [MAPP, "proxy", "serve", "--project", str(project),
                     "--bearer-file", str(token_file), "--http-origin",
                     str(origin.port("http"))],
                    text=True, capture_output=True, timeout=fixture.SOCKET_TIMEOUT)
                self.assertEqual(insecure.returncode, 2)
                self.assertFalse(project.exists())
                token_file.chmod(0o600)

            with ProductProxy(project, token_file, origin, ca_store, public_ca,
                              origin_ca) as product:
                self.assertTrue(project.is_file())
                self.assertNotIn("PRIVATE KEY", public_ca.read_text(encoding="ascii"))
                status = product.command("STATUS", "status")
                self.assertEqual(status["bind"], "127.0.0.1")
                self.assertEqual(status["http_origin"],
                                 f"127.0.0.1:{origin.port('http')}")
                self.assertEqual((status["connection_limit"], status["idle_timeout_ms"]),
                                 (16, 5000))
                self.assertEqual(status["https_inspection_origin"],
                                 f"127.0.0.1:{origin.port('https')}")
                self.assertIs(status["tls_inspection_enabled"], True)
                if sys.platform.startswith("linux"):
                    self.assertEqual(project.stat().st_mode & 0o077, 0)
                    self.assertEqual(ca_store.stat().st_mode & 0o077, 0)

                # Denied requests do not dial an origin or enter live history.
                with socket.create_connection((fixture.HOST, product.port),
                                              timeout=fixture.SOCKET_TIMEOUT) as denied:
                    denied.settimeout(fixture.SOCKET_TIMEOUT)
                    denied.sendall((f"GET http://{fixture.HOST}:{origin.port('http')}/ok "
                                    f"HTTP/1.1\r\nHost: {fixture.HOST}:{origin.port('http')}\r\n"
                                    "Connection: close\r\n\r\n").encode("ascii"))
                    with denied.makefile("rb") as stream:
                        self.assertIn(b" 407 ", stream.readline(4096))
                self.assertEqual(origin.accepted_connections("http"), 0)
                self.assertEqual(origin.accepted_connections("https"), 0)
                self.assertEqual(product.command("HISTORY", "history")["admitted"], 0)

                expected = []
                for method, path, body, status, result in (
                    ("GET", "/ok", b"", 200, b"OK"),
                    ("GET", "/binary", b"", 200, b"\x00\xffOK"),
                    ("POST", "/upload", HTTP_BODY, 201, b"UPLOADED"),
                ):
                    extra = (("Authorization", "Bearer " + APP_SECRET),
                             ("Cookie", "session=" + APP_SECRET)) if body else ()
                    received_status, _, received_body = fixture.request_via_proxy_once(
                        origin, "http", product.port, method, path,
                        headers=extra, body=body,
                        proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))
                    self.assertEqual((received_status, received_body), (status, result))
                    expected.append(("http", method, path, status, body))

                for method, path, body, status, result in (
                    ("GET", "/ok", b"", 200, b"OK"),
                    ("POST", "/upload", HTTPS_BODY, 201, b"UPLOADED"),
                    ("GET", "/binary", b"", 200, b"\x00\xffOK"),
                ):
                    self.assertEqual(inspected_request(product.port, origin.port("https"),
                                                       public_ca, method, path, body),
                                     (status, result))
                    expected.append(("https", method, path, status, body))
                wait_for_idle(product)
                capture_status = product.command("STATUS", "status")
                self.assertEqual((capture_status["capture_failures"],
                                  capture_status["capture_admission_failures"]), (0, 0))
                running = product.command("HISTORY", "history")
                self.assertEqual((running["admitted"], running["retained"],
                                  running["visible"], running["hidden"], running["evicted"]),
                                 (6, 6, 6, 0, 0))
                self.assertEqual({row["scheme"] for row in running["rows"]},
                                 {"http", "https"})

                self.assertEqual(product.command("FREEZE", "error")["reason"],
                                 "stop-before-freeze")
                stopped = product.command("STOP", "stopped")
                self.assertEqual((stopped["state"], stopped["port"], stopped["active"]),
                                 ("stopped", 0, 0))
                fixture.assert_ports_released((product.port,))
                restarted = product.command("START", "ready")
                self.assertEqual((restarted["port"], restarted["generation"]),
                                 (product.port, 2))

                status, headers, response_body = fixture.request_via_proxy_once(
                    origin, "http", product.port, "GET", "/repeat",
                    proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))
                self.assertEqual((status, response_body), (200, b"REPEATED"))
                self.assertEqual([value for name, value in headers if name.lower() == "x-repeat"],
                                 ["first", "second"])
                expected.append(("http", "GET", "/repeat", 200, b""))
                wait_for_idle(product)
                capture_status = product.command("STATUS", "status")
                self.assertEqual((capture_status["capture_failures"],
                                  capture_status["capture_admission_failures"]), (0, 0))
                history = product.command("HISTORY", "history")
                self.assertEqual((history["admitted"], history["retained"],
                                  history["visible"], history["hidden"], history["evicted"]),
                                 (7, 7, 7, 0, 0))
                self.assertEqual([row["id"] for row in history["rows"]],
                                 sorted({row["id"] for row in history["rows"]}))
                self.assertEqual([row["generation"] for row in history["rows"]],
                                 [1] * 6 + [2])
                for row, (scheme, method, path, status, body) in zip(history["rows"], expected):
                    self.assertEqual(row["scheme"], scheme)
                    self.assertEqual(row["protocol"], "HTTP/1.1")
                    self.assertEqual(row["source"], "proxy")
                    self.assertEqual(row["destination"],
                                     f"127.0.0.1:{origin.port(scheme)}")
                    self.assertGreater(row["connection_id"], 0)
                    self.assertGreater(row["started_ms"], 0)
                    self.assertIsNotNone(row["duration_ms"])
                    self.assertGreaterEqual(row["duration_ms"], 0)
                    self.assertEqual(row["outcome"], "complete")
                    self.assertEqual(row["original_request"]["method"], method)
                    self.assertEqual(row["transmitted_request"]["method"], method)
                    self.assertEqual(row["transmitted_request"]["target"], path)
                    self.assertIn(path, row["original_request"]["target"])
                    self.assertEqual(row["received_response"]["status"], status)
                    self.assertEqual(row["delivered_response"]["status"], status)
                    self.assertEqual(row["transmitted_request"]["body"]["observed_bytes"],
                                     len(body))
                    self.assertEqual(row["transmitted_request"]["body"]["retained_bytes"], 0)
                    if body:
                        self.assertEqual(row["transmitted_request"]["body"]["availability"],
                                         "omitted_by_policy")
                        self.assertEqual(row["transmitted_request"]["body"]["known_total"],
                                         len(body))
                        self.assertEqual(row["transmitted_request"]["body"]["omitted_ranges"],
                                         [{"offset": 0, "length": len(body)}])

                received = origin.transcript.snapshot()
                self.assertEqual(len(received), 7)
                self.assertEqual(origin.server_names(), ("localhost",) * 3)
                for row, (scheme, method, path, _, body) in zip(received, expected):
                    self.assertEqual(row.transport, scheme)
                    self.assertEqual(row.request_line,
                                     f"{method} {path} HTTP/1.1\r\n".encode("ascii"))
                    self.assertEqual(row.body, body)
                    self.assertFalse(any(name.lower() == "proxy-authorization"
                                         for name, _ in row.headers))
                self.assertIn(("Authorization", "Bearer " + APP_SECRET), received[2].headers)
                for row in history["rows"]:
                    for field in (row["original_request"], row["transmitted_request"],
                                  row["received_response"], row["delivered_response"]):
                        self.assertIsInstance(field["headers"], list)
                        self.assertFalse(any(header["name"].lower() == "proxy-authorization"
                                             for header in field["headers"]))
                repeated = history["rows"][6]
                for response_field in ("received_response", "delivered_response"):
                    repeated_values = [header["value"]
                                       for header in repeated[response_field]["headers"]
                                       if header["name"].lower() == "x-repeat"]
                    self.assertEqual(repeated_values, ["first", "second"])

                filtered = product.command("FILTER /binary", "filter")
                self.assertEqual((filtered["retained"], filtered["visible"], filtered["hidden"]),
                                 (7, 2, 5))
                self.assertEqual([row["transmitted_request"]["target"]
                                  for row in filtered["rows"]], ["/binary", "/binary"])
                cleared = product.command("CLEAR", "clear")
                self.assertEqual((cleared["retained"], cleared["visible"], cleared["hidden"]),
                                 (7, 7, 0))
                self.assertEqual(cleared["rows"], history["rows"])
                stopped = product.command("STOP", "stopped")
                self.assertEqual((stopped["state"], stopped["active"]), ("stopped", 0))
                fixture.assert_ports_released((product.port,))
                final_history = product.command("HISTORY", "history")
                self.assertEqual(final_history["rows"], history["rows"])
                revision = product.command("FREEZE", "frozen")["revision"]
                self.assertGreater(revision, 0)

            reopened = subprocess.run(
                [MAPP, "proxy", "reopen", "--project", str(project),
                 "--revision", str(revision)],
                text=True, capture_output=True, timeout=fixture.SOCKET_TIMEOUT)
            self.assertEqual(reopened.returncode, 0, reopened.stderr)
            offline = json.loads(reopened.stdout)
            self.assertEqual(offline["event"], "reopened")
            self.assertEqual((offline["admitted"], offline["retained"],
                              offline["visible"], offline["hidden"], offline["evicted"]),
                             (7, 7, 7, 0, 0))
            self.assertEqual(offline["rows"], final_history["rows"])
            all_output = "\n".join(product.output) + product.stderr + reopened.stdout + reopened.stderr
            self.assertNotIn(TOKEN, all_output)
            self.assertNotIn("Proxy-Authorization", all_output)
            self.assertNotIn(APP_SECRET, all_output)
            self.assertNotIn("PRIVATE KEY", all_output)
            for file in root.glob("project.db*"):
                data = file.read_bytes()
                self.assertNotIn(TOKEN.encode("ascii"), data)
                self.assertNotIn(APP_SECRET.encode("ascii"), data)
                self.assertNotIn(b"fixture-private-payload", data)


class ProductScopeTests(unittest.TestCase):
    def test_invalid_or_shared_scope_file_never_starts_product(self):
        with product_directory() as root, \
                fixture.OriginFixture("product-scope-invalid-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope_file = private_scope_file(root, (
                f"deny-binary capture request exclude 127.0.0.1 {origin.port('http')} /binary GET * *",
            ))

            def rejected_start():
                result = subprocess.run(
                    [MAPP, "proxy", "serve", "--project", str(root / "project.db"),
                     "--bearer-file", str(token_file),
                     "--http-origin", str(origin.port("http")),
                     "--scope-file", str(scope_file)],
                    input="", text=True, capture_output=True,
                    timeout=fixture.SOCKET_TIMEOUT)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertEqual(result.stdout, "")
                self.assertEqual(result.stderr.strip(),
                                 "Proxy scope file is invalid or insecure.")
                self.assertEqual(origin.accepted_connections("http"), 0)

            hardlink = root / "scope-hardlink.txt"
            os.link(scope_file, hardlink)
            try:
                rejected_start()
            finally:
                hardlink.unlink()

            if sys.platform.startswith("linux"):
                scope_file.chmod(0o644)
                rejected_start()

            private_scope_file(root, (
                f"invalid-route route response exclude 127.0.0.1 {origin.port('http')} /ok GET 200 text/plain",
            ))
            rejected_start()

    def test_scope_forwarding_capture_preview_filter_and_project_restart(self):
        with product_directory() as root, \
                fixture.OriginFixture("product-scope-A",
                                      "inspection_origin_valid") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            http_port = origin.port("http")
            https_port = origin.port("https")
            scope_file = private_scope_file(root, (
                f"deny-upload route request exclude 127.0.0.1 {http_port} /upload POST * *",
                f"skip-binary capture request exclude 127.0.0.1 {http_port} /binary GET * *",
                f"skip-text-response capture response exclude 127.0.0.1 {http_port} * GET 200 text/plain",
                f"preview-http intercept request include 127.0.0.1 {http_port} /ok GET * *",
                f"preview-https-response intercept response include localhost {https_port} /ok GET 200 text/plain",
            ))
            public_ca = root / "public-local-ca.crt"
            origin_ca = fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"]
            with ProductProxy(root / "project-a.db", token_file, origin,
                              root / "installation-ca", public_ca, origin_ca,
                              scope_file) as product:
                self.assertTrue(product.command("STATUS", "status")["scope_enabled"])
                self.assertEqual(origin.accepted_connections("http"), 0)
                self.assertEqual(origin.accepted_connections("https"), 0)

                request_preview = product.command(
                    f"SCOPE request GET 127.0.0.1 {http_port} /ok * *", "scope")
                self.assertTrue(request_preview["route"]["include"])
                self.assertTrue(request_preview["capture"]["include"])
                self.assertTrue(request_preview["capture"]["pending_response_rules"])
                self.assertEqual(request_preview["intercept"]["rule_id"], "preview-http")
                self.assertTrue(request_preview["intercept"]["include"])
                self.assertNotIn("127.0.0.1", json.dumps(request_preview))

                response_preview = product.command(
                    f"SCOPE response GET 127.0.0.1 {http_port} /ok 200 text/plain", "scope")
                self.assertFalse(response_preview["capture"]["include"])
                self.assertEqual(response_preview["capture"]["rule_id"], "skip-text-response")
                for path, status, media in (("/missing", 404, "text/plain"),
                                            ("/encoded-binary", 200, "application/octet-stream")):
                    selected = product.command(
                        f"SCOPE response GET 127.0.0.1 {http_port} {path} {status} {media}",
                        "scope")
                    self.assertTrue(selected["capture"]["include"])
                https_preview = product.command(
                    f"SCOPE response GET localhost {https_port} /ok 200 text/plain", "scope")
                self.assertEqual(https_preview["intercept"]["rule_id"],
                                 "preview-https-response")
                self.assertTrue(https_preview["intercept"]["include"])

                status, _, _ = fixture.request_via_proxy_once(
                    origin, "http", product.port, "POST", "/upload", body=b"synthetic",
                    proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))
                self.assertEqual(status, 403)
                self.assertEqual(origin.accepted_connections("http"), 0)
                self.assertEqual(product.command("HISTORY", "history")["admitted"], 0)

                status, _, body = fixture.request_via_proxy_once(
                    origin, "http", product.port, "GET", "/binary",
                    proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))
                self.assertEqual((status, body), (200, b"\x00\xffOK"))
                self.assertEqual(origin.accepted_connections("http"), 1)
                self.assertEqual(product.command("HISTORY", "history")["admitted"], 0)

                for path, expected_status, expected_body in (
                        ("/ok", 200, b"OK"),
                        ("/missing", 404, b"NOT FOUND")):
                    started = time.monotonic()
                    try:
                        status, _, body = fixture.request_via_proxy_once(
                            origin, "http", product.port, "GET", path,
                            proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))
                    except TimeoutError:
                        report_proxy_response_timeout(product, origin, "http", "GET", path,
                                                      started)
                        raise
                    self.assertEqual((status, body), (expected_status, expected_body))
                status, headers, encoded = fixture.request_via_proxy_once(
                    origin, "http", product.port, "GET", "/encoded-binary",
                    proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))
                self.assertEqual(status, 200)
                self.assertIn(("Content-Type", "application/octet-stream"), headers)
                self.assertEqual(gzip.decompress(encoded),
                                 b"MAPP synthetic binary\x00\xff" * 128)
                self.assertEqual(inspected_request(product.port, https_port, public_ca,
                                                   "GET", "/ok"), (200, b"OK"))
                wait_for_idle(product)
                self.assertEqual(origin.accepted_connections("http"), 4)
                self.assertEqual(origin.accepted_connections("https"), 1)
                self.assertEqual(origin.server_names(), ("localhost",))
                live = product.command("HISTORY", "history")
                self.assertEqual((live["admitted"], live["retained"]), (4, 4))
                self.assertEqual([row["scheme"] for row in live["rows"]],
                                 ["http", "http", "http", "https"])
                self.assertEqual([row["received_response"]["status"]
                                  for row in live["rows"]], [200, 404, 200, 200])
                self.assertTrue(live["rows"][0]["response_capture_excluded"])
                for key in ("received_response", "delivered_response"):
                    self.assertEqual(live["rows"][0][key]["headers"], [])
                for row in live["rows"][1:]:
                    self.assertFalse(row["response_capture_excluded"])
                    self.assertTrue(row["received_response"]["headers"])
                    self.assertEqual(row["outcome"], "complete")
                self.assertEqual(live["rows"][0]["outcome"], "complete")

                status = product.command("STATUS", "status")
                self.assertEqual((status["route_excluded"], status["capture_excluded"],
                                  status["response_capture_excluded"]), (1, 1, 1))
                self.assertEqual(status["opaque_passthrough"], 0)

                filtered = product.command("FILTER /binary", "filter")
                self.assertEqual((filtered["retained"], filtered["visible"]), (4, 0))
                status_code, _, body = fixture.request_via_proxy_once(
                    origin, "http", product.port, "GET", "/ok",
                    proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))
                self.assertEqual((status_code, body), (200, b"OK"))
                self.assertEqual(origin.accepted_connections("http"), 5)
                hidden = product.command("HISTORY", "history")
                self.assertEqual((hidden["admitted"], hidden["retained"], hidden["visible"]),
                                 (5, 5, 0))
                self.assertEqual(product.command("CLEAR", "clear")["visible"], 5)

                previous_generation = product.command("STATUS", "status")["generation"]
                self.assertEqual(product.command("STOP", "stopped")["state"], "stopped")
                fixture.assert_ports_released((product.port,))
                restarted = product.command("START", "ready")
                self.assertGreater(restarted["generation"], previous_generation)
                self.assertTrue(restarted["scope_enabled"])
                status_code, _, _ = fixture.request_via_proxy_once(
                    origin, "http", product.port, "POST", "/upload", body=b"synthetic",
                    proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))
                self.assertEqual(status_code, 403)
                self.assertEqual(origin.accepted_connections("http"), 5)
                self.assertEqual(product.command("HISTORY", "history")["admitted"], 5)
                self.assertEqual(product.command("STOP", "stopped")["state"], "stopped")
                revision = product.command("FREEZE", "frozen")["revision"]

            reopened = subprocess.run(
                [MAPP, "proxy", "reopen", "--project", str(root / "project-a.db"),
                 "--revision", str(revision)],
                text=True, capture_output=True, timeout=fixture.SOCKET_TIMEOUT)
            self.assertEqual(reopened.returncode, 0, reopened.stderr)
            saved = json.loads(reopened.stdout)
            self.assertEqual(saved["event"], "reopened")
            self.assertEqual(saved["admitted"], 5)
            self.assertEqual([row["response_capture_excluded"] for row in saved["rows"]],
                             [True, False, False, False, True])

            # A distinct project with no scope file uses its own policy and
            # capture generation, even when the same owned origin is reused.
            with ProductProxy(root / "project-b.db", token_file, origin) as other:
                self.assertFalse(other.command("STATUS", "status")["scope_enabled"])
                status_code, _, body = fixture.request_via_proxy_once(
                    origin, "http", other.port, "POST", "/upload", body=b"synthetic",
                    proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))
                self.assertEqual((status_code, body), (201, b"UPLOADED"))
                wait_for_idle(other)
                self.assertEqual(other.command("HISTORY", "history")["admitted"], 1)
                self.assertEqual(origin.accepted_connections("http"), 6)

    def test_route_exclusion_precedence_and_connect_deny_never_dial(self):
        with product_directory() as root, \
                fixture.OriginFixture("product-scope-connect-A",
                                      "inspection_origin_valid") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            http_port = origin.port("http")
            https_port = origin.port("https")
            scope_file = private_scope_file(root, (
                f"allow-http route request include 127.0.0.1 {http_port} /ok GET * *",
                f"deny-http route request exclude 127.0.0.1 {http_port} /ok GET * *",
                f"allow-connect route request include localhost {https_port} * CONNECT * *",
                f"deny-connect route request exclude localhost {https_port} * CONNECT * *",
            ))
            public_ca = root / "public-local-ca.crt"
            origin_ca = fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"]
            with ProductProxy(root / "project.db", token_file, origin,
                              root / "installation-ca", public_ca, origin_ca,
                              scope_file) as product:
                for method, host, port, path, rule_id in (
                        ("GET", "127.0.0.1", http_port, "/ok", "deny-http"),
                        ("CONNECT", "localhost", https_port, "*", "deny-connect")):
                    preview = product.command(
                        f"SCOPE request {method} {host} {port} {path} * *", "scope")
                    self.assertFalse(preview["route"]["include"])
                    self.assertEqual(preview["route"]["source"], "exclude_rule")
                    self.assertEqual(preview["route"]["rule_id"], rule_id)
                unmatched = product.command(
                    f"SCOPE request GET 127.0.0.1 {http_port} /binary * *", "scope")
                self.assertFalse(unmatched["route"]["include"])
                self.assertEqual(unmatched["route"]["source"], "include_no_match")

                status_code, _, _ = fixture.request_via_proxy_once(
                    origin, "http", product.port, "GET", "/ok",
                    proxy_headers=(("Proxy-Authorization", "Bearer " + TOKEN),))
                self.assertEqual(status_code, 403)
                connection, connect_status = inspection_connect(product.port, https_port)
                connection.close()
                self.assertEqual(connect_status, 403)
                self.assertEqual(origin.accepted_connections("http"), 0)
                self.assertEqual(origin.accepted_connections("https"), 0)
                self.assertEqual(origin.transcript.snapshot(), ())
                self.assertEqual(product.command("HISTORY", "history")["admitted"], 0)
                status = product.command("STATUS", "status")
                self.assertEqual(status["route_excluded"], 2)
                self.assertEqual(status["opaque_passthrough"], 0)

    def test_inspected_https_defers_inner_path_rule_until_after_verified_tls(self):
        with product_directory() as root, \
                fixture.OriginFixture("product-scope-inner-A",
                                      "inspection_origin_valid") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            https_port = origin.port("https")
            scope_file = private_scope_file(root, (
                f"deny-inner-binary route request exclude localhost {https_port} /binary GET * *",
            ))
            public_ca = root / "public-local-ca.crt"
            origin_ca = fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"]
            with ProductProxy(root / "project.db", token_file, origin,
                              root / "installation-ca", public_ca, origin_ca,
                              scope_file) as product:
                outer = product.command(
                    f"SCOPE request CONNECT localhost {https_port} * * *", "scope")
                self.assertTrue(outer["route"]["include"])
                self.assertTrue(outer["route"]["pending_inner_rules"])
                inner = product.command(
                    f"SCOPE request GET localhost {https_port} /binary * *", "scope")
                self.assertFalse(inner["route"]["include"])
                self.assertEqual(inner["route"]["rule_id"], "deny-inner-binary")
                denied_status, _ = inspected_request(product.port, https_port,
                                                     public_ca, "GET", "/binary")
                self.assertEqual(denied_status, 403)
                self.assertEqual(origin.accepted_connections("https"), 1,
                                 "CONNECT may establish the verified TLS origin first")
                self.assertEqual(origin.server_names(), ("localhost",))
                self.assertEqual(origin.transcript.snapshot(), (),
                                 "denied inner HTTP request must never reach the origin")
                self.assertEqual(product.command("HISTORY", "history")["admitted"], 0)
                self.assertEqual(product.command("STATUS", "status")["route_excluded"], 1)

                self.assertEqual(inspected_request(product.port, https_port,
                                                   public_ca, "GET", "/ok"), (200, b"OK"))
                wait_for_idle(product)
                self.assertEqual(origin.accepted_connections("https"), 2)
                self.assertEqual([entry.request_line for entry in origin.transcript.snapshot()],
                                 [b"GET /ok HTTP/1.1\r\n"])
                saved = product.command("HISTORY", "history")
                self.assertEqual(saved["admitted"], 1)
                self.assertEqual(saved["rows"][0]["received_response"]["status"], 200)


class ProductInterceptionTests(unittest.TestCase):
    @staticmethod
    def item_for(snapshot: dict, target: str) -> dict:
        matching = [item for item in snapshot["queued"]
                    if request_path(item["target"]) == target]
        if len(matching) != 1:
            raise AssertionError(f"expected one queued {target}: {snapshot!r}")
        return matching[0]

    @staticmethod
    def dropped_client(future) -> None:
        try:
            result = future.result(timeout=fixture.SOCKET_TIMEOUT * 2)
        except socket.timeout as error:
            raise AssertionError("dropped client remained open until socket timeout") from error
        except (OSError, http.client.HTTPException):
            return
        raise AssertionError(f"dropped client received a proxy response: {result!r}")

    @staticmethod
    def encoded(value: bytes) -> str:
        return base64.b64encode(value).decode("ascii") if value else "~"

    @staticmethod
    def ready_view(product: ProductProxy, item: dict) -> dict:
        deadline = time.monotonic() + fixture.SOCKET_TIMEOUT
        while time.monotonic() < deadline:
            view = product.command(
                f"INTERCEPT VIEW {item['id']} {item['revision']}", "intercept-view")
            if view["body_ready"]:
                return view
            time.sleep(0.01)
        raise AssertionError("paused body was not prepared")

    def test_edit_request_header_binary_body_and_preserve_source(self):
        with product_directory() as root, fixture.OriginFixture("edit-request-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope = private_scope_file(root, (
                f"edit-request intercept request include 127.0.0.1 {origin.port('http')} /upload POST * *",
            ))
            project = root / "project.db"
            source_body = b"owned-source\x00\xff"
            edited_body = b"owned-edited\xff\x00-more"
            with ProductProxy(project, token_file, origin,
                              scope_file=scope) as product:
                product.command("INTERCEPT ON", "intercept-action")
                with ThreadPoolExecutor(max_workers=1) as clients:
                    client = clients.submit(fixture.request_via_proxy_once,
                                            origin, "http", product.port, "POST", "/upload",
                                            (("X-Fictional", "source"),
                                             ("Digest", "sha-256=fictional-source")), source_body,
                                            (("Proxy-Authorization", "Bearer " + TOKEN),))
                    item = self.item_for(wait_for_intercepts(product, 1), "/upload")
                    self.assertEqual(item["revision"], 1)
                    self.assertEqual(origin.accepted_connections("http"), 0)
                    initial = product.command(
                        f"INTERCEPT VIEW {item['id']} 1", "intercept-view")
                    self.assertFalse(initial["source_wire_available"])
                    self.assertEqual(initial["source_kind"], "parsed-normalized")
                    self.assertFalse(initial["body_ready"])
                    product.command(f"INTERCEPT PREPARE {item['id']} 1", "intercept-edit")
                    before = self.ready_view(product, item)
                    self.assertEqual(base64.b64decode(before["source_body_b64"]), source_body)
                    self.assertEqual(base64.b64decode(before["staged_body_b64"]), source_body)
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 1 HEADER X-Fictional "
                        f"{self.encoded(b'edited')}", "intercept-edit")["revision"], 2)
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 2 BODY {self.encoded(edited_body)}",
                        "intercept-edit")["revision"], 3)
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 2 BODY {self.encoded(b'stale')}",
                        "error")["reason"], "intercept-stale-revision")
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 3 HEADER Host "
                        f"{self.encoded(b'other.invalid')}", "error")["reason"],
                        "intercept-invalid-edit")
                    injected_value = self.encoded(b"line\r\nX-Bad: value")
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 3 HEADER X-Injection "
                        f"{injected_value}", "error")["reason"],
                        "intercept-invalid-edit")
                    invalid_raw = self.encoded(
                        b"POST /upload HTTP/1.1\r\nHost: bad.invalid\r\n\r\n")
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 3 RAW "
                        f"{invalid_raw}",
                        "error")["reason"], "intercept-invalid-edit")
                    after = product.command(
                        f"INTERCEPT VIEW {item['id']} 3", "intercept-view")
                    self.assertTrue(after["header_changed"])
                    self.assertTrue(after["body_changed"])
                    self.assertEqual(base64.b64decode(after["source_body_b64"]), source_body)
                    self.assertEqual(base64.b64decode(after["staged_body_b64"]), edited_body)
                    staged_header = base64.b64decode(after["staged_header_b64"])
                    self.assertIn(b"X-Fictional: edited\r\n", staged_header)
                    raw_edited = staged_header.replace(
                        b"X-Fictional: edited\r\n", b"X-Fictional: raw-edited\r\n")
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 3 RAW {self.encoded(raw_edited)}",
                        "intercept-edit")["revision"], 4)
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 4 REVERT",
                        "intercept-edit")["revision"], 5)
                    reverted = product.command(
                        f"INTERCEPT VIEW {item['id']} 5", "intercept-view")
                    self.assertFalse(reverted["header_changed"] or reverted["body_changed"])
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 5 HEADER X-Fictional "
                        f"{self.encoded(b'edited')}", "intercept-edit")["revision"], 6)
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 6 BODY {self.encoded(edited_body)}",
                        "intercept-edit")["revision"], 7)
                    self.assertEqual(product.command(
                        f"INTERCEPT FORWARD {item['id']}", "intercept-action")["affected"], 1)
                    self.assertEqual(client.result(timeout=fixture.SOCKET_TIMEOUT)[::2],
                                     (201, b"UPLOADED"))
                wait_for_idle(product)
                received = origin.transcript.snapshot()
                self.assertEqual(len(received), 1)
                self.assertEqual(received[0].body, edited_body)
                fields = {name.lower(): value for name, value in received[0].headers}
                self.assertEqual(fields["x-fictional"], "edited")
                self.assertEqual(fields["content-length"], str(len(edited_body)))
                self.assertNotIn("digest", fields)
                row = product.command("HISTORY", "history")["rows"][0]
                original_fields = {field["name"].lower(): field["value"]
                                   for field in row["original_request"]["headers"]}
                transmitted_fields = {field["name"].lower(): field["value"]
                                      for field in row["transmitted_request"]["headers"]}
                self.assertEqual((original_fields["x-fictional"],
                                  transmitted_fields["x-fictional"]),
                                 ("[redacted]", "[redacted]"))
                self.assertNotIn("digest", transmitted_fields)
                self.assertEqual(row["original_request"]["body"]["observed_bytes"],
                                 len(source_body))
                self.assertEqual(row["original_request"]["body"]["known_total"],
                                 len(source_body))
                self.assertEqual(row["transmitted_request"]["body"]["observed_bytes"],
                                 len(edited_body))
                self.assertEqual(row["transmitted_request"]["body"]["known_total"],
                                 len(edited_body))
                self.assertEqual(row["outcome"], "complete")
                product.command("STOP", "stopped")
                revision = product.command("FREEZE", "frozen")["revision"]
            reopened = subprocess.run(
                [MAPP, "proxy", "reopen", "--project", str(project),
                 "--revision", str(revision)], text=True, capture_output=True,
                timeout=fixture.SOCKET_TIMEOUT)
            self.assertEqual(reopened.returncode, 0, reopened.stderr)
            saved = json.loads(reopened.stdout)["rows"][0]
            self.assertEqual(saved["original_request"]["body"]["known_total"],
                             len(source_body))
            self.assertEqual(saved["transmitted_request"]["body"]["known_total"],
                             len(edited_body))
            self.assertEqual(saved["transmitted_request"]["body"]["retained_bytes"], 0)

    def test_edit_verified_https_response_status_header_and_body(self):
        with product_directory() as root, \
                fixture.OriginFixture("edit-https-A", "inspection_origin_valid") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            public_ca = root / "public-local-ca.crt"
            origin_ca = fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"]
            scope = private_scope_file(root, (
                f"edit-https intercept response include localhost {origin.port('https')} /ok GET 200 text/plain",
            ))
            project = root / "project.db"
            with ProductProxy(project, token_file, origin,
                              root / "installation-ca", public_ca, origin_ca,
                              scope) as product:
                product.command("INTERCEPT ON", "intercept-action")
                with ThreadPoolExecutor(max_workers=1) as clients:
                    client = clients.submit(inspected_request, product.port,
                                            origin.port("https"), public_ca, "GET", "/ok",
                                            b"", True)
                    item = self.item_for(wait_for_intercepts(product, 1), "/ok")
                    self.assertEqual((item["phase"], item["status"]), ("response", 200))
                    product.command(f"INTERCEPT PREPARE {item['id']} 1", "intercept-edit")
                    before = self.ready_view(product, item)
                    self.assertEqual(base64.b64decode(before["source_body_b64"]), b"OK")
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 1 STATUS 202",
                        "intercept-edit")["revision"], 2)
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 2 HEADER X-Fictional "
                        f"{self.encoded(b'changed')}", "intercept-edit")["revision"], 3)
                    changed = b"synthetic-response\x00\xff"
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 3 BODY {self.encoded(changed)}",
                        "intercept-edit")["revision"], 4)
                    after = product.command(f"INTERCEPT VIEW {item['id']} 4", "intercept-view")
                    self.assertTrue(after["header_changed"] and after["body_changed"])
                    self.assertEqual(base64.b64decode(after["source_body_b64"]), b"OK")
                    self.assertEqual(base64.b64decode(after["staged_body_b64"]), changed)
                    product.command(f"INTERCEPT FORWARD {item['id']}", "intercept-action")
                    delivered_status, delivered_headers, delivered_body = client.result(
                        timeout=fixture.SOCKET_TIMEOUT)
                    self.assertEqual((delivered_status, delivered_body), (202, changed))
                    client_fields = {name.lower(): value for name, value in delivered_headers}
                    self.assertEqual(client_fields["x-fictional"], "changed")
                    self.assertEqual(client_fields["content-length"], str(len(changed)))
                wait_for_idle(product)
                self.assertEqual(origin.server_names(), ("localhost",))
                self.assertEqual(origin.transcript.snapshot()[0].transport, "https")
                status = product.command("STATUS", "status")
                self.assertEqual((status["origin_tls_verification_failures"],
                                  status["client_tls_handshake_failures"]), (0, 0))
                row = product.command("HISTORY", "history")["rows"][0]
                delivered_fields = {field["name"].lower(): field["value"]
                                    for field in row["delivered_response"]["headers"]}
                self.assertEqual(delivered_fields["x-fictional"], "[redacted]")
                self.assertEqual((row["received_response"]["status"],
                                  row["delivered_response"]["status"]), (200, 202))
                self.assertEqual(row["received_response"]["body"]["known_total"], 2)
                self.assertEqual(row["delivered_response"]["body"]["known_total"],
                                 len(changed))
                product.command("STOP", "stopped")
                revision = product.command("FREEZE", "frozen")["revision"]
            reopened = subprocess.run(
                [MAPP, "proxy", "reopen", "--project", str(project),
                 "--revision", str(revision)], text=True, capture_output=True,
                timeout=fixture.SOCKET_TIMEOUT)
            self.assertEqual(reopened.returncode, 0, reopened.stderr)
            saved = json.loads(reopened.stdout)["rows"][0]
            self.assertEqual((saved["received_response"]["status"],
                              saved["delivered_response"]["status"]), (200, 202))
            self.assertEqual(saved["received_response"]["body"]["known_total"], 2)
            self.assertEqual(saved["delivered_response"]["body"]["known_total"],
                             len(changed))
            self.assertEqual(saved["delivered_response"]["body"]["retained_bytes"], 0)

    def test_preparing_slow_body_blocks_forward_until_complete(self):
        with product_directory() as root, fixture.OriginFixture("edit-slow-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope = private_scope_file(root, (
                f"edit-slow intercept request include 127.0.0.1 {origin.port('http')} /upload POST * *",
            ))
            with ProductProxy(root / "project.db", token_file, origin,
                              scope_file=scope) as product:
                product.command("INTERCEPT ON", "intercept-action")
                authority = f"127.0.0.1:{origin.port('http')}"
                with socket.create_connection((fixture.HOST, product.port),
                                              timeout=fixture.SOCKET_TIMEOUT) as client:
                    client.settimeout(fixture.SOCKET_TIMEOUT)
                    client.sendall((f"POST http://{authority}/upload HTTP/1.1\r\n"
                                    f"Host: {authority}\r\n"
                                    f"Proxy-Authorization: Bearer {TOKEN}\r\n"
                                    "Content-Length: 10\r\nConnection: close\r\n\r\n"
                                    "ab").encode("ascii"))
                    item = self.item_for(wait_for_intercepts(product, 1), "/upload")
                    preparing = product.command(
                        f"INTERCEPT PREPARE {item['id']} 1", "intercept-edit")
                    self.assertFalse(preparing["body_ready"])
                    self.assertEqual(product.command(
                        f"INTERCEPT FORWARD {item['id']}", "error")["reason"],
                        "intercept-body-preparing")
                    self.assertEqual(origin.accepted_connections("http"), 0)
                    client.sendall(b"cdefghij")
                    ready = self.ready_view(product, item)
                    self.assertEqual(base64.b64decode(ready["source_body_b64"]),
                                     b"abcdefghij")
                    product.command(f"INTERCEPT FORWARD {item['id']}", "intercept-action")
                    response = http.client.HTTPResponse(client)
                    response.begin()
                    self.assertEqual((response.status, response.read()), (201, b"UPLOADED"))
                    response.close()
                wait_for_idle(product)
                self.assertEqual(origin.transcript.snapshot()[0].body, b"abcdefghij")

    def test_edit_limit_does_not_limit_unchanged_large_forwarding(self):
        with product_directory() as root, fixture.OriginFixture("edit-limit-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope = private_scope_file(root, (
                f"edit-limit intercept request include 127.0.0.1 {origin.port('http')} /large-upload POST * *",
            ))
            payload = bytes(range(256)) * 4096 + b"X"
            with ProductProxy(root / "project.db", token_file, origin,
                              scope_file=scope) as product:
                product.command("INTERCEPT ON", "intercept-action")
                authority = f"127.0.0.1:{origin.port('http')}"
                with socket.create_connection((fixture.HOST, product.port),
                                              timeout=fixture.SOCKET_TIMEOUT) as client:
                    client.settimeout(fixture.SOCKET_TIMEOUT)
                    client.sendall((f"POST http://{authority}/large-upload HTTP/1.1\r\n"
                                    f"Host: {authority}\r\n"
                                    f"Proxy-Authorization: Bearer {TOKEN}\r\n"
                                    f"Content-Length: {len(payload)}\r\n"
                                    "Connection: close\r\n\r\n").encode("ascii"))
                    item = self.item_for(wait_for_intercepts(product, 1), "/large-upload")
                    self.assertEqual(product.command(
                        f"INTERCEPT PREPARE {item['id']} 1", "error")["reason"],
                        "intercept-resource-limit")
                    self.assertEqual(origin.accepted_connections("http"), 0)
                    product.command(f"INTERCEPT FORWARD {item['id']}", "intercept-action")
                    client.sendall(payload)
                    response = http.client.HTTPResponse(client)
                    response.begin()
                    self.assertEqual((response.status, response.read()), (201, b"UPLOADED"))
                    response.close()
                wait_for_idle(product)
                self.assertEqual(origin.transcript.snapshot()[0].body, payload)

    def test_replaced_encoded_response_has_identity_framing(self):
        with product_directory() as root, fixture.OriginFixture("edit-encoded-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope = private_scope_file(root, (
                f"edit-encoded intercept response include 127.0.0.1 {origin.port('http')} /encoded-binary GET 200 application/octet-stream",
            ))
            replacement = b"fictional-identity\x00\xff"
            with ProductProxy(root / "project.db", token_file, origin,
                              scope_file=scope) as product:
                product.command("INTERCEPT ON", "intercept-action")
                with ThreadPoolExecutor(max_workers=1) as clients:
                    client = clients.submit(authorized_http_request, origin, product.port,
                                            "/encoded-binary")
                    item = self.item_for(wait_for_intercepts(product, 1),
                                         "/encoded-binary")
                    product.command(f"INTERCEPT PREPARE {item['id']} 1", "intercept-edit")
                    before = self.ready_view(product, item)
                    self.assertTrue(base64.b64decode(before["source_body_b64"]).startswith(
                        b"\x1f\x8b"))
                    product.command(
                        f"INTERCEPT EDIT {item['id']} 1 BODY {self.encoded(replacement)}",
                        "intercept-edit")
                    product.command(f"INTERCEPT FORWARD {item['id']}", "intercept-action")
                    status, headers, body = client.result(timeout=fixture.SOCKET_TIMEOUT)
                    self.assertEqual((status, body), (200, replacement))
                    delivered_fields = {name.lower(): value for name, value in headers}
                    self.assertNotIn("content-encoding", delivered_fields)
                    self.assertEqual(delivered_fields["content-length"],
                                     str(len(replacement)))
                wait_for_idle(product)
                row = product.command("HISTORY", "history")["rows"][0]
                self.assertEqual(row["received_response"]["body"]["observed_bytes"],
                                 len(base64.b64decode(before["source_body_b64"])))
                self.assertEqual(row["delivered_response"]["body"]["observed_bytes"],
                                 len(replacement))

    def test_head_response_cannot_be_changed_to_body_status(self):
        with product_directory() as root, fixture.OriginFixture("edit-head-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope = private_scope_file(root, (
                f"edit-head intercept response include 127.0.0.1 {origin.port('http')} /ok HEAD 200 text/plain",
            ))
            with ProductProxy(root / "project.db", token_file, origin,
                              scope_file=scope) as product:
                product.command("INTERCEPT ON", "intercept-action")
                with ThreadPoolExecutor(max_workers=1) as clients:
                    client = clients.submit(fixture.request_via_proxy_once,
                                            origin, "http", product.port, "HEAD", "/ok",
                                            (), b"",
                                            (("Proxy-Authorization", "Bearer " + TOKEN),))
                    item = self.item_for(wait_for_intercepts(product, 1), "/ok")
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 1 STATUS 202", "error")["reason"],
                        "intercept-invalid-edit")
                    staged = base64.b64decode(product.command(
                        f"INTERCEPT VIEW {item['id']} 1", "intercept-view")
                        ["staged_header_b64"])
                    changed = staged.replace(b"HTTP/1.1 200 OK", b"HTTP/1.1 202 Accepted")
                    self.assertNotEqual(changed, staged)
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {item['id']} 1 RAW {self.encoded(changed)}",
                        "error")["reason"], "intercept-invalid-edit")
                    product.command(f"INTERCEPT FORWARD {item['id']}", "intercept-action")
                    self.assertEqual(client.result(timeout=fixture.SOCKET_TIMEOUT)[::2],
                                     (200, b""))
                wait_for_idle(product)
                row = product.command("HISTORY", "history")["rows"][0]
                self.assertEqual((row["received_response"]["status"],
                                  row["delivered_response"]["status"]), (200, 200))

    def test_truncated_origin_during_preparation_is_incomplete(self):
        with product_directory() as root, fixture.OriginFixture("edit-truncated-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope = private_scope_file(root, (
                f"edit-truncated intercept response include 127.0.0.1 {origin.port('http')} /disconnect GET 200 *",
            ))
            with ProductProxy(root / "project.db", token_file, origin,
                              scope_file=scope) as product:
                product.command("INTERCEPT ON", "intercept-action")
                with ThreadPoolExecutor(max_workers=1) as clients:
                    client = clients.submit(authorized_http_request, origin,
                                            product.port, "/disconnect")
                    item = self.item_for(wait_for_intercepts(product, 1), "/disconnect")
                    product.command(f"INTERCEPT PREPARE {item['id']} 1", "intercept-edit")
                    self.assertEqual(wait_for_intercepts(product, 0)["queued"], [])
                    self.dropped_client(client)
                wait_for_idle(product)
                row = product.command("HISTORY", "history")["rows"][0]
                self.assertEqual(row["outcome"], "incomplete")
                self.assertEqual(row["received_response"]["status"], 200)
                self.assertEqual(row["received_response"]["body"]["observed_bytes"], 4)
                self.assertEqual(row["received_response"]["body"]["known_total"], 12)
                self.assertIsNone(row["delivered_response"])

    def test_truncated_client_upload_during_preparation_is_incomplete(self):
        with product_directory() as root, fixture.OriginFixture("edit-truncated-upload-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope = private_scope_file(root, (
                f"edit-upload intercept request include 127.0.0.1 {origin.port('http')} /upload POST * *",
            ))
            with ProductProxy(root / "project.db", token_file, origin,
                              scope_file=scope) as product:
                product.command("INTERCEPT ON", "intercept-action")
                authority = f"127.0.0.1:{origin.port('http')}"
                with socket.create_connection((fixture.HOST, product.port),
                                              timeout=fixture.SOCKET_TIMEOUT) as client:
                    client.sendall((f"POST http://{authority}/upload HTTP/1.1\r\n"
                                    f"Host: {authority}\r\n"
                                    f"Proxy-Authorization: Bearer {TOKEN}\r\n"
                                    "Content-Length: 10\r\nConnection: close\r\n\r\n"
                                    "part").encode("ascii"))
                    item = self.item_for(wait_for_intercepts(product, 1), "/upload")
                    product.command(f"INTERCEPT PREPARE {item['id']} 1", "intercept-edit")
                    client.shutdown(socket.SHUT_WR)
                    self.assertEqual(wait_for_intercepts(product, 0)["queued"], [])
                wait_for_idle(product)
                self.assertEqual(origin.accepted_connections("http"), 0)
                row = product.command("HISTORY", "history")["rows"][0]
                self.assertEqual(row["outcome"], "incomplete")
                self.assertEqual(row["original_request"]["body"]["observed_bytes"], 4)
                self.assertEqual(row["original_request"]["body"]["known_total"], 10)
                self.assertIsNone(row["transmitted_request"])

    def test_selected_request_actions_bulk_forward_and_private_queue(self):
        with product_directory() as root, fixture.OriginFixture("intercept-requests-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope_file = private_scope_file(root, (
                f"pause-requests intercept request include 127.0.0.1 {origin.port('http')} * GET * *",
            ))
            project = root / "project.db"
            with ProductProxy(project, token_file, origin, scope_file=scope_file,
                              intercept_queue_limit=4) as product:
                self.assertEqual(product.command("INTERCEPT ON", "intercept-action")["affected"], 0)
                unauthenticated, _, _ = fixture.request_via_proxy_once(
                    origin, "http", product.port, "GET", "/ok")
                self.assertEqual(unauthenticated, 407)
                self.assertEqual(wait_for_intercepts(product, 0)["queued"], [])
                self.assertEqual(origin.accepted_connections("http"), 0)
                with ThreadPoolExecutor(max_workers=3) as clients:
                    futures = {
                        "/ok": clients.submit(authorized_http_request, origin, product.port,
                                              "/ok?key=" + QUERY_SECRET,
                                              (("Cookie", APP_SECRET),)),
                        "/binary": clients.submit(authorized_http_request, origin,
                                                  product.port, "/binary"),
                        "/cookie": clients.submit(authorized_http_request, origin,
                                                  product.port, "/cookie"),
                    }
                    queued = wait_for_intercepts(product, 3)
                    self.assertTrue(queued["enabled"])
                    self.assertEqual(queued["queue_limit"], 4)
                    self.assertEqual({item["phase"] for item in queued["queued"]}, {"request"})
                    self.assertEqual(len({item["id"] for item in queued["queued"]}), 3)
                    self.assertEqual(origin.accepted_connections("http"), 0)
                    exposed = json.dumps(queued)
                    for secret in (TOKEN, QUERY_SECRET, APP_SECRET, "Cookie"):
                        self.assertNotIn(secret, exposed)

                    selected = self.item_for(queued, "/ok")
                    self.assertEqual(product.command(
                        f"INTERCEPT FORWARD {selected['id']}", "intercept-action")["affected"], 1)
                    self.assertEqual((futures["/ok"].result(timeout=fixture.SOCKET_TIMEOUT)[0],
                                      origin.accepted_connections("http")), (200, 1))
                    remaining = wait_for_intercepts(product, 2)
                    self.assertEqual({request_path(item["target"])
                                      for item in remaining["queued"]},
                                     {"/binary", "/cookie"})
                    dropped = self.item_for(remaining, "/cookie")
                    self.assertEqual(product.command(
                        f"INTERCEPT DROP {dropped['id']}", "intercept-action")["affected"], 1)
                    self.dropped_client(futures["/cookie"])
                    self.assertEqual(origin.accepted_connections("http"), 1)
                    self.assertEqual(product.command(
                        "INTERCEPT FORWARD ALL", "intercept-action")["affected"], 1)
                    self.assertEqual(futures["/binary"].result(timeout=fixture.SOCKET_TIMEOUT)[::2],
                                     (200, b"\x00\xffOK"))
                    self.assertEqual(wait_for_intercepts(product, 0)["queued"], [])
                wait_for_idle(product)
                self.assertEqual(origin.accepted_connections("http"), 2)
                rows = product.command("HISTORY", "history")["rows"]
                by_target = {request_path(row["original_request"]["target"]): row
                             for row in rows}
                self.assertEqual({path: row["outcome"] for path, row in by_target.items()},
                                 {"/ok": "complete", "/binary": "complete",
                                  "/cookie": "dropped"})
                self.assertIsNone(by_target["/cookie"]["received_response"])
                self.assertIsNone(by_target["/cookie"]["transmitted_request"])
                product.command("STOP", "stopped")
                revision = product.command("FREEZE", "frozen")["revision"]

            reopened = subprocess.run(
                [MAPP, "proxy", "reopen", "--project", str(project),
                 "--revision", str(revision)], text=True, capture_output=True,
                timeout=fixture.SOCKET_TIMEOUT)
            self.assertEqual(reopened.returncode, 0, reopened.stderr)
            saved = json.loads(reopened.stdout)
            self.assertEqual(sorted(row["outcome"] for row in saved["rows"]),
                             ["complete", "complete", "dropped"])

    def test_response_pause_selected_forward_bulk_drop_and_history(self):
        with product_directory() as root, fixture.OriginFixture("intercept-responses-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope_file = private_scope_file(root, (
                f"pause-responses intercept response include 127.0.0.1 {origin.port('http')} * GET 200 *",
            ))
            with ProductProxy(root / "project.db", token_file, origin,
                              scope_file=scope_file, intercept_queue_limit=4) as product:
                product.command("INTERCEPT ON", "intercept-action")
                with ThreadPoolExecutor(max_workers=2) as clients, \
                        raw_authorized_http_request(origin, product.port, "/ok") as selected:
                    futures = {
                        "/binary": clients.submit(authorized_http_request, origin,
                                                  product.port, "/binary"),
                        "/cookie": clients.submit(authorized_http_request, origin,
                                                  product.port, "/cookie"),
                    }
                    queued = wait_for_intercepts(product, 3)
                    self.assertEqual({item["phase"] for item in queued["queued"]}, {"response"})
                    self.assertEqual(origin.accepted_connections("http"), 3)
                    selected.settimeout(0.15)
                    with self.assertRaises(socket.timeout):
                        selected.recv(1)  # No final response header leaves MAPP while paused.
                    selected.settimeout(fixture.SOCKET_TIMEOUT)
                    item = self.item_for(queued, "/ok")
                    self.assertEqual(item["status"], 200)
                    self.assertEqual(product.command(
                        f"INTERCEPT FORWARD {item['id']}", "intercept-action")["affected"], 1)
                    response = http.client.HTTPResponse(selected)
                    response.begin()
                    self.assertEqual((response.status, response.read()), (200, b"OK"))
                    response.close()
                    self.assertEqual(len(wait_for_intercepts(product, 2)["queued"]), 2)
                    self.assertEqual(product.command(
                        "INTERCEPT DROP ALL", "intercept-action")["affected"], 2)
                    for future in futures.values():
                        self.dropped_client(future)
                wait_for_idle(product)
                rows = product.command("HISTORY", "history")["rows"]
                by_target = {request_path(row["original_request"]["target"]): row
                             for row in rows}
                self.assertEqual({path: row["outcome"] for path, row in by_target.items()},
                                 {"/ok": "complete", "/binary": "dropped",
                                  "/cookie": "dropped"})
                for path in ("/binary", "/cookie"):
                    self.assertEqual(by_target[path]["received_response"]["status"], 200)
                    self.assertIsNone(by_target[path]["delivered_response"])

    def test_request_and_response_can_pause_together(self):
        with product_directory() as root, fixture.OriginFixture("intercept-mixed-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope_file = private_scope_file(root, (
                f"pause-cookie intercept request include 127.0.0.1 {origin.port('http')} /cookie GET * *",
                f"pause-ok intercept response include 127.0.0.1 {origin.port('http')} /ok GET 200 text/plain",
            ))
            with ProductProxy(root / "project.db", token_file, origin,
                              scope_file=scope_file) as product:
                product.command("INTERCEPT ON", "intercept-action")
                with raw_authorized_http_request(origin, product.port, "/cookie") as request, \
                        raw_authorized_http_request(origin, product.port, "/ok") as response_client:
                    queued = wait_for_intercepts(product, 2)
                    request_item = self.item_for(queued, "/cookie")
                    response_item = self.item_for(queued, "/ok")
                    self.assertEqual((request_item["phase"], response_item["phase"]),
                                     ("request", "response"))
                    self.assertEqual(origin.accepted_connections("http"), 1)
                    product.command(f"INTERCEPT FORWARD {response_item['id']}",
                                    "intercept-action")
                    delivered = http.client.HTTPResponse(response_client)
                    delivered.begin()
                    self.assertEqual((delivered.status, delivered.read()), (200, b"OK"))
                    delivered.close()
                    self.assertEqual(self.item_for(wait_for_intercepts(product, 1),
                                                   "/cookie")["id"], request_item["id"])
                    self.assertEqual(origin.accepted_connections("http"), 1)
                    product.command(f"INTERCEPT DROP {request_item['id']}",
                                    "intercept-action")
                    request.settimeout(1)
                    try:
                        closed = request.recv(1)
                    except socket.timeout:
                        self.fail("dropped request client remained open")
                    except OSError:
                        closed = b""
                    self.assertEqual(closed, b"")
                wait_for_idle(product)
                self.assertEqual({request_path(row["original_request"]["target"]):
                                  row["outcome"] for row in product.command(
                                      "HISTORY", "history")["rows"]},
                                 {"/ok": "complete", "/cookie": "dropped"})

    def test_complete_request_half_close_can_still_be_forwarded(self):
        with product_directory() as root, fixture.OriginFixture("intercept-half-close-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope_file = private_scope_file(root, (
                f"pause-ok intercept request include 127.0.0.1 {origin.port('http')} /ok GET * *",
            ))
            with ProductProxy(root / "project.db", token_file, origin,
                              scope_file=scope_file) as product:
                product.command("INTERCEPT ON", "intercept-action")
                with raw_authorized_http_request(origin, product.port, "/ok") as client:
                    client.shutdown(socket.SHUT_WR)
                    queued = wait_for_intercepts(product, 1)
                    self.assertEqual(origin.accepted_connections("http"), 0)
                    product.command(
                        f"INTERCEPT FORWARD {self.item_for(queued, '/ok')['id']}",
                        "intercept-action")
                    response = http.client.HTTPResponse(client)
                    response.begin()
                    self.assertEqual((response.status, response.read()), (200, b"OK"))
                    response.close()
                wait_for_idle(product)
                self.assertEqual(origin.accepted_connections("http"), 1)
                self.assertEqual(product.command("HISTORY", "history")["rows"][0]["outcome"],
                                 "complete")

    def test_queue_list_utf8_boundary_plain_http_does_not_dial_origin(self):
        with product_directory() as root, fixture.OriginFixture("intercept-utf8-http-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope_file = private_scope_file(root, (
                f"pause-long intercept request include 127.0.0.1 {origin.port('http')} * GET * *",
            ))
            with ProductProxy(root / "project.db", token_file, origin,
                              scope_file=scope_file) as product:
                product.command("INTERCEPT ON", "intercept-action")
                prefix = f"http://{fixture.HOST}:{origin.port('http')}".encode("ascii")
                path_prefix = b"/" + b"a" * 510
                raw_target = (prefix + path_prefix + "é".encode("utf-8") +
                              b"?key=" + QUERY_SECRET.encode("ascii"))
                self.assertEqual(raw_target[len(prefix) + 511:len(prefix) + 513],
                                 "é".encode("utf-8"))
                with raw_authorized_http_bytes(origin, product.port, raw_target) as rejected:
                    response = http.client.HTTPResponse(rejected)
                    response.begin()
                    self.assertEqual(response.status, 503)
                    response.read()
                    response.close()
                wait_for_idle(product)
                self.assertEqual(product.command("STATUS", "status")[
                    "capture_admission_failures"], 1)
                self.assertEqual(wait_for_intercepts(product, 0)["queued"], [])
                self.assertEqual(origin.accepted_connections("http"), 0)

                # The project journal intentionally rejects raw high bytes.
                # Percent-encoded bytes are admissible and still exercise the
                # LIST byte bound at the same display position.
                target = prefix + path_prefix + b"%c3%a9?key=" + QUERY_SECRET.encode("ascii")
                self.assertEqual(target[len(prefix) + 511:len(prefix) + 517], b"%c3%a9")
                with raw_authorized_http_bytes(origin, product.port, target) as client:
                    queued = wait_for_intercepts(product, 1)  # LIST must decode as JSON.
                    item = queued["queued"][0]
                    self.assertEqual(item["phase"], "request")
                    self.assertTrue(item["target"].isascii())
                    self.assertLessEqual(len(item["target"].encode("utf-8")), 512)
                    for secret in (TOKEN, APP_SECRET, QUERY_SECRET):
                        self.assertNotIn(secret, json.dumps(queued))
                    self.assertEqual(origin.accepted_connections("http"), 0)
                    self.assertEqual(product.command(
                        f"INTERCEPT DROP {item['id']}", "intercept-action")["affected"], 1)
                    client.settimeout(1)
                    try:
                        closed = client.recv(1)
                    except socket.timeout:
                        self.fail("dropped UTF-8 boundary client remained open")
                    except OSError:
                        closed = b""
                    self.assertEqual(closed, b"")
                wait_for_idle(product)
                self.assertEqual(origin.accepted_connections("http"), 0)
                self.assertEqual(product.command("HISTORY", "history")["rows"][0]["outcome"],
                                 "dropped")

    def test_queue_list_raw_utf8_boundary_with_capture_exclusion(self):
        with product_directory() as root, fixture.OriginFixture("intercept-utf8-omit-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope_file = private_scope_file(root, (
                f"omit-long capture request exclude 127.0.0.1 {origin.port('http')} * GET * *",
                f"pause-long intercept request include 127.0.0.1 {origin.port('http')} * GET * *",
            ))
            with ProductProxy(root / "project.db", token_file, origin,
                              scope_file=scope_file) as product:
                product.command("INTERCEPT ON", "intercept-action")
                prefix = f"http://{fixture.HOST}:{origin.port('http')}".encode("ascii")
                target = (prefix + b"/" + b"a" * 510 + "é".encode("utf-8") +
                          b"?key=" + QUERY_SECRET.encode("ascii"))
                self.assertEqual(target[len(prefix) + 511:len(prefix) + 513],
                                 "é".encode("utf-8"))
                with raw_authorized_http_bytes(origin, product.port, target) as client:
                    queued = wait_for_intercepts(product, 1)
                    item = queued["queued"][0]
                    self.assertEqual(item["phase"], "request")
                    self.assertTrue(item["target"].isascii())
                    self.assertLessEqual(len(item["target"].encode("utf-8")), 512)
                    for secret in (TOKEN, APP_SECRET, QUERY_SECRET):
                        self.assertNotIn(secret, json.dumps(queued))
                    self.assertEqual(origin.accepted_connections("http"), 0)
                    self.assertEqual(product.command(
                        f"INTERCEPT DROP {item['id']}", "intercept-action")["affected"], 1)
                    client.settimeout(1)
                    try:
                        closed = client.recv(1)
                    except socket.timeout:
                        self.fail("dropped capture-excluded client remained open")
                    except OSError:
                        closed = b""
                    self.assertEqual(closed, b"")
                wait_for_idle(product)
                self.assertEqual(origin.accepted_connections("http"), 0)
                self.assertEqual(product.command("STATUS", "status")["capture_excluded"], 1)
                self.assertEqual(product.command("HISTORY", "history")["admitted"], 0)

    def test_queue_list_utf8_boundary_inspected_origin_form(self):
        with product_directory() as root, \
                fixture.OriginFixture("intercept-utf8-https-A",
                                      "inspection_origin_valid") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            public_ca = root / "public-local-ca.crt"
            origin_ca = fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"]
            scope_file = private_scope_file(root, (
                f"omit-long capture request exclude localhost {origin.port('https')} * GET * *",
                f"pause-long intercept request include localhost {origin.port('https')} * GET * *",
            ))
            with ProductProxy(root / "project.db", token_file, origin,
                              root / "installation-ca", public_ca, origin_ca,
                              scope_file) as product:
                product.command("INTERCEPT ON", "intercept-action")
                authority = f"localhost:{origin.port('https')}".encode("ascii")

                def send_inner(tls: ssl.SSLSocket, target: bytes) -> None:
                    tls.sendall(b"GET " + target + b" HTTP/1.1\r\nHost: " + authority +
                                b"\r\nCookie: " + APP_SECRET.encode("ascii") +
                                b"\r\nConnection: close\r\n\r\n")

                connection, status = inspection_connect(product.port, origin.port("https"))
                self.assertEqual(status, 200)
                with connection, strict_client_context(public_ca).wrap_socket(
                        connection, server_hostname="localhost") as tls:
                    raw_target = (b"/" + b"a" * 510 + "é".encode("utf-8") +
                                  b"?key=" + QUERY_SECRET.encode("ascii"))
                    self.assertEqual(raw_target[511:513], "é".encode("utf-8"))
                    send_inner(tls, raw_target)
                    queued = wait_for_intercepts(product, 1)
                    item = queued["queued"][0]
                    self.assertEqual(item["phase"], "request")
                    self.assertTrue(item["target"].isascii())
                    self.assertLessEqual(len(item["target"].encode("utf-8")), 512)
                    for secret in (TOKEN, APP_SECRET, QUERY_SECRET):
                        self.assertNotIn(secret, json.dumps(queued))
                    # CONNECT verifies and dials the origin first; the inner
                    # application request must remain withheld while paused.
                    self.assertEqual(origin.accepted_connections("https"), 1)
                    self.assertEqual(origin.server_names(), ("localhost",))
                    self.assertEqual(origin.transcript.snapshot(), ())
                    self.assertEqual(product.command(
                        f"INTERCEPT DROP {item['id']}", "intercept-action")["affected"], 1)
                wait_for_idle(product)
                self.assertEqual(origin.transcript.snapshot(), ())
                self.assertEqual(product.command("HISTORY", "history")["admitted"], 0)

    def test_queue_limit_off_transition_and_stale_generation_id(self):
        with product_directory() as root, fixture.OriginFixture("intercept-controls-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope_file = private_scope_file(root, (
                f"pause-all intercept request include 127.0.0.1 {origin.port('http')} * GET * *",
            ))
            with ProductProxy(root / "project.db", token_file, origin,
                              scope_file=scope_file, intercept_queue_limit=2) as product:
                self.assertEqual(product.command("INTERCEPT ON", "intercept-action")["action"],
                                 "on")
                with raw_authorized_http_request(origin, product.port, "/ok") as first, \
                        raw_authorized_http_request(origin, product.port, "/binary") as second:
                    queued = wait_for_intercepts(product, 2)
                    old_id = self.item_for(queued, "/ok")["id"]
                    self.assertEqual(queued["queue_limit"], 2)
                    with raw_authorized_http_request(origin, product.port, "/cookie") as overflow:
                        # The third send returns before the worker accepts and
                        # finishes the saturated-queue decision. History may
                        # expose its initial in_flight row first.
                        deadline = time.monotonic() + fixture.SOCKET_TIMEOUT * 2
                        while time.monotonic() < deadline:
                            live = product.command("HISTORY", "history")
                            overflow_rows = [row for row in live["rows"]
                                             if request_path(row["original_request"]["target"])
                                             == "/cookie"]
                            if overflow_rows:
                                self.assertEqual(len(overflow_rows), 1)
                                outcome = overflow_rows[0]["outcome"]
                                if outcome == "dropped":
                                    break
                                self.assertEqual(outcome, "in_flight")
                            time.sleep(0.02)
                        else:
                            self.fail("queue overflow did not record a dropped request")
                        # This worker-serialized read follows the terminal
                        # history row and fences the client close operation.
                        remaining = product.command("INTERCEPT LIST", "intercept")
                        self.assertTrue(remaining["available"])
                        self.assertEqual(len(remaining["queued"]), 2)
                        self.assertEqual({item["id"] for item in remaining["queued"]},
                                         {item["id"] for item in queued["queued"]})
                        overflow.settimeout(fixture.SOCKET_TIMEOUT)
                        try:
                            failed_closed = overflow.recv(1)
                        except socket.timeout:
                            self.fail("queue overflow left a client waiting")
                        except OSError:
                            failed_closed = b""
                        self.assertEqual(failed_closed, b"")
                    self.assertEqual(product.command("STATUS", "status")["active"], 2)
                    self.assertEqual(origin.accepted_connections("http"), 0)
                    off = product.command("INTERCEPT OFF", "intercept-action")
                    self.assertEqual((off["action"], off["affected"]), ("off", 2))
                    self.assertFalse(wait_for_intercepts(product, 0)["enabled"])
                    self.assertEqual(origin.accepted_connections("http"), 0)
                    for pending_client in (first, second):
                        pending_client.settimeout(1)
                        try:
                            closed = pending_client.recv(1)
                        except socket.timeout:
                            self.fail("intercept OFF left a client waiting")
                        except OSError:
                            closed = b""
                        self.assertEqual(closed, b"")
                wait_for_idle(product)
                self.assertEqual(authorized_http_request(origin, product.port,
                                                         "/missing")[0], 404)
                self.assertEqual(origin.accepted_connections("http"), 1)
                wait_for_idle(product)
                live = product.command("HISTORY", "history")
                outcomes = {request_path(row["original_request"]["target"]): row["outcome"]
                            for row in live["rows"]}
                self.assertEqual(outcomes["/ok"], "dropped")
                self.assertEqual(outcomes["/binary"], "dropped")
                self.assertEqual(outcomes["/cookie"], "dropped")
                self.assertEqual(outcomes["/missing"], "complete")
                self.assertNotIn("in_flight", outcomes.values())
                previous_generation = product.command("STATUS", "status")["generation"]
                product.command("STOP", "stopped")
                restarted = product.command("START", "ready")
                self.assertGreater(restarted["generation"], previous_generation)
                product.command("INTERCEPT ON", "intercept-action")
                with raw_authorized_http_request(origin, product.port, "/ok") as current:
                    new_id = self.item_for(wait_for_intercepts(product, 1), "/ok")["id"]
                    self.assertNotEqual(new_id, old_id)
                    rejected = product.command(f"INTERCEPT FORWARD {old_id}", "error")
                    self.assertIn(rejected["reason"], ("intercept-stale-generation",
                                                          "intercept-not-found"))
                    self.assertEqual(self.item_for(wait_for_intercepts(product, 1),
                                                   "/ok")["id"], new_id)
                    self.assertEqual(product.command(
                        f"INTERCEPT DROP {new_id}", "intercept-action")["affected"], 1)
                    current.settimeout(1)
                    try:
                        closed = current.recv(1)
                    except socket.timeout:
                        self.fail("dropped restarted client remained open")
                    except OSError:
                        closed = b""
                    self.assertEqual(closed, b"")
                self.assertEqual(wait_for_intercepts(product, 0)["queued"], [])
                wait_for_idle(product)

    def test_timeout_and_disconnection_cancel_without_orphans(self):
        with product_directory() as root, fixture.OriginFixture("intercept-cancel-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            scope_file = private_scope_file(root, (
                f"pause-all intercept request include 127.0.0.1 {origin.port('http')} * GET * *",
            ))
            with ProductProxy(root / "project.db", token_file, origin,
                              scope_file=scope_file, intercept_queue_limit=2,
                              intercept_timeout_ms=750) as product:
                product.command("INTERCEPT ON", "intercept-action")
                with raw_authorized_http_request(origin, product.port, "/ok"):
                    timed = wait_for_intercepts(product, 1)
                    self.assertEqual(timed["timeout_ms"], 750)
                    self.assertEqual(wait_for_intercepts(product, 0)["queued"], [])
                with raw_authorized_http_request(origin, product.port, "/binary") as leaving:
                    wait_for_intercepts(product, 1)
                    leaving.close()
                    self.assertEqual(wait_for_intercepts(product, 0)["queued"], [])
                wait_for_idle(product)
                self.assertEqual(origin.accepted_connections("http"), 0)
                outcomes = {request_path(row["original_request"]["target"]): row["outcome"]
                            for row in product.command("HISTORY", "history")["rows"]}
                self.assertEqual(outcomes, {"/ok": "cancelled", "/binary": "cancelled"})

                previous_generation = product.command("STATUS", "status")["generation"]
                with raw_authorized_http_request(origin, product.port, "/cookie") as pending:
                    self.item_for(wait_for_intercepts(product, 1), "/cookie")
                    stopped = product.command("STOP", "stopped")
                    self.assertEqual((stopped["state"], stopped["active"]), ("stopped", 0))
                    after_stop = product.command("INTERCEPT LIST", "intercept")
                    self.assertFalse(after_stop["available"])
                    self.assertEqual(after_stop["queued"], [])
                    pending.settimeout(1)
                    try:
                        closed = pending.recv(1)
                    except socket.timeout:
                        self.fail("STOP left the paused client waiting")
                    except OSError:
                        closed = b""
                    self.assertEqual(closed, b"")
                fixture.assert_ports_released((product.port,))
                after_stop_history = product.command("HISTORY", "history")["rows"]
                stopped_row = next(row for row in after_stop_history
                                   if request_path(row["original_request"]["target"]) ==
                                   "/cookie")
                self.assertEqual(stopped_row["outcome"], "cancelled")
                self.assertGreater(product.command("START", "ready")["generation"],
                                   previous_generation)
                product.command("INTERCEPT ON", "intercept-action")
                with ThreadPoolExecutor(max_workers=1) as clients:
                    current = clients.submit(authorized_http_request, origin, product.port,
                                             "/missing")
                    item = self.item_for(wait_for_intercepts(product, 1), "/missing")
                    product.command(f"INTERCEPT FORWARD {item['id']}", "intercept-action")
                    self.assertEqual(current.result(timeout=fixture.SOCKET_TIMEOUT)[0], 404)
                wait_for_idle(product)

    def test_verified_https_response_interception(self):
        with product_directory() as root, \
                fixture.OriginFixture("intercept-https-A",
                                      "inspection_origin_valid") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            public_ca = root / "public-local-ca.crt"
            origin_ca = fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"]
            scope_file = private_scope_file(root, (
                f"pause-https intercept response include localhost {origin.port('https')} /ok GET 200 text/plain",
            ))
            with ProductProxy(root / "project.db", token_file, origin,
                              root / "installation-ca", public_ca, origin_ca,
                              scope_file) as product:
                product.command("INTERCEPT ON", "intercept-action")
                with ThreadPoolExecutor(max_workers=1) as clients:
                    request = clients.submit(inspected_request, product.port,
                                             origin.port("https"), public_ca, "GET", "/ok")
                    queued = wait_for_intercepts(product, 1)
                    item = self.item_for(queued, "/ok")
                    self.assertEqual((item["phase"], item["status"]), ("response", 200))
                    self.assertEqual(origin.server_names(), ("localhost",))
                    self.assertEqual(len(origin.transcript.snapshot()), 1)
                    self.assertEqual(product.command(
                        f"INTERCEPT FORWARD {item['id']}", "intercept-action")["affected"], 1)
                    self.assertEqual(request.result(timeout=fixture.SOCKET_TIMEOUT), (200, b"OK"))
                wait_for_idle(product)
                status = product.command("STATUS", "status")
                self.assertEqual((status["origin_tls_verification_failures"],
                                  status["client_tls_handshake_failures"]), (0, 0))
                live = product.command("HISTORY", "history")["rows"]
                self.assertEqual(len(live), 1)
                self.assertEqual((live[0]["scheme"], live[0]["outcome"],
                                  live[0]["received_response"]["status"],
                                  live[0]["delivered_response"]["status"]),
                                 ("https", "complete", 200, 200))


class ProductUpstreamTests(unittest.TestCase):
    """Real authorized client -> MAPP -> owned upstream -> owned origin."""

    def test_direct_route_and_explicit_http_host_pin(self):
        with product_directory() as root, fixture.OriginFixture("upstream-direct-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            port = origin.port("http")
            with upstream.UpstreamFixture(
                    "http-connect", {(fixture.HOST, port): (fixture.HOST, port)}) as relay:
                policy = private_upstream_file(root, "upstream-direct.txt", (
                    f"http-host Direct.Example.Test {port} 127.0.0.1",
                    f"http-host Owned.Example.Test {port} 127.0.0.1",
                    f"route 127.0.0.1 {port} Direct.Example.Test direct * * * *",
                    f"route 127.0.0.1 {port} Owned.Example.Test http-connect "
                    f"127.0.0.1 {relay.port} * *",
                ))
                with ProductProxy(root / "project.db", token_file, origin,
                                  upstream_file=policy) as product:
                    self.assertTrue(product.command("STATUS", "status")["upstream_configured"])
                    self.assertEqual(authorized_named_http_request(
                        product.port, "direct.example.test", port, "/binary"),
                        (200, b"\x00\xffOK"))
                    self.assertEqual(relay.accepted_connections(), 0)
                    started = time.monotonic()
                    try:
                        routed = authorized_named_http_request(
                            product.port, "owned.example.test", port,
                            "/ok?key=" + QUERY_SECRET)
                    except TimeoutError:
                        # A failure report names only the path, never its query marker.
                        report_proxy_response_timeout(
                            product, origin, "http", "GET", "/ok", started, relay)
                        raise
                    self.assertEqual(routed, (200, b"OK"))
                    wait_for_idle(product)
                    # A default-direct fallback would leave this at zero:
                    # the mixed-case logical host must select the proxy route.
                    self.assertEqual(relay.accepted_connections(), 1)
                    self.assertEqual(relay.dial_attempts(), 1)
                    self.assertEqual(origin.accepted_connections("http"), 2)
                    request = origin.transcript.snapshot()[1]
                    self.assertEqual(request.request_line, b"GET /ok?key=" +
                                     QUERY_SECRET.encode("ascii") + b" HTTP/1.1\r\n")
                    self.assertIn(("Host", f"owned.example.test:{port}"), request.headers)
                    live = product.command("HISTORY", "history")
                    self.assertEqual(len(live["rows"]), 2)
                    for row in live["rows"]:
                        self.assertEqual((row["destination"], row["outcome"],
                                          row["received_response"]["status"],
                                          row["delivered_response"]["status"]),
                                         (f"127.0.0.1:{port}", "complete", 200, 200))
                    self.assertNotIn(QUERY_SECRET, json.dumps(live))
                    self.assertEqual(authorized_named_http_request(
                        product.port, "unlisted.example.test", port, "/ok")[0], 403)
                    wait_for_idle(product)
                    self.assertEqual(origin.accepted_connections("http"), 2)
                    self.assertEqual(relay.accepted_connections(), 1)
                    self.assertEqual(product.command("HISTORY", "history")["admitted"], 2)
                    stopped = product.command("STOP", "stopped")
                    self.assertEqual((stopped["state"], stopped["active"]), ("stopped", 0))
                    fixture.assert_ports_released((product.port,))

    def test_http_connect_and_socks5_relay_without_upstream_credential(self):
        for mode in ("http-connect", "socks5"):
            with self.subTest(mode=mode), product_directory() as root, \
                    fixture.OriginFixture(f"upstream-open-{mode}-A") as origin:
                token_file = root / "bearer-token.txt"
                token_file.write_text(TOKEN, encoding="ascii")
                secure_token_file(token_file)
                port = origin.port("http")
                with upstream.UpstreamFixture(
                        mode, {(fixture.HOST, port): (fixture.HOST, port)}) as relay:
                    policy = private_upstream_file(root, "upstream-open.txt", (
                        f"route 127.0.0.1 {port} * {mode} 127.0.0.1 {relay.port} * *",
                        "timeout 3000 3000",
                    ))
                    with ProductProxy(root / "project.db", token_file, origin,
                                      upstream_file=policy) as product:
                        started = time.monotonic()
                        try:
                            routed = authorized_http_request(
                                origin, product.port, "/binary")
                        except TimeoutError:
                            report_proxy_response_timeout(
                                product, origin, "http", "GET", "/binary", started, relay)
                            raise
                        self.assertEqual(routed[::2], (200, b"\x00\xffOK"))
                        wait_for_idle(product)
                        self.assertEqual(relay.accepted_connections(), 1)
                        self.assertEqual(relay.dial_attempts(), 1)
                        self.assertEqual(origin.accepted_connections("http"), 1)
                        self.assertEqual(relay.transcript.snapshot(), (
                            upstream.UpstreamAttempt(mode, fixture.HOST, port, True, True,
                                                     None, (fixture.HOST, port)),))
                        rows = product.command("HISTORY", "history")["rows"]
                        self.assertEqual(len(rows), 1)
                        self.assertEqual((rows[0]["outcome"],
                                          rows[0]["received_response"]["status"],
                                          rows[0]["delivered_response"]["status"]),
                                         ("complete", 200, 200))

    @unittest.skipIf(sys.platform == "darwin",
                     "macOS credential adapter pending PingPlus")
    def test_authenticated_http_connect_and_socks5_relay_and_denial(self):
        for mode in ("http-connect", "socks5"):
            with self.subTest(mode=mode), product_directory() as root, \
                    fixture.OriginFixture(f"upstream-{mode}-A") as origin:
                token_file = root / "bearer-token.txt"
                token_file.write_text(TOKEN, encoding="ascii")
                secure_token_file(token_file)
                project = root / "project.db"
                # Provision against a real project ID before the route loads.
                with ProductProxy(project, token_file, origin):
                    pass
                port = origin.port("http")
                username, password = "fixture-user", "fixture-upstream-secret"
                encoded_secret = base64.b64encode(
                    f"{username}:{password}".encode("ascii")).decode("ascii")
                with upstream.UpstreamFixture(
                        mode, {(fixture.HOST, port): (fixture.HOST, port)},
                        username=username, password=password) as relay:
                    policy = private_upstream_file(root, "upstream-routed.txt", (
                        f"route 127.0.0.1 {port} * {mode} 127.0.0.1 {relay.port} upstream-auth *",
                        "timeout 3000 3000",
                    ))
                    scope_file = private_scope_file(root, (
                        f"deny-cookie route request exclude 127.0.0.1 {port} /cookie GET * *",
                    ))
                    with stored_upstream_credential(
                            root, project, "upstream-auth", username, password) as erase_upstream:
                        with ProductProxy(project, token_file, origin, scope_file=scope_file,
                                          upstream_file=policy) as product:
                            def checked_request(path):
                                started = time.monotonic()
                                try:
                                    return authorized_http_request(origin, product.port, path)
                                except TimeoutError:
                                    report_proxy_response_timeout(
                                        product, origin, "http", "GET", path, started, relay)
                                    raise

                            self.assertTrue(product.command("STATUS", "status")[
                                "upstream_configured"])
                            self.assertEqual(fixture.request_via_proxy_once(
                                origin, "http", product.port, "GET", "/ok")[0], 407)
                            self.assertEqual(relay.accepted_connections(), 0)
                            self.assertEqual(origin.accepted_connections("http"), 0)
                            self.assertEqual(checked_request("/cookie")[0], 403)
                            self.assertEqual(relay.accepted_connections(), 0)
                            self.assertEqual(origin.accepted_connections("http"), 0)
                            self.assertEqual(checked_request("/binary")[::2],
                                (200, b"\x00\xffOK"))
                            self.assertEqual(checked_request("/ok")[::2], (200, b"OK"))
                            wait_for_idle(product)
                            self.assertEqual(relay.accepted_connections(), 2)
                            self.assertEqual(relay.dial_attempts(), 2)
                            self.assertEqual(origin.accepted_connections("http"), 2)
                            delivery = product.command("STATUS", "status")
                            self.assertEqual((delivery["response_header_writes_started"],
                                              delivery["response_header_writes_completed"],
                                              delivery["response_header_writes_failed"]),
                                             (2, 2, 0))
                            self.assertEqual([attempt.target_port for attempt in
                                              relay.transcript.snapshot()], [port, port])
                            self.assertTrue(all(attempt.auth_ok and attempt.connected and
                                                attempt.denial is None for attempt in
                                                relay.transcript.snapshot()))
                            live = product.command("HISTORY", "history")
                            self.assertEqual([row["received_response"]["status"]
                                              for row in live["rows"]], [200, 200])
                            self.assertTrue(all(row["outcome"] == "complete" and
                                                row["delivered_response"]["status"] == 200
                                                for row in live["rows"]))
                            private = "\n".join(product.output)
                            self.assertNotIn(password, private)
                            self.assertNotIn(encoded_secret, private)
                            self.assertNotIn("Proxy-Authorization", private)
                            self.assertNotIn(password.encode("ascii"), project.read_bytes())
                            self.assertNotIn(encoded_secret.encode("ascii"), project.read_bytes())
                            product.command("STOP", "stopped")
                            restarted = product.command("START", "ready")
                            self.assertEqual(restarted["state"], "running")
                            self.assertEqual(checked_request("/missing")[::2],
                                (404, b"NOT FOUND"))
                            wait_for_idle(product)
                            self.assertEqual(relay.dial_attempts(), 3)
                        self.assertNotIn(password, "\n".join(product.output) +
                                         product.stderr)
                        self.assertNotIn(encoded_secret, "\n".join(product.output) +
                                         product.stderr)
                        # The same opaque reference in another project must
                        # not read project A's OS credential.
                        other_project = root / "other-project.db"
                        with ProductProxy(other_project, token_file, origin):
                            pass
                        prior_origin = origin.accepted_connections("http")
                        prior_relay = relay.accepted_connections()
                        with ProductProxy(other_project, token_file, origin,
                                          upstream_file=policy) as other:
                            self.assertEqual(authorized_http_request(
                                origin, other.port, "/ok")[0], 502)
                            wait_for_idle(other)
                            self.assertEqual(other.command("STATUS", "status")[
                                "last_upstream_error"], "credential_unavailable")
                            self.assertEqual(relay.accepted_connections(), prior_relay)
                            self.assertEqual(relay.dial_attempts(), 3)
                            self.assertEqual(origin.accepted_connections("http"), prior_origin)
                            rows = other.command("HISTORY", "history")["rows"]
                            self.assertEqual(len(rows), 1)
                            self.assertIsNone(rows[0]["received_response"])
                            self.assertEqual(rows[0]["delivered_response"]["status"], 502)
                            self.assertNotIn(password.encode("ascii"),
                                             other_project.read_bytes())
                            self.assertNotIn(encoded_secret.encode("ascii"),
                                             other_project.read_bytes())
                        self.assertNotIn(password, "\n".join(other.output) + other.stderr)
                        self.assertNotIn(encoded_secret, "\n".join(other.output) +
                                         other.stderr)
                        # Revoke while the project A listener is still active.
                        # The next request must consult the platform store
                        # again and fail without opening an upstream socket.
                        prior_origin = origin.accepted_connections("http")
                        prior_relay = relay.accepted_connections()
                        with ProductProxy(project, token_file, origin,
                                          upstream_file=policy) as live_revocation:
                            erase_upstream()
                            self.assertEqual(authorized_http_request(
                                origin, live_revocation.port, "/ok")[0], 502)
                            wait_for_idle(live_revocation)
                            self.assertEqual(live_revocation.command("STATUS", "status")[
                                "last_upstream_error"], "credential_unavailable")
                            self.assertEqual(relay.accepted_connections(), prior_relay)
                            self.assertEqual(relay.dial_attempts(), 3)
                            self.assertEqual(origin.accepted_connections("http"), prior_origin)
                            generation = live_revocation.command(
                                "STATUS", "status")["generation"]
                            current_rows = [row for row in live_revocation.command(
                                "HISTORY", "history")["rows"]
                                if row["generation"] == generation]
                            self.assertEqual(len(current_rows), 1)
                            self.assertIsNone(current_rows[0]["received_response"])
                            self.assertEqual(current_rows[0]["delivered_response"]["status"], 502)
                            self.assertNotIn(password.encode("ascii"), project.read_bytes())
                            self.assertNotIn(encoded_secret.encode("ascii"), project.read_bytes())
                        self.assertNotIn(password, "\n".join(live_revocation.output) +
                                         live_revocation.stderr)
                        self.assertNotIn(encoded_secret,
                                         "\n".join(live_revocation.output) +
                                         live_revocation.stderr)
                    # Erasing the project A key must fail closed before an
                    # upstream TCP connection, even though the route remains.
                    prior_origin = origin.accepted_connections("http")
                    prior_relay = relay.accepted_connections()
                    with ProductProxy(project, token_file, origin,
                                      upstream_file=policy) as revoked:
                        self.assertEqual(authorized_http_request(
                            origin, revoked.port, "/ok")[0], 502)
                        wait_for_idle(revoked)
                        self.assertEqual(revoked.command("STATUS", "status")[
                            "last_upstream_error"], "credential_unavailable")
                        self.assertEqual(relay.accepted_connections(), prior_relay)
                        self.assertEqual(relay.dial_attempts(), 3)
                        self.assertEqual(origin.accepted_connections("http"), prior_origin)
                        generation = revoked.command("STATUS", "status")["generation"]
                        current_rows = [row for row in revoked.command(
                            "HISTORY", "history")["rows"] if row["generation"] == generation]
                        self.assertEqual(len(current_rows), 1)
                        self.assertIsNone(current_rows[0]["received_response"])
                        self.assertEqual(current_rows[0]["delivered_response"]["status"], 502)
                        self.assertNotIn(password.encode("ascii"), project.read_bytes())
                        self.assertNotIn(encoded_secret.encode("ascii"), project.read_bytes())
                    self.assertNotIn(password, "\n".join(revoked.output) +
                                     revoked.stderr)
                    self.assertNotIn(encoded_secret, "\n".join(revoked.output) +
                                     revoked.stderr)
                    # Wrong stored upstream credentials must fail the actual
                    # product request without delivering application bytes.
                    with stored_upstream_credential(
                            root, project, "upstream-auth", username, "wrong-secret"):
                        wrong_encoded = base64.b64encode(
                            f"{username}:wrong-secret".encode("ascii")).decode("ascii")
                        prior_origin = origin.accepted_connections("http")
                        prior_relay = relay.accepted_connections()
                        with ProductProxy(project, token_file, origin,
                                          upstream_file=policy) as product:
                            self.assertEqual(authorized_http_request(
                                origin, product.port, "/ok")[0], 502)
                            wait_for_idle(product)
                            self.assertEqual(product.command("STATUS", "status")[
                                "last_upstream_error"], "authentication_failed")
                            self.assertEqual(relay.accepted_connections(), prior_relay + 1)
                            self.assertEqual(relay.dial_attempts(), 3)
                            self.assertEqual(origin.accepted_connections("http"), prior_origin)
                            rejected = relay.transcript.snapshot()[-1]
                            # SOCKS5 checks credentials before it receives a
                            # destination request; HTTP CONNECT sends both.
                            denied_target = ((fixture.HOST, port) if mode == "http-connect"
                                             else (None, None))
                            self.assertEqual((rejected.target_host, rejected.target_port,
                                              rejected.auth_ok, rejected.connected,
                                              rejected.denial),
                                             (*denied_target, False, False, "authentication"))
                            history = product.command("HISTORY", "history")
                            generation = product.command("STATUS", "status")["generation"]
                            current_rows = [row for row in history["rows"]
                                            if row["generation"] == generation]
                            self.assertEqual(len(current_rows), 1)
                            self.assertIsNone(current_rows[0]["received_response"])
                            self.assertEqual(current_rows[0]["delivered_response"]["status"], 502)
                            self.assertNotIn(b"wrong-secret", project.read_bytes())
                            self.assertNotIn(wrong_encoded.encode("ascii"),
                                             project.read_bytes())
                        self.assertNotIn("wrong-secret", "\n".join(product.output) +
                                         product.stderr)
                        self.assertNotIn(wrong_encoded, "\n".join(product.output) +
                                         product.stderr)

    def test_upstream_loop_configuration_rejected_before_origin_dial(self):
        with product_directory() as root, fixture.OriginFixture("upstream-loop-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            port = origin.port("http")
            policy = private_upstream_file(root, "upstream-loop.txt", (
                f"route 127.0.0.1 {port} * http-connect 127.0.0.1 {port} * *",
            ))
            result = subprocess.run(
                [MAPP, "proxy", "serve", "--project", str(root / "project.db"),
                 "--bearer-file", str(token_file), "--http-origin", str(port),
                 "--upstream-file", str(policy)],
                input="", text=True, capture_output=True,
                timeout=fixture.SOCKET_TIMEOUT * 3)
            self.assertEqual(result.returncode, 3, result.stderr)
            self.assertEqual(result.stdout, "")
            self.assertIn("Proxy upstream loop is denied.", result.stderr)
            self.assertEqual(origin.accepted_connections("http"), 0)

    def test_http_host_alias_cannot_expand_authorized_origin_ports(self):
        with product_directory() as root, fixture.OriginFixture(
                "upstream-alias-deny-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            allowed_port = origin.port("http")
            other_owned_port = origin.port("https")
            policy = private_upstream_file(root, "upstream-alias-deny.txt", (
                f"route 127.0.0.1 {allowed_port} * direct * * * *",
                f"http-host Extra.Example.Test {other_owned_port} 127.0.0.1",
            ))
            result = subprocess.run(
                [MAPP, "proxy", "serve", "--project", str(root / "project.db"),
                 "--bearer-file", str(token_file), "--http-origin", str(allowed_port),
                 "--upstream-file", str(policy)],
                input="", text=True, capture_output=True,
                timeout=fixture.SOCKET_TIMEOUT * 3)
            self.assertEqual(result.returncode, 3, result.stderr)
            self.assertEqual(result.stdout, "")
            self.assertEqual(origin.accepted_connections("http"), 0)
            self.assertEqual(origin.accepted_connections("https"), 0)

    def test_stop_cancels_pending_upstream_handshake_without_origin_bytes(self):
        for mode in ("http-connect", "socks5"):
            with self.subTest(mode=mode), product_directory() as root, \
                    fixture.OriginFixture(f"upstream-cancel-{mode}-A") as origin:
                token_file = root / "bearer-token.txt"
                token_file.write_text(TOKEN, encoding="ascii")
                secure_token_file(token_file)
                port = origin.port("http")
                with upstream.UpstreamFixture(
                        mode, {(fixture.HOST, port): (fixture.HOST, port)},
                        stall_handshake=True) as relay:
                    policy = private_upstream_file(root, "upstream-cancel.txt", (
                        f"route 127.0.0.1 {port} * {mode} 127.0.0.1 {relay.port} * *",
                        "timeout 3000 10000",
                    ))
                    with ProductProxy(root / "project.db", token_file, origin,
                                      upstream_file=policy) as product:
                        listener_port = product.port
                        with ThreadPoolExecutor(max_workers=1) as clients:
                            waiting = clients.submit(
                                authorized_http_request, origin, listener_port, "/ok")
                            self.assertTrue(
                                relay.handshake_reached.wait(fixture.SOCKET_TIMEOUT * 2),
                                "owned upstream handshake was never reached")
                            self.assertEqual(relay.dial_attempts(), 0)
                            self.assertEqual(origin.accepted_connections("http"), 0)
                            self.assertEqual(origin.transcript.snapshot(), ())
                            stopped = product.command("STOP", "stopped")
                            self.assertEqual((stopped["state"], stopped["active"]),
                                             ("stopped", 0))
                            self.assertTrue(
                                relay.handshake_cancelled.wait(fixture.SOCKET_TIMEOUT),
                                "STOP did not close the pending upstream socket")
                            try:
                                answer = waiting.result(timeout=fixture.SOCKET_TIMEOUT * 2)
                            except socket.timeout as error:
                                self.fail(f"stopped client waited until timeout: {error}")
                            except (OSError, http.client.HTTPException):
                                pass
                            else:
                                self.fail(f"stopped client received a response: {answer!r}")
                        fixture.assert_ports_released((listener_port,))
                        self.assertEqual(relay.dial_attempts(), 0)
                        self.assertEqual(relay.premature_application_bytes(), 0)
                        self.assertEqual(origin.accepted_connections("http"), 0)
                        self.assertEqual(origin.transcript.snapshot(), ())
                        attempts = relay.transcript.snapshot()
                        self.assertEqual(len(attempts), 1)
                        self.assertEqual((attempts[0].target_host,
                                          attempts[0].target_port, attempts[0].auth_ok,
                                          attempts[0].connected, attempts[0].denial),
                                         (fixture.HOST, port, True, False,
                                          "cancelled-handshake"))
                        rows = product.command("HISTORY", "history")["rows"]
                        self.assertEqual(len(rows), 1)
                        self.assertEqual(rows[0]["outcome"], "incomplete")
                        self.assertIsNone(rows[0]["received_response"])
                        self.assertIsNone(rows[0]["delivered_response"])

    def test_upstream_handshake_timeout_outlives_listener_idle_limit(self):
        with product_directory() as root, fixture.OriginFixture(
                "upstream-timeout-A") as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            port = origin.port("http")
            with upstream.UpstreamFixture(
                    "http-connect", {(fixture.HOST, port): (fixture.HOST, port)},
                    stall_handshake=True) as relay:
                policy = private_upstream_file(root, "upstream-timeout.txt", (
                    f"route 127.0.0.1 {port} * http-connect "
                    f"127.0.0.1 {relay.port} * *",
                    "timeout 3000 6500",
                ))
                with ProductProxy(root / "project.db", token_file, origin,
                                  upstream_file=policy) as product:
                    started = time.monotonic()
                    with raw_authorized_http_request(
                            origin, product.port, "/ok") as client:
                        client.settimeout(fixture.SOCKET_TIMEOUT * 3)
                        self.assertTrue(
                            relay.handshake_reached.wait(fixture.SOCKET_TIMEOUT * 2),
                            "owned upstream handshake was never reached")
                        response = http.client.HTTPResponse(client)
                        response.begin()
                        self.assertEqual((response.status, response.read()),
                                         (504, b"MAPP proxy request rejected\n"))
                        response.close()
                    elapsed = time.monotonic() - started
                    # A premature five-second listener idle expiry would close
                    # the socket without the configured 6.5-second 504.
                    self.assertGreaterEqual(elapsed, 5.25)
                    self.assertLess(elapsed, 12.0)
                    self.assertTrue(
                        relay.handshake_cancelled.wait(fixture.SOCKET_TIMEOUT),
                        "timed-out handshake socket stayed open")
                    wait_for_idle(product)
                    self.assertEqual(product.command("STATUS", "status")[
                        "last_upstream_error"], "timeout")
                    self.assertEqual(relay.dial_attempts(), 0)
                    self.assertEqual(relay.premature_application_bytes(), 0)
                    self.assertEqual(origin.accepted_connections("http"), 0)
                    self.assertEqual(origin.transcript.snapshot(), ())
                    rows = product.command("HISTORY", "history")["rows"]
                    self.assertEqual(len(rows), 1)
                    self.assertEqual(rows[0]["outcome"], "incomplete")
                    self.assertIsNone(rows[0]["received_response"])
                    self.assertEqual(rows[0]["delivered_response"]["status"], 504)

    @unittest.skipIf(sys.platform == "darwin",
                     "macOS credential adapter pending PingPlus")
    def test_origin_client_identity_selection_with_verified_https(self):
        with product_directory() as root, fixture.OriginFixture(
                "upstream-mtls-A", "inspection_origin_valid",
                require_client_certificate=True) as origin:
            token_file = root / "bearer-token.txt"
            token_file.write_text(TOKEN, encoding="ascii")
            secure_token_file(token_file)
            project = root / "project.db"
            with ProductProxy(project, token_file, origin):
                pass
            port = origin.port("https")
            public_ca = root / "public-local-ca.crt"
            origin_ca = fixture.inspection_origin_roles()[
                "inspection_origin_valid"]["trust_certificate"]
            with upstream.UpstreamFixture(
                    "http-connect", {(fixture.HOST, port): (fixture.HOST, port)}) as relay:
                def policy(reference: str) -> Path:
                    return private_upstream_file(root, f"upstream-mtls-{reference}.txt", (
                        f"route 127.0.0.1 {port} localhost http-connect "
                        f"127.0.0.1 {relay.port} * {reference}",
                    ))

                missing = policy("missing-identity")
                with ProductProxy(project, token_file, origin, root / "installation-ca",
                                  public_ca, origin_ca, upstream_file=missing) as product:
                    connection, status = inspection_connect(product.port, port)
                    with connection:
                        self.assertEqual(status, 502)
                    wait_for_idle(product)
                    self.assertEqual(product.command("STATUS", "status")[
                        "last_upstream_error"], "identity_unavailable")
                    self.assertEqual(origin.accepted_client_certificates(), 0)
                    self.assertEqual(origin.transcript.snapshot(), ())

                incorrect = policy("wrong-identity")
                with stored_origin_identity(
                        root, project, "wrong-identity",
                        key_name="origin-inspection-valid-test.key"):
                    with ProductProxy(project, token_file, origin, root / "installation-ca",
                                      public_ca, origin_ca, upstream_file=incorrect) as product:
                        connection, status = inspection_connect(product.port, port)
                        with connection:
                            self.assertEqual(status, 502)
                        wait_for_idle(product)
                        self.assertEqual(product.command("STATUS", "status")[
                            "last_upstream_error"], "identity_invalid")
                        self.assertEqual(origin.accepted_client_certificates(), 0)
                        self.assertEqual(origin.transcript.snapshot(), ())

                valid = policy("client-identity")
                with stored_origin_identity(root, project, "client-identity"):
                    with ProductProxy(project, token_file, origin, root / "installation-ca",
                                      public_ca, origin_ca, upstream_file=valid) as product:
                        self.assertEqual(inspected_request(
                            product.port, port, public_ca, "GET", "/ok"), (200, b"OK"))
                        wait_for_idle(product)
                        self.assertEqual(origin.accepted_client_certificates(), 1)
                        self.assertEqual(len(origin.transcript.snapshot()), 1)
                        self.assertEqual(origin.server_names()[-1], "localhost")
                        rows = product.command("HISTORY", "history")["rows"]
                        self.assertEqual(len(rows), 1)
                        self.assertEqual((rows[0]["scheme"], rows[0]["outcome"],
                                          rows[0]["received_response"]["status"],
                                          rows[0]["delivered_response"]["status"]),
                                         ("https", "complete", 200, 200))
                        private = "\n".join(product.output)
                        self.assertNotIn("PRIVATE KEY", private)
                        self.assertNotIn(b"PRIVATE KEY", project.read_bytes())
                    self.assertNotIn("PRIVATE KEY", "\n".join(product.output) +
                                     product.stderr)
                self.assertEqual(relay.accepted_connections(), 3)
                self.assertEqual(relay.dial_attempts(), 3)
                self.assertTrue(all(row.connected and row.auth_ok and
                                    row.target_port == port for row in relay.transcript.snapshot()))


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit("usage: proxy-product-e2e.py [unittest selectors] <mapp executable>")
    MAPP = sys.argv.pop()
    unittest.main()
