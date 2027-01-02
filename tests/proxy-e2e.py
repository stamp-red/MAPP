"""Real MAP-178/179/181 loopback client -> MAPP -> owned origin acceptance.

The host executable links the product mapp_proxy library. This test never uses
the fixture's stub HeaderProbe and never treats an origin transcript as MAPP
live history. MAP-179 passthrough and MAP-181 HTTPS inspection are separate modes.
"""

from __future__ import annotations

import queue
import gzip
import http.client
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


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "fixtures" / "proxy-v1"))
import fixture  # noqa: E402


PROJECT_ID = "a" * 32
TEST_TOKEN = "0123456789abcdef" * 4  # Public synthetic test credential.
VALID_AUTH = (("Proxy-Authorization", "Bearer " + TEST_TOKEN),)
HOST_BINARY = ""


class ProductHost:
    """Own the real C++ listener in a separate process with bounded cleanup."""

    def __init__(self, origin_port: int, tls_port: Optional[int] = None, *,
                 inspect_port: Optional[int] = None,
                 origin_ca: Optional[Path] = None,
                 ca_store: Optional[Path] = None,
                 public_ca: Optional[Path] = None,
                 passthrough_port: Optional[int] = None, reduced=False,
                 ws_limits=False):
        args = [HOST_BINARY, str(origin_port)]
        if inspect_port is not None:
            if tls_port is not None or None in (origin_ca, ca_store, public_ca):
                raise ValueError("inspection needs explicit origin trust and CA test paths")
            args.extend(("ws-limits" if ws_limits else "limits" if reduced else "inspect",
                         str(inspect_port), str(origin_ca),
                         str(ca_store), str(public_ca)))
            if passthrough_port is not None:
                args.append(str(passthrough_port))
        elif tls_port is not None:
            args.append(str(tls_port))
        self.public_ca = public_ca
        self.process = subprocess.Popen(
            args, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
        self.lines = queue.Queue()
        self.reader = threading.Thread(target=self._read_lines, name="mapp-e2e-host-stdout",
                                       daemon=True)
        self.reader.start()
        try:
            ready = self._read("READY")
            parts = ready.split()
            if len(parts) != 4 or parts[1] != "running" or parts[2] != "0":
                raise AssertionError(f"unexpected MAPP start status: {ready}")
            self.port = int(parts[3])
            if not 1 <= self.port <= 65535:
                raise AssertionError(f"invalid effective proxy port: {ready}")
        except Exception:
            self.close()
            raise

    def _read_lines(self):
        assert self.process.stdout is not None
        for line in self.process.stdout:
            self.lines.put(line.rstrip("\r\n"))
        self.lines.put(None)

    def _read(self, expected: str) -> str:
        try:
            line = self.lines.get(timeout=fixture.SOCKET_TIMEOUT * 2)
        except queue.Empty as error:
            raise AssertionError(f"MAPP host did not report {expected} within timeout") from error
        if line is None:
            details = ""
            if self.process.poll() is not None and self.process.stderr is not None:
                details = self.process.stderr.read().strip()
            raise AssertionError(f"MAPP host exited before reporting {expected}; "
                                 f"exit={self.process.poll()}, stderr={details!r}")
        if not line.startswith(expected + " ") and line != expected:
            raise AssertionError(f"MAPP host reported {line!r}, expected {expected}")
        return line

    def command(self, command: str, expected: str) -> str:
        assert self.process.stdin is not None
        self.process.stdin.write(command + "\n")
        self.process.stdin.flush()
        return self._read(expected)

    def status(self) -> tuple[str, int, int]:
        parts = self.command("STATUS", "STATUS").split()
        if len(parts) != 4:
            raise AssertionError(f"invalid MAPP status: {parts}")
        return parts[1], int(parts[2]), int(parts[3])

    def tunnel_status(self) -> tuple[int, int, int, int]:
        parts = self.command("TUNNEL", "TUNNEL").split()
        if len(parts) != 5:
            raise AssertionError(f"invalid MAPP tunnel status: {parts}")
        return int(parts[1]), int(parts[2]), int(parts[3]), int(parts[4])

    def inspection_status(self) -> tuple[int, int, int, int, int, str]:
        parts = self.command("INSPECT", "INSPECT").split()
        if len(parts) != 7:
            raise AssertionError(f"invalid MAPP inspection status: {parts}")
        return (int(parts[1]), int(parts[2]), int(parts[3]),
                int(parts[4]), int(parts[5]), parts[6])

    def close(self):
        if self.process.poll() is None:
            try:
                self.command("QUIT", "EXIT")
                self.process.wait(timeout=fixture.SOCKET_TIMEOUT)
            except (AssertionError, BrokenPipeError, OSError, subprocess.TimeoutExpired):
                if self.process.poll() is None:
                    self.process.kill()
                self.process.wait(timeout=fixture.SOCKET_TIMEOUT)
        if self.process.stdin is not None:
            self.process.stdin.close()
        self.reader.join(timeout=fixture.SOCKET_TIMEOUT)
        if self.process.stdout is not None:
            self.process.stdout.close()
        if self.process.stderr is not None:
            self.process.stderr.close()

    def __enter__(self):
        return self

    def __exit__(self, _kind, _value, _traceback):
        self.close()


def wait_for_active(host: ProductHost, expected: int):
    deadline = time.monotonic() + fixture.SOCKET_TIMEOUT
    while time.monotonic() < deadline:
        state, count, port = host.status()
        if state == "running" and count == expected and port == host.port:
            return
        time.sleep(0.02)
    raise AssertionError(f"MAPP active count did not become {expected}; last={host.status()}")


def wait_for_inspection(host: ProductHost, active: int, *,
                        diagnostic: Optional[str] = None):
    deadline = time.monotonic() + fixture.SOCKET_TIMEOUT
    while time.monotonic() < deadline:
        result = host.inspection_status()
        if result[1] == active and (diagnostic is None or result[5] == diagnostic):
            return result
        time.sleep(0.02)
    raise AssertionError(f"inspection status did not settle: {host.inspection_status()}")


def inspection_client_context(public_ca: Path) -> ssl.SSLContext:
    """Trust only the public, per-installation MAPP CA in this test client."""
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.load_verify_locations(cafile=str(public_ca))
    assert context.check_hostname and context.verify_mode == ssl.CERT_REQUIRED
    return context


def read_raw_head(stream) -> tuple[int, list[tuple[str, str]]]:
    status_line = stream.readline(4096)
    if not status_line.startswith(b"HTTP/1.1 "):
        raise AssertionError(f"expected HTTP/1.1 response, received {status_line!r}")
    try:
        status = int(status_line.split(b" ", 2)[1])
    except (IndexError, ValueError) as error:
        raise AssertionError(f"invalid HTTP response status {status_line!r}") from error
    headers = []
    while True:
        line = stream.readline(8192)
        if line == b"\r\n":
            break
        if not line.endswith(b"\r\n") or b":" not in line:
            raise AssertionError(f"invalid HTTP response header {line!r}")
        name, value = line[:-2].split(b":", 1)
        headers.append((name.decode("latin-1"), value.strip().decode("latin-1")))
    return status, headers


def read_raw_response(stream) -> tuple[int, list[tuple[str, str]], bytes]:
    status, headers = read_raw_head(stream)
    lengths = [int(value) for name, value in headers if name.lower() == "content-length"]
    body = stream.read(lengths[0]) if lengths else b""
    return status, headers, body


def read_chunked_response(stream):
    status, headers = read_raw_head(stream)
    body = bytearray()
    trailers = []
    while True:
        size_line = stream.readline(128)
        if not size_line.endswith(b"\r\n"):
            raise AssertionError(f"invalid response chunk size {size_line!r}")
        try:
            size = int(size_line[:-2].split(b";", 1)[0], 16)
        except ValueError as error:
            raise AssertionError(f"invalid response chunk size {size_line!r}") from error
        if size > 65536 - len(body):
            raise AssertionError("response chunk exceeds fixture bound")
        if size == 0:
            while True:
                line = stream.readline(8192)
                if line == b"\r\n":
                    return status, headers, bytes(body), trailers
                if not line.endswith(b"\r\n") or b":" not in line:
                    raise AssertionError(f"invalid response trailer {line!r}")
                name, value = line[:-2].split(b":", 1)
                trailers.append((name.decode("latin-1"), value.strip().decode("latin-1")))
                if len(trailers) > 16:
                    raise AssertionError("too many response trailers")
        data = stream.read(size)
        if len(data) != size or stream.read(2) != b"\r\n":
            raise AssertionError("incomplete response chunk")
        body.extend(data)


def raw_status(proxy_port: int, request: bytes) -> int:
    with socket.create_connection((fixture.HOST, proxy_port),
                                  timeout=fixture.SOCKET_TIMEOUT) as connection:
        connection.settimeout(fixture.SOCKET_TIMEOUT)
        connection.sendall(request)
        with connection.makefile("rb") as stream:
            return read_raw_response(stream)[0]


def connect_head(proxy_port: int, authority: str, auth: Optional[str] = TEST_TOKEN,
                 host_header: Optional[str] = None, early_payload: bytes = b""):
    """Send a raw CONNECT and leave any tunneled bytes on the same socket."""
    connection = socket.create_connection((fixture.HOST, proxy_port),
                                          timeout=fixture.SOCKET_TIMEOUT)
    connection.settimeout(fixture.SOCKET_TIMEOUT)
    try:
        headers = [f"CONNECT {authority} HTTP/1.1", f"Host: {host_header or authority}"]
        if auth is not None:
            headers.append(f"Proxy-Authorization: Bearer {auth}")
        request = ("\r\n".join(headers) + "\r\n\r\n").encode("ascii")
        connection.sendall(request + early_payload)
        # An unbuffered reader must not consume bytes that belong to the tunnel.
        with connection.makefile("rb", buffering=0) as stream:
            status, response_headers = read_raw_head(stream)
        return connection, status, response_headers
    except Exception:
        connection.close()
        raise


def recv_exact(connection: socket.socket, size: int) -> bytes:
    result = bytearray()
    while len(result) < size:
        part = connection.recv(size - len(result))
        if not part:
            raise AssertionError(f"tunnel closed after {len(result)} of {size} expected bytes")
        result.extend(part)
    return bytes(result)


def inspected_tls_connection(host: ProductHost, origin_port: int,
                             public_ca: Path, server_hostname: str = "localhost"):
    connection, status, _ = connect_head(host.port, f"localhost:{origin_port}")
    if status != 200:
        connection.close()
        raise AssertionError(f"verified inspection CONNECT returned {status}")
    try:
        return inspection_client_context(public_ca).wrap_socket(
            connection, server_hostname=server_hostname)
    except Exception:
        connection.close()
        raise


class EarlyTlsClient:
    """Generate a real ClientHello before CONNECT using Python's TLS engine."""

    def __init__(self, context: ssl.SSLContext):
        self.incoming = ssl.MemoryBIO()
        self.outgoing = ssl.MemoryBIO()
        self.tls = context.wrap_bio(self.incoming, self.outgoing,
                                    server_side=False, server_hostname="localhost")

    def first_client_hello(self) -> bytes:
        try:
            self.tls.do_handshake()
        except ssl.SSLWantReadError:
            pass
        hello = self.outgoing.read()
        if not hello.startswith(b"\x16\x03"):
            raise AssertionError("test client did not emit a TLS ClientHello")
        return hello

    def _flush(self, connection: socket.socket) -> None:
        while self.outgoing.pending:
            connection.sendall(self.outgoing.read())

    def _receive(self, connection: socket.socket) -> None:
        ciphertext = connection.recv(16384)
        if not ciphertext:
            raise AssertionError("inspection TLS connection closed unexpectedly")
        self.incoming.write(ciphertext)

    def handshake(self, connection: socket.socket) -> None:
        for _ in range(100):
            try:
                self.tls.do_handshake()
                self._flush(connection)
                return
            except ssl.SSLWantWriteError:
                self._flush(connection)
            except ssl.SSLWantReadError:
                self._flush(connection)
                self._receive(connection)
        raise AssertionError("inspection TLS handshake exceeded test step bound")

    def request(self, connection: socket.socket, wire_request: bytes) -> bytes:
        sent = 0
        while sent < len(wire_request):
            try:
                sent += self.tls.write(wire_request[sent:])
                self._flush(connection)
            except ssl.SSLWantWriteError:
                self._flush(connection)
            except ssl.SSLWantReadError:
                self._flush(connection)
                self._receive(connection)
        plain = bytearray()
        for _ in range(100):
            try:
                plain.extend(self.tls.read(16384))
            except ssl.SSLWantReadError:
                self._flush(connection)
                self._receive(connection)
                continue
            if b"\r\n\r\n" in plain:
                head, body = bytes(plain).split(b"\r\n\r\n", 1)
                length_fields = [line for line in head.split(b"\r\n")
                                 if line.lower().startswith(b"content-length:")]
                if len(length_fields) == 1:
                    length = int(length_fields[0].split(b":", 1)[1].strip())
                    if len(body) >= length:
                        return head + b"\r\n\r\n" + body[:length]
        raise AssertionError("inspection response exceeded test step bound")


class RealProductHttpTests(unittest.TestCase):
    def test_head_and_304_may_advertise_more_than_transfer_limit_without_a_body(self):
        with fixture.OriginFixture("header-only-length") as origin, \
                ProductHost(origin.port("http")) as host:
            for method, path, expected_status in (
                ("HEAD", "/response-head-huge-length", 200),
                ("GET", "/response-304-huge-length", 304),
            ):
                with self.subTest(method=method, path=path):
                    status, headers, body = fixture.request_via_proxy_once(
                        origin, "http", host.port, method, path, proxy_headers=VALID_AUTH)
                    self.assertEqual((status, body), (expected_status, b""))
                    self.assertIn(("Content-Length",
                                   str(fixture.OVER_TRANSFER_LIMIT_LENGTH)), headers)
            self.assertEqual(len(origin.transcript.snapshot()), 2)
            wait_for_active(host, 0)

    def test_chunked_304_has_no_wire_body_before_next_response(self):
        with fixture.OriginFixture("not-modified-A") as origin, \
                ProductHost(origin.port("http")) as host:
            authority = f"127.0.0.1:{origin.port('http')}".encode("ascii")
            auth_line = b"Proxy-Authorization: Bearer " + TEST_TOKEN.encode("ascii") + b"\r\n"
            with socket.create_connection((fixture.HOST, host.port),
                                          timeout=fixture.SOCKET_TIMEOUT) as connection:
                connection.settimeout(fixture.SOCKET_TIMEOUT)
                with connection.makefile("rb") as stream:
                    connection.sendall(
                        b"GET http://" + authority + b"/response-304-chunked HTTP/1.1\r\n"
                        + b"Host: " + authority + b"\r\n" + auth_line
                        + b"Connection: keep-alive\r\n\r\n")
                    status, headers = read_raw_head(stream)
                    self.assertEqual(status, 304)
                    self.assertIn(("Trailer", "X-End"), headers)
                    connection.sendall(
                        b"GET http://" + authority + b"/ok HTTP/1.1\r\n"
                        + b"Host: " + authority + b"\r\n" + auth_line
                        + b"Connection: close\r\n\r\n")
                    next_status, _headers, body = read_raw_response(stream)
                    self.assertEqual((next_status, body), (200, b"OK"))
            self.assertEqual(origin.accepted_connections("http"), 2)
            received = origin.transcript.snapshot()
            self.assertEqual(len(received), 2)
            self.assertEqual(received[0].request_line,
                             b"GET /response-304-chunked HTTP/1.1\r\n")
            self.assertEqual(received[1].request_line, b"GET /ok HTTP/1.1\r\n")

    def test_origin_read_ahead_cannot_become_next_client_response(self):
        with fixture.OriginFixture("read-ahead-A") as origin, \
                ProductHost(origin.port("http")) as host:
            authority = f"127.0.0.1:{origin.port('http')}".encode("ascii")
            auth_line = b"Proxy-Authorization: Bearer " + TEST_TOKEN.encode("ascii") + b"\r\n"
            with socket.create_connection((fixture.HOST, host.port),
                                          timeout=fixture.SOCKET_TIMEOUT) as connection:
                connection.settimeout(fixture.SOCKET_TIMEOUT)
                connection.sendall(
                    b"GET http://" + authority + b"/response-extra HTTP/1.1\r\n"
                    + b"Host: " + authority + b"\r\n" + auth_line
                    + b"Connection: keep-alive\r\n\r\n")
                first = http.client.HTTPResponse(connection)
                first.begin()
                self.assertEqual((first.status, first.read()), (200, b"ONE"))
                self.assertEqual(origin.accepted_connections("http"), 1)
                self.assertEqual(len(origin.transcript.snapshot()), 1)

                connection.sendall(
                    b"GET http://" + authority + b"/ok HTTP/1.1\r\n"
                    + b"Host: " + authority + b"\r\n" + auth_line
                    + b"Connection: close\r\n\r\n")
                second = http.client.HTTPResponse(connection)
                second.begin()
                self.assertEqual((second.status, second.read()), (200, b"OK"))
            self.assertEqual(origin.accepted_connections("http"), 2)
            received = origin.transcript.snapshot()
            self.assertEqual(len(received), 2)
            self.assertEqual(received[0].request_line, b"GET /response-extra HTTP/1.1\r\n")
            self.assertEqual(received[1].request_line, b"GET /ok HTTP/1.1\r\n")

    def test_empty_chunked_and_head_boundaries_on_persistent_client(self):
        with fixture.OriginFixture("empty-A") as origin, ProductHost(origin.port("http")) as host:
            authority = f"127.0.0.1:{origin.port('http')}".encode("ascii")
            auth_line = b"Proxy-Authorization: Bearer " + TEST_TOKEN.encode("ascii") + b"\r\n"

            with socket.create_connection((fixture.HOST, host.port),
                                          timeout=fixture.SOCKET_TIMEOUT) as connection:
                connection.settimeout(fixture.SOCKET_TIMEOUT)
                connection.sendall(
                    b"POST http://" + authority + b"/upload HTTP/1.1\r\n"
                    + b"Host: " + authority + b"\r\n" + auth_line
                    + b"Transfer-Encoding: chunked\r\nConnection: keep-alive\r\n\r\n"
                    + b"0\r\n\r\n")
                response = http.client.HTTPResponse(connection)
                response.begin()
                self.assertEqual((response.status, response.read()), (201, b"UPLOADED"))
                connection.sendall(
                    b"GET http://" + authority + b"/ok HTTP/1.1\r\n"
                    + b"Host: " + authority + b"\r\n" + auth_line
                    + b"Connection: close\r\n\r\n")
                response = http.client.HTTPResponse(connection)
                response.begin()
                self.assertEqual((response.status, response.read()), (200, b"OK"))
            first = origin.transcript.snapshot()[0]
            self.assertEqual(first.request_line, b"POST /upload HTTP/1.1\r\n")
            self.assertEqual(first.body, b"")
            self.assertEqual(first.wire_body, b"0\r\n\r\n")
            self.assertEqual(origin.transcript.snapshot()[1].request_line,
                             b"GET /ok HTTP/1.1\r\n")

            with socket.create_connection((fixture.HOST, host.port),
                                          timeout=fixture.SOCKET_TIMEOUT) as connection:
                connection.settimeout(fixture.SOCKET_TIMEOUT)
                connection.sendall(
                    b"GET http://" + authority + b"/response-empty-chunked HTTP/1.1\r\n"
                    + b"Host: " + authority + b"\r\n" + auth_line
                    + b"Connection: keep-alive\r\n\r\n")
                response = http.client.HTTPResponse(connection)
                response.begin()
                self.assertEqual((response.status, response.read()), (200, b""))
                self.assertEqual(response.getheader("Transfer-Encoding"), "chunked")
                connection.sendall(
                    b"GET http://" + authority + b"/ok HTTP/1.1\r\n"
                    + b"Host: " + authority + b"\r\n" + auth_line
                    + b"Connection: close\r\n\r\n")
                response = http.client.HTTPResponse(connection)
                response.begin()
                self.assertEqual((response.status, response.read()), (200, b"OK"))
            self.assertEqual(origin.transcript.snapshot()[2].request_line,
                             b"GET /response-empty-chunked HTTP/1.1\r\n")
            self.assertEqual(origin.transcript.snapshot()[3].request_line,
                             b"GET /ok HTTP/1.1\r\n")

            with socket.create_connection((fixture.HOST, host.port),
                                          timeout=fixture.SOCKET_TIMEOUT) as connection:
                connection.settimeout(fixture.SOCKET_TIMEOUT)
                connection.sendall(
                    b"HEAD http://" + authority + b"/response-trailer HTTP/1.1\r\n"
                    + b"Host: " + authority + b"\r\n" + auth_line
                    + b"Connection: keep-alive\r\n\r\n")
                response = http.client.HTTPResponse(connection, method="HEAD")
                response.begin()
                self.assertEqual((response.status, response.read()), (200, b""))
                connection.sendall(
                    b"GET http://" + authority + b"/ok HTTP/1.1\r\n"
                    + b"Host: " + authority + b"\r\n" + auth_line
                    + b"Connection: close\r\n\r\n")
                response = http.client.HTTPResponse(connection)
                response.begin()
                self.assertEqual((response.status, response.read()), (200, b"OK"))
            self.assertEqual(origin.transcript.snapshot()[4].request_line,
                             b"HEAD /response-trailer HTTP/1.1\r\n")
            self.assertEqual(origin.transcript.snapshot()[5].request_line,
                             b"GET /ok HTTP/1.1\r\n")
            self.assertEqual(len(origin.transcript.snapshot()), 6)
            self.assertEqual(origin.accepted_connections("http"), 6)
            self.assertFalse(any(
                name.lower() == "proxy-authorization"
                for request in origin.transcript.snapshot()
                for name, _value in request.headers))

    def test_close_delimited_origin_response_has_a_real_client_boundary(self):
        with fixture.OriginFixture("close-A") as origin, ProductHost(origin.port("http")) as host:
            authority = f"127.0.0.1:{origin.port('http')}".encode("ascii")
            auth_line = b"Proxy-Authorization: Bearer " + TEST_TOKEN.encode("ascii") + b"\r\n"
            with socket.create_connection((fixture.HOST, host.port),
                                          timeout=fixture.SOCKET_TIMEOUT) as connection:
                connection.settimeout(fixture.SOCKET_TIMEOUT)
                connection.sendall(
                    b"GET http://" + authority + b"/response-close-delimited HTTP/1.1\r\n"
                    + b"Host: " + authority + b"\r\n" + auth_line
                    + b"Connection: keep-alive\r\n\r\n")
                response = http.client.HTTPResponse(connection)
                response.begin()
                response_headers = response.getheaders()
                will_close = response.will_close
                self.assertEqual((response.status, response.read()), (200, b"CLOSE-BODY"))
                if will_close:
                    try:
                        self.assertEqual(connection.recv(1), b"", "close-delimited client leg ends")
                    except (ConnectionResetError, ConnectionAbortedError):
                        pass
                else:
                    framed = any(
                        name.lower() == "content-length" and value == str(len(b"CLOSE-BODY"))
                        for name, value in response_headers)
                    framed |= any(name.lower() == "transfer-encoding" and
                                  value.lower() == "chunked" for name, value in response_headers)
                    self.assertTrue(framed, "persistent client leg needs explicit framing")
                    connection.sendall(
                        b"GET http://" + authority + b"/ok HTTP/1.1\r\n"
                        + b"Host: " + authority + b"\r\n" + auth_line
                        + b"Connection: close\r\n\r\n")
                    next_response = http.client.HTTPResponse(connection)
                    next_response.begin()
                    self.assertEqual((next_response.status, next_response.read()), (200, b"OK"))
            received = origin.transcript.snapshot()
            self.assertEqual(received[0].request_line,
                             b"GET /response-close-delimited HTTP/1.1\r\n")
            self.assertEqual(len(received), 1 if will_close else 2)
            self.assertEqual(origin.accepted_connections("http"), len(received))
            self.assertFalse(any(
                name.lower() == "proxy-authorization"
                for request in received for name, _value in request.headers))

    def test_response_trailer_and_invalid_origin_framing(self):
        with fixture.OriginFixture("response-A") as origin, ProductHost(origin.port("http")) as host:
            authority = f"127.0.0.1:{origin.port('http')}".encode("ascii")
            request = (b"GET http://" + authority + b"/response-trailer HTTP/1.1\r\n"
                       + b"Host: " + authority + b"\r\n"
                       + b"Proxy-Authorization: Bearer " + TEST_TOKEN.encode("ascii")
                       + b"\r\nConnection: close\r\n\r\n")
            with socket.create_connection((fixture.HOST, host.port),
                                          timeout=fixture.SOCKET_TIMEOUT) as connection:
                connection.settimeout(fixture.SOCKET_TIMEOUT)
                connection.sendall(request)
                with connection.makefile("rb") as stream:
                    status, headers, body, trailers = read_chunked_response(stream)
            self.assertEqual(status, 200)
            self.assertEqual(body, b"hello")
            self.assertIn(("Transfer-Encoding", "chunked"), headers)
            self.assertIn(("Trailer", "X-End"), headers)
            self.assertFalse(any(name.lower() == "content-length" for name, _value in headers))
            self.assertEqual(trailers, [("X-End", "yes")])
            self.assertEqual(origin.accepted_connections("http"), 1)
            self.assertEqual(origin.transcript.snapshot()[0].request_line,
                             b"GET /response-trailer HTTP/1.1\r\n")

            status, response_headers, body = fixture.request_via_proxy_once(
                origin, "http", host.port, "GET", "/response-framing",
                proxy_headers=VALID_AUTH)
            self.assertEqual(status, 502)
            self.assertLessEqual(len(body), 128)
            self.assertEqual(
                [int(value) for name, value in response_headers
                 if name.lower() == "content-length"], [len(body)])
            self.assertNotEqual(body, b"OK")
            self.assertEqual(origin.accepted_connections("http"), 2)
            self.assertEqual(origin.transcript.snapshot()[1].request_line,
                             b"GET /response-framing HTTP/1.1\r\n")

            status, response_headers, body = fixture.request_via_proxy_once(
                origin, "http", host.port, "GET", "/response-comma-length",
                proxy_headers=VALID_AUTH)
            self.assertEqual(status, 502)
            self.assertLessEqual(len(body), 128)
            self.assertEqual(
                [int(value) for name, value in response_headers
                 if name.lower() == "content-length"], [len(body)])
            self.assertNotEqual(body, b"OK")
            self.assertEqual(origin.accepted_connections("http"), 3)
            self.assertEqual(origin.transcript.snapshot()[2].request_line,
                             b"GET /response-comma-length HTTP/1.1\r\n")

            status, response_headers, body = fixture.request_via_proxy_once(
                origin, "http", host.port, "GET", "/response-secret-trailer",
                proxy_headers=VALID_AUTH)
            self.assertEqual(status, 502)
            self.assertLessEqual(len(body), 128)
            self.assertEqual(
                [int(value) for name, value in response_headers
                 if name.lower() == "content-length"], [len(body)])
            self.assertFalse(any(name.lower() == "proxy-authenticate"
                                 for name, _value in response_headers))
            self.assertNotIn(b"fixture-only", body)
            self.assertEqual(origin.accepted_connections("http"), 4)
            self.assertEqual(origin.transcript.snapshot()[3].request_line,
                             b"GET /response-secret-trailer HTTP/1.1\r\n")

            status, _, body = fixture.request_via_proxy_once(
                origin, "http", host.port, "GET", "/ok", proxy_headers=VALID_AUTH)
            self.assertEqual((status, body), (200, b"OK"))
            self.assertEqual(origin.accepted_connections("http"), 5)
            self.assertEqual(len(origin.transcript.snapshot()), 5)
            self.assertTrue(all(
                name.lower() != "proxy-authorization"
                for received in origin.transcript.snapshot()
                for name, _value in received.headers))

    def test_authorized_http_forwarding_scope_and_lifecycle(self):
        with fixture.OriginFixture("allowed-A") as allowed, \
                fixture.OriginFixture("denied-B") as denied, \
                ProductHost(allowed.port("http")) as host:
            self.assertEqual(host.status(), ("running", 0, host.port))
            self.assertEqual(allowed.accepted_connections("http"), 0)
            self.assertEqual(denied.accepted_connections("http"), 0)

            status, response_headers, body = fixture.request_via_proxy_once(
                allowed, "http", host.port, "GET", "/ok", (("X-Case", "mapp-e2e"),),
                proxy_headers=VALID_AUTH)
            self.assertEqual((status, body), (200, b"OK"))
            self.assertIn(("Content-Length", "2"), response_headers)
            self.assertEqual(allowed.accepted_connections("http"), 1)
            first = allowed.transcript.snapshot()[0]
            self.assertEqual(first.request_line, b"GET /ok HTTP/1.1\r\n")
            self.assertIn(("Host", f"127.0.0.1:{allowed.port('http')}"), first.headers)
            self.assertIn(("X-Case", "mapp-e2e"), first.headers)
            self.assertFalse(any(name.lower() == "proxy-authorization"
                                 for name, _value in first.headers))

            upload = b"synthetic\x00upload\xff"
            status, _, body = fixture.request_via_proxy_once(
                allowed, "http", host.port, "POST", "/upload",
                (("X-Tag", "first"), ("X-Tag", "second")), upload,
                proxy_headers=VALID_AUTH)
            self.assertEqual((status, body), (201, b"UPLOADED"))
            second = allowed.transcript.snapshot()[-1]
            self.assertEqual(second.request_line, b"POST /upload HTTP/1.1\r\n")
            self.assertEqual(second.body, upload)
            self.assertEqual([value for name, value in second.headers if name == "X-Tag"],
                             ["first", "second"])
            self.assertFalse(any(name.lower() == "proxy-authorization"
                                 for name, _value in second.headers))

            status, repeated_headers, body = fixture.request_via_proxy_once(
                allowed, "http", host.port, "GET", "/repeat",
                (("X-Repeat", "one"), ("X-Repeat", "two")), proxy_headers=VALID_AUTH)
            self.assertEqual((status, body), (200, b"REPEATED"))
            self.assertEqual([value for name, value in repeated_headers if name == "X-Repeat"],
                             ["first", "second"])
            self.assertEqual([value for name, value in allowed.transcript.snapshot()[-1].headers
                              if name == "X-Repeat"], ["one", "two"])

            chunked = b"5\r\nWiki\x00\r\n5\r\npedia\r\n0\r\nX-End: yes\r\n\r\n"
            status, _, body = fixture.request_via_proxy_once(
                allowed, "http", host.port, "POST", "/upload",
                (("Transfer-Encoding", "chunked"), ("Trailer", "X-End")), chunked,
                proxy_headers=VALID_AUTH)
            self.assertEqual((status, body), (201, b"UPLOADED"))
            received = allowed.transcript.snapshot()[-1]
            self.assertEqual(received.body, b"Wiki\x00pedia")
            self.assertEqual(received.trailers, (("X-End", "yes"),))

            status, _, body = fixture.request_via_proxy_once(
                allowed, "http", host.port, "HEAD", "/ok", proxy_headers=VALID_AUTH)
            self.assertEqual((status, body), (200, b""))
            self.assertEqual(allowed.transcript.snapshot()[-1].request_line,
                             b"HEAD /ok HTTP/1.1\r\n")
            self.assertEqual(len(allowed.transcript.snapshot()), 5)
            self.assertEqual(allowed.accepted_connections("http"), 5)

            before_accepts = allowed.accepted_connections("http")
            before_rows = len(allowed.transcript.snapshot())
            for wrong_headers in ((), (("Proxy-Authorization", "Bearer " + "0" * 64),)):
                with self.subTest(auth=wrong_headers):
                    status, _, _ = fixture.request_via_proxy_once(
                        allowed, "http", host.port, "GET", "/ok",
                        proxy_headers=wrong_headers)
                    self.assertEqual(status, 407)
                    self.assertEqual(allowed.accepted_connections("http"), before_accepts)
                    self.assertEqual(len(allowed.transcript.snapshot()), before_rows)

            status, _, _ = fixture.request_via_proxy_once(
                denied, "http", host.port, "GET", "/ok", proxy_headers=VALID_AUTH)
            self.assertEqual(status, 403)
            self.assertEqual(denied.accepted_connections("http"), 0)
            self.assertEqual(denied.transcript.snapshot(), ())

            before_accepts = allowed.accepted_connections("http")
            authority = f"127.0.0.1:{allowed.port('http')}".encode("ascii")
            auth_line = b"Proxy-Authorization: Bearer " + TEST_TOKEN.encode("ascii") + b"\r\n"
            ambiguous = (b"POST http://" + authority + b"/upload HTTP/1.1\r\n"
                         + b"Host: " + authority + b"\r\n" + auth_line
                         + b"Content-Length: 4\r\nTransfer-Encoding: chunked\r\n\r\n"
                         + b"0\r\n\r\n")
            self.assertEqual(raw_status(host.port, ambiguous), 400)
            self.assertEqual(allowed.accepted_connections("http"), before_accepts)

            unsupported_coding = (b"POST http://" + authority + b"/upload HTTP/1.1\r\n"
                                  + b"Host: " + authority + b"\r\n" + auth_line
                                  + b"Transfer-Encoding: gzip, chunked\r\n\r\n0\r\n\r\n")
            self.assertEqual(raw_status(host.port, unsupported_coding), 400)
            self.assertEqual(allowed.accepted_connections("http"), before_accepts)

            wrong_host = (b"GET http://" + authority + b"/ok HTTP/1.1\r\n"
                          + b"Host: 127.0.0.1:" + str(denied.port("http")).encode("ascii")
                          + b"\r\n" + auth_line + b"\r\n")
            self.assertEqual(raw_status(host.port, wrong_host), 400)
            self.assertEqual(allowed.accepted_connections("http"), before_accepts)
            self.assertEqual(denied.accepted_connections("http"), 0)

            nominated_host = (b"GET http://" + authority + b"/ok HTTP/1.1\r\n"
                              + b"Host: " + authority + b"\r\n" + auth_line
                              + b"Connection: Host\r\n\r\n")
            self.assertEqual(raw_status(host.port, nominated_host), 400)
            self.assertEqual(allowed.accepted_connections("http"), before_accepts)

            nominated_length = (b"POST http://" + authority + b"/upload HTTP/1.1\r\n"
                                + b"Host: " + authority + b"\r\n" + auth_line
                                + b"Content-Length: 4\r\n"
                                + b"Connection: Content-Length\r\n\r\nTEST")
            self.assertEqual(raw_status(host.port, nominated_length), 400)
            self.assertEqual(allowed.accepted_connections("http"), before_accepts)

            comma_length = (b"POST http://" + authority + b"/upload HTTP/1.1\r\n"
                            + b"Host: " + authority + b"\r\n" + auth_line
                            + b"Content-Length: 2, 2\r\n\r\nOK")
            self.assertEqual(raw_status(host.port, comma_length), 400)
            self.assertEqual(allowed.accepted_connections("http"), before_accepts)

            oversized_length = (b"POST http://" + authority + b"/upload HTTP/1.1\r\n"
                                + b"Host: " + authority + b"\r\n" + auth_line
                                + b"Content-Length: 134217729\r\n\r\n")
            self.assertEqual(raw_status(host.port, oversized_length), 413)
            self.assertEqual(allowed.accepted_connections("http"), before_accepts)

            forbidden_trailer = (b"POST http://" + authority + b"/upload HTTP/1.1\r\n"
                                 + b"Host: " + authority + b"\r\n" + auth_line
                                 + b"Transfer-Encoding: chunked\r\n"
                                 + b"Trailer: Proxy-Authenticate\r\n\r\n"
                                 + b"1\r\nX\r\n0\r\n"
                                 + b"Proxy-Authenticate: Basic fixture-only\r\n\r\n")
            self.assertEqual(raw_status(host.port, forbidden_trailer), 400)
            self.assertEqual(allowed.accepted_connections("http"), before_accepts)

            nominated_trailer = (b"POST http://" + authority + b"/upload HTTP/1.1\r\n"
                                 + b"Host: " + authority + b"\r\n" + auth_line
                                 + b"Transfer-Encoding: chunked\r\n"
                                 + b"Connection: X-Internal\r\n"
                                 + b"Trailer: X-Internal\r\n\r\n"
                                 + b"1\r\nX\r\n0\r\nX-Internal: marker\r\n\r\n")
            self.assertEqual(raw_status(host.port, nominated_trailer), 400)
            self.assertEqual(allowed.accepted_connections("http"), before_accepts)

            proxy_connection_auth = (b"GET http://" + authority + b"/ok HTTP/1.1\r\n"
                                     + b"Host: " + authority + b"\r\n" + auth_line
                                     + b"Authorization: Bearer app-fixture\r\n"
                                     + b"Proxy-Connection: Authorization\r\n\r\n")
            self.assertEqual(raw_status(host.port, proxy_connection_auth), 400)
            self.assertEqual(allowed.accepted_connections("http"), before_accepts)

            with socket.create_connection((fixture.HOST, host.port),
                                          timeout=fixture.SOCKET_TIMEOUT) as connection:
                connection.settimeout(fixture.SOCKET_TIMEOUT)
                first_keepalive = (b"GET http://" + authority + b"/ok HTTP/1.1\r\n"
                                   + b"Host: " + authority + b"\r\n" + auth_line
                                   + b"Connection: keep-alive\r\n\r\n")
                connection.sendall(first_keepalive)
                response = http.client.HTTPResponse(connection)
                response.begin()
                self.assertEqual((response.status, response.read()), (200, b"OK"))
                self.assertEqual(host.status(), ("running", 1, host.port))
                second_keepalive = (b"GET http://" + authority + b"/repeat HTTP/1.1\r\n"
                                    + b"Host: " + authority + b"\r\n" + auth_line
                                    + b"Connection: close\r\n\r\n")
                connection.sendall(second_keepalive)
                response = http.client.HTTPResponse(connection)
                response.begin()
                self.assertEqual((response.status, response.read()), (200, b"REPEATED"))
                try:
                    self.assertEqual(connection.recv(1), b"", "Connection: close reaches client")
                except (ConnectionResetError, ConnectionAbortedError):
                    pass  # Both indicate the peer has closed on Windows sockets.
            self.assertEqual(allowed.accepted_connections("http"), before_accepts + 2)

            expect_headers = (b"POST http://" + authority + b"/upload HTTP/1.1\r\n"
                              + b"Host: " + authority + b"\r\n" + auth_line
                              + b"Expect: 100-continue\r\nContent-Length: 4\r\n"
                              + b"Connection: close\r\n\r\n")
            with socket.create_connection((fixture.HOST, host.port),
                                          timeout=fixture.SOCKET_TIMEOUT) as connection:
                connection.settimeout(fixture.SOCKET_TIMEOUT)
                connection.sendall(expect_headers)
                with connection.makefile("rb") as stream:
                    interim_status, _, _ = read_raw_response(stream)
                    self.assertEqual(interim_status, 100)
                    connection.sendall(b"TEST")
                    final_status, _, final_body = read_raw_response(stream)
                    self.assertEqual((final_status, final_body), (201, b"UPLOADED"))
            self.assertEqual(allowed.transcript.snapshot()[-1].body, b"TEST")
            self.assertEqual(allowed.accepted_connections("http"), before_accepts + 3)
            self.assertEqual(len(allowed.transcript.snapshot()), 8)
            self.assertTrue(all(
                name.lower() != "proxy-authorization"
                for request in allowed.transcript.snapshot()
                for name, _value in request.headers))

            wait_for_active(host, 0)
            held = socket.create_connection((fixture.HOST, host.port),
                                            timeout=fixture.SOCKET_TIMEOUT)
            try:
                wait_for_active(host, 1)
                began = time.monotonic()
                stopped = host.command("STOP", "STOPPED").split()
                self.assertEqual(stopped[1:], ["forced", "0", "0"])
                self.assertLess(time.monotonic() - began, 4.0)
            finally:
                held.close()
            fixture.assert_ports_released((host.port,))
            ready = host.command("RESTART", "READY").split()
            self.assertEqual(ready, ["READY", "running", "0", str(host.port)])
            status, _, body = fixture.request_via_proxy_once(
                allowed, "http", host.port, "GET", "/ok", proxy_headers=VALID_AUTH)
            self.assertEqual((status, body), (200, b"OK"))
            self.assertEqual(allowed.accepted_connections("http"), 9)
            self.assertEqual(len(allowed.transcript.snapshot()), 9)
            wait_for_active(host, 0)
            stopped = host.command("STOP", "STOPPED").split()
            self.assertEqual(stopped[1:], ["drained", "0", "0"])
            fixture.assert_ports_released((host.port,))


class RealProductStreamingTests(unittest.TestCase):
    @staticmethod
    def _linux_rss_kib(pid: int) -> Optional[int]:
        if not sys.platform.startswith("linux"):
            return None
        status = (Path("/proc") / str(pid) / "status").read_text(encoding="ascii")
        for line in status.splitlines():
            if line.startswith("VmRSS:"):
                return int(line.split()[1])
        raise AssertionError("Linux process status has no VmRSS field")

    @staticmethod
    def _client(host: ProductHost, origin: fixture.OriginFixture,
                transport: str, public_ca: Path):
        if transport == "https":
            connection = inspected_tls_connection(host, origin.port("https"), public_ca)
            authority = f"localhost:{origin.port('https')}".encode("ascii")
            target = b""
            auth = b""
        else:
            connection = socket.create_connection((fixture.HOST, host.port),
                                                  timeout=fixture.SOCKET_TIMEOUT)
            authority = f"127.0.0.1:{origin.port('http')}".encode("ascii")
            target = b"http://" + authority
            auth = b"Proxy-Authorization: Bearer " + TEST_TOKEN.encode("ascii") + b"\r\n"
        connection.settimeout(fixture.SOCKET_TIMEOUT)
        return connection, authority, target, auth

    def test_large_binary_transfer_and_content_encoding_over_http_and_https(self):
        payload = fixture.large_binary_body()
        self.assertGreater(len(payload), 2 * 1024 * 1024)
        with tempfile.TemporaryDirectory(prefix="mapp-stream-e2e-") as directory, \
                fixture.OriginFixture("large-transfer", "inspection_origin_valid") as origin:
            ca_store, public_ca, origin_ca = RealProductInspectionTests.paths(directory)
            with ProductHost(origin.port("http"), inspect_port=origin.port("https"),
                             origin_ca=origin_ca, ca_store=ca_store, public_ca=public_ca) as host:
                for transport in ("http", "https"):
                    with self.subTest(transport=transport):
                        connection, authority, target, auth = self._client(
                            host, origin, transport, public_ca)
                        with connection:
                            connection.sendall(
                                b"POST " + target + b"/large-upload HTTP/1.1\r\n"
                                + b"Host: " + authority + b"\r\n" + auth
                                + b"Content-Type: application/octet-stream\r\n"
                                + b"Content-Length: " + str(len(payload)).encode("ascii")
                                + b"\r\nConnection: close\r\n\r\n" + payload)
                            response = http.client.HTTPResponse(connection)
                            response.begin()
                            self.assertEqual((response.status, response.read()),
                                             (201, b"UPLOADED"))
                        received = origin.transcript.snapshot()[-1]
                        self.assertEqual(received.body, payload)
                        self.assertEqual(received.transport, transport)
                        self.assertFalse(any(name.lower() == "proxy-authorization"
                                             for name, _ in received.headers))

                        chunks = (payload[index:index + fixture.STREAM_CHUNK]
                                  for index in range(0, len(payload), fixture.STREAM_CHUNK))
                        wire_body = b"".join(
                            f"{len(chunk):x}\r\n".encode("ascii") + chunk + b"\r\n"
                            for chunk in chunks) + b"0\r\nX-End: yes\r\n\r\n"
                        connection, authority, target, auth = self._client(
                            host, origin, transport, public_ca)
                        with connection:
                            connection.sendall(
                                b"POST " + target + b"/large-upload HTTP/1.1\r\n"
                                + b"Host: " + authority + b"\r\n" + auth
                                + b"Transfer-Encoding: chunked\r\nTrailer: X-End\r\n"
                                + b"Connection: close\r\n\r\n" + wire_body)
                            response = http.client.HTTPResponse(connection)
                            response.begin()
                            self.assertEqual((response.status, response.read()),
                                             (201, b"UPLOADED"))
                        received = origin.transcript.snapshot()[-1]
                        self.assertEqual(received.body, payload)
                        self.assertEqual(received.trailers, (("X-End", "yes"),))
                        self.assertFalse(any(name.lower() == "proxy-authorization"
                                             for name, _ in received.headers))

                        connection, authority, target, auth = self._client(
                            host, origin, transport, public_ca)
                        with connection:
                            connection.sendall(b"GET " + target + b"/large-binary HTTP/1.1\r\n"
                                               + b"Host: " + authority + b"\r\n" + auth
                                               + b"Connection: close\r\n\r\n")
                            response = http.client.HTTPResponse(connection)
                            response.begin()
                            self.assertEqual(response.status, 200)
                            self.assertEqual(response.getheader("Content-Type"),
                                             "application/octet-stream")
                            self.assertEqual(int(response.getheader("Content-Length")),
                                             len(payload))
                            self.assertEqual(response.read(), payload)

                        connection, authority, target, auth = self._client(
                            host, origin, transport, public_ca)
                        with connection:
                            connection.sendall(b"GET " + target + b"/encoded-binary HTTP/1.1\r\n"
                                               + b"Host: " + authority + b"\r\n" + auth
                                               + b"Connection: close\r\n\r\n")
                            response = http.client.HTTPResponse(connection)
                            response.begin()
                            encoded = response.read()
                            self.assertEqual(response.status, 200)
                            self.assertEqual(response.getheader("Content-Encoding"), "gzip")
                            self.assertEqual(int(response.getheader("Content-Length")),
                                             len(encoded))
                            self.assertEqual(gzip.decompress(encoded),
                                             b"MAPP synthetic binary\x00\xff" * 128)
                self.assertEqual(len(origin.transcript.snapshot()), 8)
                wait_for_active(host, 0)

    def test_large_download_reaches_client_before_origin_releases_remainder(self):
        payload = fixture.large_binary_body()
        with tempfile.TemporaryDirectory(prefix="mapp-stream-e2e-") as directory, \
                fixture.OriginFixture("incremental-download", "inspection_origin_valid") as origin:
            ca_store, public_ca, origin_ca = RealProductInspectionTests.paths(directory)
            with ProductHost(origin.port("http"), inspect_port=origin.port("https"),
                             origin_ca=origin_ca, ca_store=ca_store, public_ca=public_ca) as host:
                for transport in ("http", "https"):
                    with self.subTest(transport=transport):
                        origin.first_download_chunk_sent.clear()
                        origin.release_download.clear()
                        connection, authority, target, auth = self._client(
                            host, origin, transport, public_ca)
                        try:
                            connection.sendall(
                                b"GET " + target + b"/large-binary?gate=first-chunk HTTP/1.1\r\n"
                                + b"Host: " + authority + b"\r\n" + auth
                                + b"Connection: close\r\n\r\n")
                            response = http.client.HTTPResponse(connection)
                            response.begin()
                            self.assertEqual(response.status, 200)
                            self.assertEqual(int(response.getheader("Content-Length")),
                                             len(payload))
                            self.assertTrue(origin.first_download_chunk_sent.wait(2.0))
                            self.assertEqual(response.read(fixture.STREAM_CHUNK),
                                             payload[:fixture.STREAM_CHUNK])
                            self.assertFalse(origin.release_download.is_set())
                            origin.release_download.set()
                            self.assertEqual(response.read(), payload[fixture.STREAM_CHUNK:])
                        finally:
                            origin.release_download.set()
                            connection.close()
                self.assertEqual(len(origin.transcript.snapshot()), 2)
                wait_for_active(host, 0)

    def test_upload_and_sse_forward_before_each_message_completes(self):
        payload = fixture.large_binary_body()
        with tempfile.TemporaryDirectory(prefix="mapp-stream-e2e-") as directory, \
                fixture.OriginFixture("incremental", "inspection_origin_valid") as origin:
            ca_store, public_ca, origin_ca = RealProductInspectionTests.paths(directory)
            with ProductHost(origin.port("http"), inspect_port=origin.port("https"),
                             origin_ca=origin_ca, ca_store=ca_store, public_ca=public_ca) as host:
                for transport in ("http", "https"):
                    with self.subTest(transport=transport):
                        origin.first_upload_chunk.clear()
                        previous_rows = len(origin.transcript.snapshot())
                        connection, authority, target, auth = self._client(
                            host, origin, transport, public_ca)
                        with connection:
                            connection.sendall(
                                b"POST " + target + b"/large-upload HTTP/1.1\r\n"
                                + b"Host: " + authority + b"\r\n" + auth
                                + b"Content-Length: " + str(len(payload)).encode("ascii")
                                + b"\r\nConnection: close\r\n\r\n"
                                + payload[:fixture.STREAM_CHUNK])
                            self.assertTrue(origin.first_upload_chunk.wait(2.0),
                                            "origin must receive first upload bytes before client sends rest")
                            self.assertEqual(len(origin.transcript.snapshot()), previous_rows)
                            connection.sendall(payload[fixture.STREAM_CHUNK:])
                            response = http.client.HTTPResponse(connection)
                            response.begin()
                            self.assertEqual((response.status, response.read()),
                                             (201, b"UPLOADED"))
                        self.assertEqual(origin.transcript.snapshot()[-1].body, payload)

                        origin.first_event_sent.clear()
                        origin.release_events.clear()
                        connection, authority, target, auth = self._client(
                            host, origin, transport, public_ca)
                        try:
                            connection.sendall(b"GET " + target + b"/events HTTP/1.1\r\n"
                                               + b"Host: " + authority + b"\r\n" + auth
                                               + b"Connection: close\r\n\r\n")
                            response = http.client.HTTPResponse(connection)
                            response.begin()
                            self.assertEqual(response.status, 200)
                            self.assertEqual(response.getheader("Content-Type"),
                                             "text/event-stream")
                            self.assertTrue(origin.first_event_sent.wait(2.0))
                            self.assertEqual(response.read(len(b"data: one\n\n")),
                                             b"data: one\n\n")
                            self.assertFalse(origin.release_events.is_set())
                            origin.release_events.set()
                            self.assertEqual(response.read(), b"data: two\n\n")
                        finally:
                            origin.release_events.set()
                            connection.close()
                wait_for_active(host, 0)

    def test_slow_consumer_backpressure_and_client_cancellation(self):
        with fixture.OriginFixture("slow-consumer") as origin, \
                ProductHost(origin.port("http")) as host:
            authority = f"127.0.0.1:{origin.port('http')}".encode("ascii")
            # Let sanitizer and HTTP libraries initialize before taking
            # the RSS baseline. The transfer assertion measures growth from
            # the streaming workload, not first-use runtime allocations.
            self.assertEqual(raw_status(
                host.port,
                b"GET http://" + authority + b"/ok HTTP/1.1\r\n"
                + b"Host: " + authority + b"\r\n"
                + b"Proxy-Authorization: Bearer " + TEST_TOKEN.encode("ascii")
                + b"\r\nConnection: close\r\n\r\n"), 200)
            wait_for_active(host, 0)
            initial_rss = self._linux_rss_kib(host.process.pid)
            connection = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            connection.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
            connection.settimeout(fixture.SOCKET_TIMEOUT)
            try:
                connection.connect((fixture.HOST, host.port))
                connection.sendall(b"GET http://" + authority + b"/slow-stream HTTP/1.1\r\n"
                                   + b"Host: " + authority + b"\r\n"
                                   + b"Proxy-Authorization: Bearer "
                                   + TEST_TOKEN.encode("ascii")
                                   + b"\r\nConnection: close\r\n\r\n")
                response = http.client.HTTPResponse(connection)
                response.begin()
                self.assertEqual(response.status, 200)
                self.assertEqual(int(response.getheader("Content-Length")),
                                 fixture.SLOW_RESPONSE_SIZE)
                time.sleep(0.25)
                self.assertFalse(origin.slow_response_finished.is_set(),
                                 "origin must be backpressured while client is not reading")
                self.assertEqual(host.status(), ("running", 1, host.port))
                if initial_rss is not None:
                    current_rss = self._linux_rss_kib(host.process.pid)
                    self.assertLessEqual(
                        current_rss - initial_rss, 16 * 1024,
                        "stalled 64 MiB transfer must keep warmed proxy RSS growth below 16 MiB "
                        f"(baseline={initial_rss} KiB, current={current_rss} KiB)")
            finally:
                if "response" in locals():
                    response.close()
                connection.close()
            wait_for_active(host, 0)
            self.assertTrue(origin.slow_response_cancelled.wait(fixture.SOCKET_TIMEOUT),
                            "client cancellation must close the owned origin transfer")
            self.assertFalse(origin.slow_response_finished.is_set())

    def test_idle_upload_timeout_closes_incomplete_exchange(self):
        with fixture.OriginFixture("upload-timeout") as origin, \
                ProductHost(origin.port("http")) as host:
            authority = f"127.0.0.1:{origin.port('http')}".encode("ascii")
            with socket.create_connection((fixture.HOST, host.port),
                                          timeout=fixture.SOCKET_TIMEOUT) as connection:
                connection.settimeout(fixture.SOCKET_TIMEOUT * 2)
                connection.sendall(
                    b"POST http://" + authority + b"/large-upload HTTP/1.1\r\n"
                    + b"Host: " + authority + b"\r\n"
                    + b"Proxy-Authorization: Bearer " + TEST_TOKEN.encode("ascii")
                    + b"\r\nContent-Length: 131072\r\nConnection: close\r\n\r\n"
                    + b"X" * fixture.STREAM_CHUNK)
                self.assertTrue(origin.first_upload_chunk.wait(2.0))
                began = time.monotonic()
                try:
                    self.assertEqual(connection.recv(1), b"")
                except (ConnectionResetError, ConnectionAbortedError):
                    pass
                self.assertLess(time.monotonic() - began, 7.0)
            self.assertEqual(origin.transcript.snapshot(), ())
            wait_for_active(host, 0)


class RealProductConnectTests(unittest.TestCase):
    def test_tls_passthrough_relays_binary_http_and_does_not_claim_inner_host(self):
        with fixture.OriginFixture("connect-tls-A") as origin, \
                ProductHost(origin.port("http"), origin.port("https")) as host:
            self.assertEqual(host.tunnel_status(), (1, 0, 0, 0))
            authority = f"localhost:{origin.port('https')}"
            connection, status, _ = connect_head(host.port, authority)
            try:
                self.assertEqual(status, 200)
                with fixture.origin_client_context().wrap_socket(
                        connection, server_hostname="localhost") as tunnel:
                    payload = b"synthetic\x00tls-upload\xff"
                    request = (b"POST /upload HTTP/1.1\r\nHost: localhost\r\n"
                               b"Content-Length: " + str(len(payload)).encode("ascii")
                               + b"\r\nConnection: close\r\n\r\n" + payload)
                    tunnel.sendall(request)
                    response = http.client.HTTPResponse(tunnel)
                    response.begin()
                    self.assertEqual((response.status, response.read()), (201, b"UPLOADED"))
            finally:
                connection.close()
            self.assertEqual(origin.accepted_connections("https"), 1)
            self.assertEqual(origin.accepted_connections("http"), 0)
            received = origin.transcript.snapshot()
            self.assertEqual(len(received), 1)
            self.assertEqual(received[0].transport, "https")
            self.assertEqual(received[0].request_line, b"POST /upload HTTP/1.1\r\n")
            self.assertEqual(received[0].body, payload)
            self.assertEqual(received[0].wire_body, payload)
            self.assertFalse(any(name.lower() == "proxy-authorization"
                                 for name, _value in received[0].headers))
            self.assertGreaterEqual(host.tunnel_status()[3], 1,
                                    "opaque CONNECT must remain visible without claiming its payload")

            # A normal client still rejects an unrelated origin hostname.
            # The 200 CONNECT response only establishes an opaque TCP tunnel.
            connection, status, _ = connect_head(host.port, authority)
            try:
                self.assertEqual(status, 200)
                with self.assertRaises(ssl.SSLCertVerificationError):
                    fixture.origin_client_context().wrap_socket(
                        connection, server_hostname="inner.example.invalid")
            finally:
                connection.close()
            self.assertEqual(len(origin.transcript.snapshot()), 1)

            # Deliberately disable only hostname checking for this adversarial
            # test. MAPP checks the outer authority and cannot see inner SNI
            # or Host; the fixture CA still verifies the certificate chain.
            connection, status, _ = connect_head(host.port, authority)
            try:
                self.assertEqual(status, 200)
                context = fixture.origin_client_context()
                context.check_hostname = False
                self.assertEqual(context.verify_mode, ssl.CERT_REQUIRED)
                with context.wrap_socket(connection,
                                         server_hostname="inner.example.invalid") as tunnel:
                    tunnel.sendall(b"GET /binary HTTP/1.1\r\n"
                                   b"Host: inner.example.invalid\r\n"
                                   b"Connection: close\r\n\r\n")
                    response = http.client.HTTPResponse(tunnel)
                    response.begin()
                    self.assertEqual((response.status, response.read()),
                                     (200, b"\x00\xffOK"))
            finally:
                connection.close()
            self.assertEqual(origin.accepted_connections("https"), 3)
            inner = origin.transcript.snapshot()[1]
            self.assertEqual(inner.transport, "https")
            self.assertIn(("Host", "inner.example.invalid"), inner.headers)
            wait_for_active(host, 0)

    def test_denied_authority_and_missing_or_wrong_bearer_never_dial(self):
        with fixture.OriginFixture("connect-allowed-A") as allowed, \
                fixture.OriginFixture("connect-denied-B") as denied, \
                ProductHost(allowed.port("http"), allowed.port("https")) as host:
            authority = f"localhost:{allowed.port('https')}"
            cases = (
                (authority, None, None, 407),
                (authority, "0" * 64, None, 407),
                (f"localhost:{denied.port('https')}", TEST_TOKEN, None, 403),
                (f"127.0.0.1:{allowed.port('https')}", TEST_TOKEN, None, 403),
                (authority, TEST_TOKEN, f"localhost:{denied.port('https')}", 400),
            )
            for target, auth, host_header, expected_status in cases:
                with self.subTest(target=target, auth=auth, host_header=host_header):
                    connection, status, _ = connect_head(host.port, target, auth, host_header)
                    connection.close()
                    self.assertEqual(status, expected_status)
                    self.assertEqual(allowed.accepted_connections("https"), 0)
                    self.assertEqual(denied.accepted_connections("https"), 0)
                    self.assertEqual(allowed.transcript.snapshot(), ())
                    self.assertEqual(denied.transcript.snapshot(), ())
            status, _, body = fixture.request_via_proxy_once(
                allowed, "http", host.port, "GET", "/ok", proxy_headers=VALID_AUTH)
            self.assertEqual((status, body), (200, b"OK"))
            self.assertEqual(allowed.accepted_connections("http"), 1)
            wait_for_active(host, 0)

    def test_failed_pinned_origin_dial_never_returns_connect_success(self):
        with fixture.OriginFixture("connect-fail-A") as origin, \
                socket.socket(socket.AF_INET, socket.SOCK_STREAM) as reserved:
            # Reserve an unused port until the proxy client is connected. A
            # bound, non-listening socket can silently drop SYNs on macOS, so
            # release it immediately before CONNECT to test a refused dial.
            reserved.bind((fixture.HOST, 0))
            closed_port = reserved.getsockname()[1]
            with ProductHost(origin.port("http"), closed_port) as host:
                authority = f"localhost:{closed_port}".encode("ascii")
                request = (b"CONNECT " + authority + b" HTTP/1.1\r\nHost: "
                           + authority + b"\r\nProxy-Authorization: Bearer "
                           + TEST_TOKEN.encode("ascii") + b"\r\n\r\n")
                with socket.create_connection((fixture.HOST, host.port),
                                              timeout=fixture.SOCKET_TIMEOUT) as connection:
                    connection.settimeout(fixture.SOCKET_TIMEOUT)
                    reserved.close()
                    connection.sendall(request)
                    with connection.makefile("rb") as stream:
                        status, headers, body = read_raw_response(stream)
                self.assertEqual(status, 502)
                self.assertLessEqual(len(body), 128)
                self.assertEqual(
                    [int(value) for name, value in headers
                     if name.lower() == "content-length"], [len(body)])
                self.assertEqual(origin.accepted_connections("http"), 0)
                self.assertEqual(origin.accepted_connections("https"), 0)
                wait_for_active(host, 0)
                status, _, body = fixture.request_via_proxy_once(
                    origin, "http", host.port, "GET", "/ok", proxy_headers=VALID_AUTH)
                self.assertEqual((status, body), (200, b"OK"))

    def test_early_opaque_bytes_survive_connect_read_ahead(self):
        payload = bytes(range(256)) * 160  # 40 KiB spans multiple relay reads.
        with fixture.OriginFixture("connect-echo-A") as origin, \
                fixture.RawEchoFixture(payload) as echo, \
                ProductHost(origin.port("http"), echo.port) as host:
            connection, status, _ = connect_head(
                host.port, f"localhost:{echo.port}", early_payload=payload)
            try:
                self.assertEqual(status, 200)
                self.assertEqual(recv_exact(connection, len(payload)), payload)
                self.assertTrue(echo.received_event.wait(fixture.SOCKET_TIMEOUT))
                self.assertEqual(echo.received, payload)
                self.assertEqual(echo.accepted_connections, 1)
                self.assertEqual(origin.accepted_connections("http"), 0)
                self.assertEqual(origin.accepted_connections("https"), 0)
            finally:
                connection.close()
            self.assertTrue(echo.peer_closed.wait(fixture.SOCKET_TIMEOUT))
            wait_for_active(host, 0)

    def test_client_close_and_stop_cancel_both_tunnel_legs(self):
        with fixture.OriginFixture("connect-cancel-A") as origin, \
                ProductHost(origin.port("http"), origin.port("https")) as host:
            authority = f"localhost:{origin.port('https')}"

            def open_held_tunnel():
                connection, status, _ = connect_head(host.port, authority)
                self.assertEqual(status, 200)
                tunnel = fixture.origin_client_context().wrap_socket(
                    connection, server_hostname="localhost")
                tunnel.settimeout(fixture.SOCKET_TIMEOUT)
                tunnel.sendall(b"GET /hold HTTP/1.1\r\nHost: localhost\r\n\r\n")
                response = http.client.HTTPResponse(tunnel)
                response.begin()
                self.assertEqual((response.status, response.read()), (200, b""))
                self.assertTrue(origin.held_request_ready.wait(fixture.SOCKET_TIMEOUT))
                wait_for_active(host, 1)
                self.assertEqual(host.tunnel_status()[:3], (1, 1, 0))
                return tunnel

            tunnel = open_held_tunnel()
            tunnel.close()
            self.assertTrue(origin.held_peer_closed.wait(fixture.SOCKET_TIMEOUT))
            wait_for_active(host, 0)
            self.assertEqual(host.tunnel_status()[:3], (1, 0, 0))

            origin.held_request_ready.clear()
            origin.held_peer_closed.clear()
            tunnel = open_held_tunnel()
            try:
                stopped = host.command("STOP", "STOPPED").split()
                self.assertEqual(stopped[1:], ["forced", "0", "0"])
                self.assertEqual(host.tunnel_status()[:3], (0, 0, 0))
                self.assertTrue(origin.held_peer_closed.wait(fixture.SOCKET_TIMEOUT))
                try:
                    self.assertEqual(tunnel.recv(1), b"")
                except (ConnectionResetError, ConnectionAbortedError, ssl.SSLError):
                    pass
            finally:
                tunnel.close()
            fixture.assert_ports_released((host.port,))


class RealProductInspectionTests(unittest.TestCase):
    @staticmethod
    def paths(directory: str) -> tuple[Path, Path, Path]:
        # macOS temp roots can include /var -> /private/var. Resolve the
        # fixture root without relaxing the product's CA-store path checks.
        root = Path(directory).resolve(strict=True)
        return (root / "installation-ca", root / "public-local-ca.crt",
                fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"])

    def test_verified_https_and_untrusted_client_fail_closed(self):
        payload = b"inspection\x00binary\xffbody"
        with tempfile.TemporaryDirectory(prefix="mapp-inspect-e2e-") as directory, \
                fixture.OriginFixture("inspect-valid-A", "inspection_origin_valid") as origin:
            ca_store, public_ca, origin_ca = self.paths(directory)
            with ProductHost(origin.port("http"), inspect_port=origin.port("https"),
                             origin_ca=origin_ca, ca_store=ca_store, public_ca=public_ca) as host:
                self.assertTrue(public_ca.is_file())
                pem = public_ca.read_text(encoding="ascii")
                self.assertIn("-----BEGIN CERTIFICATE-----", pem)
                self.assertNotIn("PRIVATE KEY", pem)
                self.assertEqual(host.inspection_status(), (1, 0, 0, 0, 0, "none"))
                self.assertEqual(host.tunnel_status()[:3], (0, 0, 0))

                authority = f"localhost:{origin.port('https')}"
                for target, auth, expected in (
                    (authority, None, 407),
                    (authority, "0" * 64, 407),
                    (f"127.0.0.1:{origin.port('https')}", TEST_TOKEN, 403),
                ):
                    denied, status, _ = connect_head(host.port, target, auth)
                    denied.close()
                    self.assertEqual(status, expected)
                    self.assertEqual(origin.accepted_connections("https"), 0)

                with inspected_tls_connection(host, origin.port("https"), public_ca) as tls:
                    self.assertIn(("DNS", "localhost"),
                                  tls.getpeercert()["subjectAltName"])
                    request = (b"POST /upload HTTP/1.1\r\nHost: localhost:"
                               + str(origin.port("https")).encode("ascii")
                               + b"\r\nContent-Length: " + str(len(payload)).encode("ascii")
                               + b"\r\nConnection: close\r\n\r\n" + payload)
                    tls.sendall(request)
                    response = http.client.HTTPResponse(tls)
                    response.begin()
                    self.assertEqual((response.status, response.read()), (201, b"UPLOADED"))
                received = origin.transcript.snapshot()
                self.assertEqual(len(received), 1)
                self.assertEqual(received[0].transport, "https")
                self.assertEqual(received[0].request_line, b"POST /upload HTTP/1.1\r\n")
                self.assertEqual((received[0].body, received[0].wire_body), (payload, payload))
                self.assertFalse(any(name.lower() == "proxy-authorization"
                                     for name, _ in received[0].headers))
                self.assertEqual(origin.server_names(), ("localhost",))
                wait_for_inspection(host, 0)

                # The decrypted request must remain origin-form, bound to the
                # authorized outer Host, and free of proxy credentials.
                host_field = f"localhost:{origin.port('https')}".encode("ascii")
                denied_inner = (
                    b"GET /ok HTTP/1.1\r\nHost: wrong-inner.example.invalid\r\n"
                    b"Connection: close\r\n\r\n",
                    b"GET https://" + host_field + b"/ok HTTP/1.1\r\nHost: "
                    + host_field + b"\r\nConnection: close\r\n\r\n",
                    b"GET /ok HTTP/1.1\r\nHost: " + host_field
                    + b"\r\nProxy-Authorization: Bearer " + TEST_TOKEN.encode("ascii")
                    + b"\r\nConnection: close\r\n\r\n",
                )
                for request in denied_inner:
                    with inspected_tls_connection(host, origin.port("https"), public_ca) as tls:
                        tls.sendall(request)
                        response = http.client.HTTPResponse(tls)
                        response.begin()
                        self.assertIn(response.status, (400, 403))
                        response.read()
                    self.assertEqual(len(origin.transcript.snapshot()), 1)

                # No platform or browser roots are loaded by this client.
                # It must reject MAPP's dynamically issued certificate.
                connection, status, _ = connect_head(
                    host.port, f"localhost:{origin.port('https')}")
                try:
                    self.assertEqual(status, 200)
                    untrusted = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
                    self.assertEqual(untrusted.verify_mode, ssl.CERT_REQUIRED)
                    with self.assertRaises(ssl.SSLCertVerificationError):
                        untrusted.wrap_socket(connection, server_hostname="localhost")
                finally:
                    connection.close()
                self.assertEqual(len(origin.transcript.snapshot()), 1)
                self.assertEqual(origin.server_names(), ("localhost",) * 5)
                status = wait_for_inspection(host, 0, diagnostic="client_handshake_failed")
                self.assertEqual(status[4], 1)

                # A trusted CA still cannot authenticate a certificate for a
                # different client-side SNI/hostname.
                connection, status, _ = connect_head(
                    host.port, f"localhost:{origin.port('https')}")
                try:
                    self.assertEqual(status, 200)
                    with self.assertRaises(ssl.SSLError):
                        inspection_client_context(public_ca).wrap_socket(
                            connection, server_hostname="wrong-client.example.invalid")
                finally:
                    connection.close()
                self.assertEqual(len(origin.transcript.snapshot()), 1)
                wait_for_inspection(host, 0)

    def test_origin_verification_rejects_expired_wrong_host_and_untrusted(self):
        failures = (
            ("inspection_origin_expired", "origin_expired"),
            ("inspection_origin_wrong_host", "origin_name_mismatch"),
            ("inspection_origin_untrusted", "origin_untrusted"),
        )
        for role, diagnostic in failures:
            with self.subTest(role=role), \
                    tempfile.TemporaryDirectory(prefix="mapp-inspect-e2e-") as directory, \
                    fixture.OriginFixture(role, role) as origin:
                ca_store, public_ca, origin_ca = self.paths(directory)
                with ProductHost(origin.port("http"), inspect_port=origin.port("https"),
                                 origin_ca=origin_ca, ca_store=ca_store,
                                 public_ca=public_ca) as host:
                    connection, status, _ = connect_head(
                        host.port, f"localhost:{origin.port('https')}")
                    connection.close()
                    self.assertEqual(status, 502)
                    self.assertEqual(origin.accepted_connections("https"), 1)
                    self.assertEqual(origin.server_names(), ("localhost",))
                    self.assertEqual(origin.transcript.snapshot(), ())
                    result = wait_for_inspection(host, 0, diagnostic=diagnostic)
                    self.assertEqual(result[2:5], (1, 0, 0))
                    wait_for_active(host, 0)

    def test_client_hello_read_ahead_is_preserved(self):
        with tempfile.TemporaryDirectory(prefix="mapp-inspect-e2e-") as directory, \
                fixture.OriginFixture("inspect-read-ahead-A", "inspection_origin_valid") as origin:
            ca_store, public_ca, origin_ca = self.paths(directory)
            with ProductHost(origin.port("http"), inspect_port=origin.port("https"),
                             origin_ca=origin_ca, ca_store=ca_store, public_ca=public_ca) as host:
                client = EarlyTlsClient(inspection_client_context(public_ca))
                hello = client.first_client_hello()
                connection, status, _ = connect_head(
                    host.port, f"localhost:{origin.port('https')}", early_payload=hello)
                try:
                    self.assertEqual(status, 200)
                    client.handshake(connection)
                    request = (b"GET /binary HTTP/1.1\r\nHost: localhost:"
                               + str(origin.port("https")).encode("ascii")
                               + b"\r\nConnection: close\r\n\r\n")
                    response = client.request(connection, request)
                    self.assertTrue(response.startswith(b"HTTP/1.1 200 "))
                    self.assertTrue(response.endswith(b"\r\n\r\n\x00\xffOK"))
                    self.assertEqual(origin.transcript.snapshot()[0].request_line,
                                     b"GET /binary HTTP/1.1\r\n")
                    self.assertEqual(origin.server_names(), ("localhost",))
                finally:
                    connection.close()
                wait_for_inspection(host, 0)

    def test_inspection_cancellation_rotation_and_passthrough_coexistence(self):
        with tempfile.TemporaryDirectory(prefix="mapp-inspect-e2e-") as directory, \
                fixture.OriginFixture("inspect-lifecycle-A", "inspection_origin_valid") as origin, \
                fixture.OriginFixture("inspect-passthrough-B") as passthrough:
            ca_store, public_ca, origin_ca = self.paths(directory)
            old_ca = Path(directory) / "old-local-ca.crt"
            with ProductHost(origin.port("http"), inspect_port=origin.port("https"),
                             origin_ca=origin_ca, ca_store=ca_store, public_ca=public_ca,
                             passthrough_port=passthrough.port("https")) as host:
                old_ca.write_bytes(public_ca.read_bytes())
                self.assertEqual(host.tunnel_status()[:3], (1, 0, 0))

                # A separate approved CONNECT rule remains an opaque tunnel.
                connection, status, _ = connect_head(
                    host.port, f"localhost:{passthrough.port('https')}")
                try:
                    self.assertEqual(status, 200)
                    with fixture.origin_client_context().wrap_socket(
                            connection, server_hostname="localhost") as tunnel:
                        tunnel.sendall(b"GET /binary HTTP/1.1\r\nHost: localhost\r\n"
                                       b"Connection: close\r\n\r\n")
                        response = http.client.HTTPResponse(tunnel)
                        response.begin()
                        self.assertEqual((response.status, response.read()),
                                         (200, b"\x00\xffOK"))
                finally:
                    connection.close()
                self.assertEqual(len(passthrough.transcript.snapshot()), 1)
                self.assertEqual(origin.transcript.snapshot(), ())
                wait_for_active(host, 0)
                self.assertEqual(host.tunnel_status()[:3], (1, 0, 0))
                self.assertEqual(host.inspection_status(), (1, 0, 0, 0, 0, "none"))

                def held_inspection():
                    tls = inspected_tls_connection(host, origin.port("https"), public_ca)
                    tls.settimeout(fixture.SOCKET_TIMEOUT)
                    tls.sendall(b"GET /hold HTTP/1.1\r\nHost: localhost:"
                                + str(origin.port("https")).encode("ascii")
                                + b"\r\n\r\n")
                    response = http.client.HTTPResponse(tls)
                    response.begin()
                    self.assertEqual((response.status, response.read()), (200, b""))
                    self.assertTrue(origin.held_request_ready.wait(fixture.SOCKET_TIMEOUT))
                    wait_for_active(host, 1)
                    wait_for_inspection(host, 1)
                    return tls

                tls = held_inspection()
                self.assertEqual(host.command("ROTATE", "ROTATE_ERROR"), "ROTATE_ERROR")
                self.assertEqual(public_ca.read_bytes(), old_ca.read_bytes())
                tls.close()
                self.assertTrue(origin.held_peer_closed.wait(fixture.SOCKET_TIMEOUT))
                wait_for_inspection(host, 0)
                wait_for_active(host, 0)

                origin.held_request_ready.clear()
                origin.held_peer_closed.clear()
                tls = held_inspection()
                try:
                    stopped = host.command("STOP", "STOPPED").split()
                    self.assertEqual(stopped[1:], ["forced", "0", "0"])
                    self.assertTrue(origin.held_peer_closed.wait(fixture.SOCKET_TIMEOUT))
                    self.assertEqual(host.inspection_status()[1], 0)
                finally:
                    tls.close()
                fixture.assert_ports_released((host.port,))

                rotated = host.command("ROTATE", "ROTATED").split()
                self.assertEqual(len(rotated), 2)
                self.assertNotEqual(public_ca.read_bytes(), old_ca.read_bytes())
                ready = host.command("RESTART", "READY").split()
                self.assertEqual(ready, ["READY", "running", "0", str(host.port)])
                connection, status, _ = connect_head(
                    host.port, f"localhost:{origin.port('https')}")
                try:
                    self.assertEqual(status, 200)
                    with self.assertRaises(ssl.SSLCertVerificationError):
                        inspection_client_context(old_ca).wrap_socket(
                            connection, server_hostname="localhost")
                finally:
                    connection.close()
                with inspected_tls_connection(host, origin.port("https"), public_ca) as tls:
                    tls.sendall(b"GET /ok HTTP/1.1\r\nHost: localhost:"
                                + str(origin.port("https")).encode("ascii")
                                + b"\r\nConnection: close\r\n\r\n")
                    response = http.client.HTTPResponse(tls)
                    response.begin()
                    self.assertEqual((response.status, response.read()), (200, b"OK"))
                self.assertEqual(len(origin.transcript.snapshot()), 3)
                wait_for_inspection(host, 0)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: proxy-e2e.py <proxy-e2e-host executable>")
    HOST_BINARY = sys.argv.pop()
    unittest.main()
