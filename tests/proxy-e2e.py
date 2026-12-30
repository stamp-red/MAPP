"""Real MAP-178 loopback client -> MAPP -> owned HTTP origin acceptance.

The host executable links the product mapp_proxy library. This test never uses
the fixture's stub HeaderProbe and never treats an origin transcript as MAPP
live history. HTTPS inspection and live history have separate future gates.
"""

from __future__ import annotations

import queue
import http.client
import socket
import subprocess
import sys
import threading
import time
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "fixtures" / "proxy-v1"))
import fixture  # noqa: E402


PROJECT_ID = "a" * 32
TEST_TOKEN = "0123456789abcdef" * 4  # Public synthetic test credential.
VALID_AUTH = (("Proxy-Authorization", "Bearer " + TEST_TOKEN),)
HOST_BINARY = ""


class ProductHost:
    """Own the real C++ listener in a separate process with bounded cleanup."""

    def __init__(self, origin_port: int):
        self.process = subprocess.Popen(
            [HOST_BINARY, str(origin_port)], stdin=subprocess.PIPE,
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


class RealProductHttpTests(unittest.TestCase):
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
                                + b"Content-Length: 1048577\r\n\r\n")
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


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: proxy-e2e.py <proxy-e2e-host executable>")
    HOST_BINARY = sys.argv.pop()
    unittest.main()
