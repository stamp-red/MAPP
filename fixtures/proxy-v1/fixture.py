"""Offline, test-only origin and client fixtures for proxy acceptance tests.

This module never binds beyond IPv4 loopback and does not implement a proxy.
Future product tests can send its client traffic through mapp_proxy and inspect
the origin's per-project transcript.
"""

from __future__ import annotations

import base64
import gzip
import http.client
import json
import socket
import ssl
import sys
import threading
import time
from dataclasses import dataclass
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Optional


HOST = "127.0.0.1"
MAX_BODY = 64 * 1024
SOCKET_TIMEOUT = 4.0
FIXTURE_ROOT = Path(__file__).resolve().parent
LARGE_BODY_SIZE = 2 * 1024 * 1024 + 65537
LARGE_BODY_LIMIT = 3 * 1024 * 1024
SLOW_RESPONSE_SIZE = 64 * 1024 * 1024
STREAM_CHUNK = 16 * 1024
OVER_TRANSFER_LIMIT_LENGTH = 128 * 1024 * 1024 + 1


def large_binary_body() -> bytes:
    """Deterministic binary data larger than the product's old body limit."""
    pattern = bytes(range(256))
    return (pattern * (LARGE_BODY_SIZE // len(pattern) + 1))[:LARGE_BODY_SIZE]


@dataclass(frozen=True)
class ReceivedRequest:
    project: str
    transport: str
    request_line: bytes
    headers: tuple[tuple[str, str], ...]
    body: bytes
    wire_body: bytes
    trailers: tuple[tuple[str, str], ...]

    def normalized(self, ports: tuple[int, ...]) -> dict:
        """Return a portable evidence record; the live object keeps exact bytes."""
        def replace_port(value: str) -> str:
            for port in sorted(ports, key=lambda candidate: len(str(candidate)), reverse=True):
                value = value.replace(f"{HOST}:{port}", f"{HOST}:<port>")
            return value

        return {
            "project": self.project,
            "transport": self.transport,
            "request_line": replace_port(self.request_line.decode("latin-1")),
            "headers": [[name, replace_port(value)] for name, value in self.headers],
            "body_base64": base64.b64encode(self.body).decode("ascii"),
            "wire_body_base64": base64.b64encode(self.wire_body).decode("ascii"),
            "trailers": [list(item) for item in self.trailers],
        }


class Transcript:
    def __init__(self, project: str):
        if not project or any(char in project for char in "/\\\0"):
            raise ValueError("project must be a nonempty local label")
        self.project = project
        self._requests: list[ReceivedRequest] = []
        self._lock = threading.Lock()

    def append(self, request: ReceivedRequest) -> None:
        if request.project != self.project:
            raise ValueError("cross-project request")
        with self._lock:
            self._requests.append(request)

    def snapshot(self) -> tuple[ReceivedRequest, ...]:
        with self._lock:
            return tuple(self._requests)

    def normalized(self, ports: tuple[int, ...]) -> list[dict]:
        return [request.normalized(ports) for request in self.snapshot()]

    def write_json(self, path: Path, ports: tuple[int, ...]) -> None:
        path.write_text(json.dumps(self.normalized(ports), indent=2) + "\n", encoding="utf-8")


def tls_roles() -> dict:
    """Paths and intended uses of separate synthetic TLS credentials."""
    metadata = json.loads((FIXTURE_ROOT / "tls-roles.json").read_text(encoding="utf-8"))
    for role in metadata["roles"].values():
        role["certificate"] = FIXTURE_ROOT / role["certificate"]
        role["private_key"] = FIXTURE_ROOT / role["private_key"]
        if "trust_certificate" in role:
            role["trust_certificate"] = FIXTURE_ROOT / role["trust_certificate"]
    return metadata


def inspection_origin_roles() -> dict:
    """Additional fixed, public test credentials for MAP-181 origin checks."""
    ca = FIXTURE_ROOT / "origin-inspection-ca-test.crt"
    roles = {}
    for label in ("valid", "expired", "wrong-host", "untrusted"):
        name = f"origin-inspection-{label}-test"
        roles[f"inspection_origin_{label.replace('-', '_')}"] = {
            "certificate": FIXTURE_ROOT / (name + ".crt"),
            "private_key": FIXTURE_ROOT / (name + ".key"),
            "trust_certificate": ca,
        }
    return roles


def origin_client_context() -> ssl.SSLContext:
    """Verify the fixture origin using only its dedicated test CA."""
    role = tls_roles()["roles"]["origin"]
    context = ssl.create_default_context(cafile=str(role["trust_certificate"]))
    context.check_hostname = True
    return context


def remote_proxy_client_context() -> ssl.SSLContext:
    """Stage explicit proxy trust and client identity for future mTLS tests."""
    roles = tls_roles()["roles"]
    context = ssl.create_default_context(cafile=str(roles["proxy_server"]["certificate"]))
    context.load_cert_chain(str(roles["mtls_client"]["certificate"]),
                            str(roles["mtls_client"]["private_key"]))
    context.check_hostname = True
    return context


class _OriginServer(ThreadingHTTPServer):
    daemon_threads = False
    block_on_close = True
    request_queue_size = 8

    def __init__(self, fixture: "OriginFixture", transport: str):
        self.fixture = fixture
        self.transport = transport
        self.tls_context: Optional[ssl.SSLContext] = None
        if transport == "https":
            role = (tls_roles()["roles"] | inspection_origin_roles())[fixture.tls_role]
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.load_cert_chain(str(role["certificate"]), str(role["private_key"]))
            if fixture.require_client_certificate:
                context.load_verify_locations(
                    cafile=str(FIXTURE_ROOT / "mtls-client-test.crt"))
                context.verify_mode = ssl.CERT_REQUIRED
            context.set_servername_callback(
                lambda _socket, server_name, _context: fixture._record_sni(server_name))
            self.tls_context = context
        super().__init__((HOST, 0), _OriginHandler)

    def get_request(self):
        connection, address = super().get_request()
        # Count the raw TCP accept before TLS, including failed handshakes.
        # A transcript only counts parsed HTTP requests and cannot prove that
        # a denied proxy request made no upstream connection.
        self.fixture._record_accept(self.transport)
        connection.settimeout(SOCKET_TIMEOUT)
        if self.tls_context is None:
            return connection, address
        try:
            secured = self.tls_context.wrap_socket(connection, server_side=True)
            if self.fixture.require_client_certificate and secured.getpeercert(binary_form=True):
                self.fixture._record_client_certificate()
            return secured, address
        except Exception:
            connection.close()
            raise

    def handle_error(self, request, client_address):
        # Product cancellation can close a TLS socket while the fixture's
        # standard-library HTTP handler is waiting for another request.
        error = sys.exc_info()[1]
        if isinstance(error, (BrokenPipeError, ConnectionResetError,
                              ConnectionAbortedError)):
            return
        super().handle_error(request, client_address)


class _OriginHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "MAPPFixture/1"
    sys_version = ""

    def log_message(self, *_args):
        pass

    def date_time_string(self, _timestamp=None):
        return "Thu, 01 Jan 1970 00:00:00 GMT"

    def setup(self):
        super().setup()
        self.connection.settimeout(SOCKET_TIMEOUT)

    def do_GET(self):
        self._respond()

    def do_HEAD(self):
        self._respond()

    def do_POST(self):
        self._respond()

    def _read_body(self, *, large_upload: bool = False):
        limit = LARGE_BODY_LIMIT if large_upload else MAX_BODY
        transfer = self.headers.get("Transfer-Encoding", "").lower()
        if transfer:
            if transfer != "chunked" or self.headers.get("Content-Length") is not None:
                raise ValueError("ambiguous or unsupported request framing")
            decoded = bytearray()
            wire = bytearray()
            trailers = []
            while True:
                size_line = self.rfile.readline(128)
                if not size_line.endswith(b"\r\n"):
                    raise ValueError("invalid chunk size line")
                wire.extend(size_line)
                size = int(size_line.split(b";", 1)[0].strip(), 16)
                if size > limit - len(decoded):
                    raise ValueError("request body exceeds fixture limit")
                if size == 0:
                    while True:
                        line = self.rfile.readline(512)
                        wire.extend(line)
                        if line == b"\r\n":
                            return bytes(decoded), bytes(wire), tuple(trailers)
                        if not line.endswith(b"\r\n") or b":" not in line:
                            raise ValueError("invalid trailer")
                        name, value = line[:-2].split(b":", 1)
                        trailers.append((name.decode("latin-1"), value.lstrip().decode("latin-1")))
                        if len(trailers) > 16:
                            raise ValueError("too many trailers")
                part = self.rfile.read(size + 2)
                if len(part) != size + 2 or not part.endswith(b"\r\n"):
                    raise ValueError("incomplete chunk")
                decoded.extend(part[:-2])
                wire.extend(part)
                if large_upload and decoded:
                    self.server.fixture.first_upload_chunk.set()
        length_text = self.headers.get("Content-Length")
        if length_text is None:
            return b"", b"", ()
        length = int(length_text)
        if length < 0 or length > limit:
            raise ValueError("request body exceeds fixture limit")
        if large_upload:
            body = bytearray()
            while len(body) < length:
                part = self.rfile.read(min(STREAM_CHUNK, length - len(body)))
                if not part:
                    raise ValueError("incomplete request body")
                body.extend(part)
                self.server.fixture.first_upload_chunk.set()
            body = bytes(body)
        else:
            body = self.rfile.read(length)
            if len(body) != length:
                raise ValueError("incomplete request body")
        return body, body, ()

    def _respond(self):
        path = self.path.split("?", 1)[0]
        if path == "/large-upload":
            # The product's five-second idle timeout must fire before this
            # origin gives up on a deliberately incomplete upload.
            self.connection.settimeout(SOCKET_TIMEOUT * 2)
        try:
            body, wire_body, trailers = self._read_body(large_upload=path == "/large-upload")
        except (ValueError, OSError, TimeoutError):
            self.send_error(400, "Invalid fixture request")
            self.close_connection = True
            return
        if path == "/large-upload":
            self.connection.settimeout(SOCKET_TIMEOUT)
        fixture = self.server.fixture
        fixture.transcript.append(ReceivedRequest(
            project=fixture.project,
            transport=self.server.transport,
            request_line=self.raw_requestline,
            headers=tuple(self.headers.raw_items()),
            body=body,
            wire_body=wire_body,
            trailers=trailers,
        ))
        if path == "/large-binary":
            result = large_binary_body()
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(len(result)))
            self.send_header("Connection", "close")
            self.end_headers()
            if self.command != "HEAD":
                if self.path.endswith("?gate=first-chunk"):
                    try:
                        self.wfile.write(result[:STREAM_CHUNK])
                        self.wfile.flush()
                        fixture.first_download_chunk_sent.set()
                        if fixture.release_download.wait(SOCKET_TIMEOUT):
                            self.wfile.write(result[STREAM_CHUNK:])
                    except (BrokenPipeError, ConnectionResetError, ssl.SSLError):
                        pass
                else:
                    self.wfile.write(result)
            self.close_connection = True
            return
        if path == "/encoded-binary":
            result = gzip.compress(b"MAPP synthetic binary\x00\xff" * 128, mtime=0)
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Encoding", "gzip")
            self.send_header("Content-Length", str(len(result)))
            self.send_header("Connection", "close")
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(result)
            self.close_connection = True
            return
        if path == "/slow-stream":
            self._slow_stream(fixture)
            return
        if path in ("/events", "/events-ows"):
            self._stream_events(fixture, padded_media=path == "/events-ows")
            return
        if path == "/hold":
            self._hold_until_peer_closes(fixture)
            return
        if path == "/disconnect":
            self.send_response(200)
            self.send_header("Content-Length", "12")
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(b"part")
            self.wfile.flush()
            self.close_connection = True
            self.connection.shutdown(socket.SHUT_RDWR)
            return
        if path == "/response-9-interim":
            # A finite owned malformed peer probes the HTTP/2 bridge's
            # informational-response work bound without an external target.
            interim = b"HTTP/1.1 103 Early Hints\r\n\r\n"
            self.connection.sendall(
                interim * 9 + b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\n"
                b"Connection: close\r\n\r\nOK")
            self.close_connection = True
            return
        if path == "/response-trailer":
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Transfer-Encoding", "chunked")
            self.send_header("Trailer", "X-End")
            self.send_header("Connection", "close")
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(b"5\r\nhello\r\n0\r\nX-End: yes\r\n\r\n")
                self.wfile.flush()
            self.close_connection = True
            return
        if path == "/response-close-delimited":
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Connection", "close")
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(b"CLOSE-BODY")
                self.wfile.flush()
            self.close_connection = True
            return
        if path == "/response-empty-chunked":
            self.send_response(200)
            self.send_header("Transfer-Encoding", "chunked")
            self.send_header("Connection", "close")
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(b"0\r\n\r\n")
                self.wfile.flush()
            self.close_connection = True
            return
        if path == "/response-304-chunked":
            self.send_response(304)
            self.send_header("Transfer-Encoding", "chunked")
            self.send_header("Trailer", "X-End")
            self.send_header("Connection", "close")
            self.end_headers()
            self.close_connection = True
            return
        if path in ("/response-head-huge-length", "/response-304-huge-length"):
            self.send_response(200 if path == "/response-head-huge-length" else 304)
            self.send_header("Content-Length", str(OVER_TRANSFER_LIMIT_LENGTH))
            self.send_header("Connection", "close")
            self.end_headers()
            self.close_connection = True
            return
        if path == "/response-extra":
            if self.command != "HEAD":
                # One TCP write reliably puts the forged response in the
                # proxy parser's read-ahead buffer, not just the kernel queue.
                self.connection.sendall(
                    b"HTTP/1.1 200 OK\r\nContent-Length: 3\r\n"
                    b"Connection: close\r\n\r\nONE"
                    b"HTTP/1.1 299 Fake\r\nContent-Length: 4\r\n"
                    b"Connection: close\r\n\r\nFAKE")
            self.close_connection = True
            return
        if path == "/response-framing":
            self.send_response(200)
            self.send_header("Content-Length", "2")
            self.send_header("Connection", "Content-Length")
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(b"OK")
                self.wfile.flush()
            self.close_connection = True
            return
        if path == "/response-comma-length":
            self.send_response(200)
            self.send_header("Content-Length", "2, 2")
            self.send_header("Connection", "close")
            self.end_headers()
            if self.command != "HEAD":
                self.wfile.write(b"OK")
                self.wfile.flush()
            self.close_connection = True
            return
        if path == "/response-secret-trailer":
            self.send_response(200)
            self.send_header("Transfer-Encoding", "chunked")
            self.send_header("Trailer", "Proxy-Authenticate")
            self.send_header("Connection", "close")
            self.end_headers()
            if self.command != "HEAD":
                try:
                    self.wfile.write(
                        b"2\r\nOK\r\n0\r\nProxy-Authenticate: Basic fixture-only\r\n\r\n")
                    self.wfile.flush()
                except (BrokenPipeError, ConnectionResetError, ssl.SSLError):
                    pass  # The proxy may reject after reading the response headers.
            self.close_connection = True
            return
        responses = {
            "/ok": (200, b"OK"),
            "/rewrite-owned": (200, b"A"),
            "/upload": (201, b"UPLOADED"),
            "/large-upload": (201, b"UPLOADED"),
            "/cookie": (200, b"COOKIE"),
            "/repeat": (200, b"REPEATED"),
            "/binary": (200, b"\x00\xffOK"),
        }
        status, result = responses.get(path, (404, b"NOT FOUND"))
        self.send_response(status)
        if path == "/cookie":
            self.send_header("Set-Cookie", "a=1; HttpOnly")
            self.send_header("Set-Cookie", "b=two; HttpOnly")
        if path == "/repeat":
            self.send_header("X-Repeat", "first")
            self.send_header("X-Repeat", "second")
        if path == "/rewrite-owned":
            self.send_header("X-Owned-Response", "A")
        self.send_header("Content-Type", "application/octet-stream" if path == "/binary" else "text/plain")
        self.send_header("Content-Length", str(len(result)))
        self.send_header("Connection", "close")
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(result)
        self.close_connection = True

    def _slow_stream(self, fixture: "OriginFixture"):
        """Send a bounded large body in chunks to exercise client backpressure."""
        self.connection.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, STREAM_CHUNK)
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(SLOW_RESPONSE_SIZE))
        self.send_header("Connection", "close")
        self.end_headers()
        chunk = bytes(range(256)) * (STREAM_CHUNK // 256)
        try:
            for _ in range(SLOW_RESPONSE_SIZE // STREAM_CHUNK):
                self.wfile.write(chunk)
            self.wfile.flush()
            fixture.slow_response_finished.set()
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError,
                socket.timeout, ssl.SSLError):
            fixture.slow_response_cancelled.set()
        finally:
            self.close_connection = True

    def _stream_events(self, fixture: "OriginFixture", padded_media: bool = False):
        self.send_response(200)
        self.send_header("Content-Type", "Text/Event-Stream ; charset=utf-8"
                         if padded_media else "text/event-stream")
        self.send_header("Transfer-Encoding", "chunked")
        self.send_header("Connection", "close")
        self.end_headers()

        def chunk(data: bytes):
            self.wfile.write(f"{len(data):x}\r\n".encode("ascii") + data + b"\r\n")
            self.wfile.flush()

        try:
            chunk(b"data: one\n\n")
            fixture.first_event_sent.set()
            if fixture.release_events.wait(SOCKET_TIMEOUT):
                chunk(b"data: two\n\n")
                self.wfile.write(b"0\r\n\r\n")
                self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError, ssl.SSLError):
            pass
        finally:
            self.close_connection = True

    def _hold_until_peer_closes(self, fixture: "OriginFixture"):
        """Keep an owned TLS origin leg open to observe tunnel cancellation."""
        self.send_response(200)
        self.send_header("Content-Length", "0")
        self.end_headers()
        self.wfile.flush()
        fixture.held_request_ready.set()
        self.connection.settimeout(0.2)
        deadline = time.monotonic() + SOCKET_TIMEOUT * 2
        try:
            while not fixture.release_events.is_set() and time.monotonic() < deadline:
                try:
                    if self.connection.recv(1) == b"":
                        fixture.held_peer_closed.set()
                        break
                except socket.timeout:
                    continue
                except OSError:
                    fixture.held_peer_closed.set()
                    break
        finally:
            self.close_connection = True


class OriginFixture:
    """Two local origins sharing one isolated project transcript."""

    def __init__(self, project: str, tls_role: str = "origin",
                 require_client_certificate: bool = False):
        self.project = project
        self.tls_role = tls_role
        self.require_client_certificate = require_client_certificate
        self.transcript = Transcript(project)
        self.first_event_sent = threading.Event()
        self.release_events = threading.Event()
        self.first_upload_chunk = threading.Event()
        self.first_download_chunk_sent = threading.Event()
        self.release_download = threading.Event()
        self.slow_response_finished = threading.Event()
        self.slow_response_cancelled = threading.Event()
        self.held_request_ready = threading.Event()
        self.held_peer_closed = threading.Event()
        self._accept_counts = {"http": 0, "https": 0}
        self._accept_lock = threading.Lock()
        self._server_names: list[Optional[str]] = []
        self._client_certificate_count = 0
        self._servers: dict[str, _OriginServer] = {}
        self._threads: list[threading.Thread] = []
        self._started: set[str] = set()
        self.released_ports: tuple[int, ...] = ()

    def __enter__(self) -> "OriginFixture":
        try:
            for transport in ("http", "https"):
                server = _OriginServer(self, transport)
                self._servers[transport] = server
                thread = threading.Thread(target=server.serve_forever, name=f"fixture-{self.project}-{transport}")
                thread.start()
                self._threads.append(thread)
                self._started.add(transport)
            return self
        except Exception:
            self.close()
            raise

    def __exit__(self, _kind, _value, _traceback):
        self.close()

    def port(self, transport: str) -> int:
        return self._servers[transport].server_port

    def ports(self) -> tuple[int, ...]:
        return tuple(server.server_port for server in self._servers.values())

    def _record_accept(self, transport: str) -> None:
        with self._accept_lock:
            self._accept_counts[transport] += 1

    def accepted_connections(self, transport: str) -> int:
        """Raw origin TCP accepts, including connections without an HTTP row."""
        with self._accept_lock:
            return self._accept_counts[transport]

    def _record_sni(self, server_name: Optional[str]) -> None:
        with self._accept_lock:
            self._server_names.append(server_name)

    def server_names(self) -> tuple[Optional[str], ...]:
        """Observed origin TLS SNI, including handshakes rejected by a client."""
        with self._accept_lock:
            return tuple(self._server_names)

    def _record_client_certificate(self) -> None:
        with self._accept_lock:
            self._client_certificate_count += 1

    def accepted_client_certificates(self) -> int:
        """Count origin TLS handshakes that supplied the trusted test identity."""
        with self._accept_lock:
            return self._client_certificate_count

    def close(self) -> None:
        if not self._servers:
            return
        self.release_events.set()
        self.release_download.set()
        self.released_ports = self.ports()
        for transport, server in self._servers.items():
            if transport in self._started:
                server.shutdown()
            server.server_close()
            if server.socket.fileno() != -1:
                raise RuntimeError("fixture listener socket did not close")
        for thread in self._threads:
            thread.join(timeout=SOCKET_TIMEOUT)
            if thread.is_alive():
                raise RuntimeError("fixture server did not stop")
        self._servers.clear()
        self._threads.clear()
        self._started.clear()


def _exchange(connection, method: str, target: str, origin_port: int,
              headers: tuple[tuple[str, str], ...], body: bytes):
    try:
        connection.putrequest(method, target, skip_host=True, skip_accept_encoding=True)
        connection.putheader("Host", f"{HOST}:{origin_port}")
        for name, value in headers:
            connection.putheader(name, value)
        if body and not any(name.lower() in ("content-length", "transfer-encoding") for name, _ in headers):
            connection.putheader("Content-Length", str(len(body)))
        connection.endheaders(body)
        response = connection.getresponse()
        result = response.read() if method != "HEAD" else b""
        return response.status, tuple(response.getheaders()), result
    finally:
        connection.close()


def request_once(fixture: OriginFixture, transport: str, method: str, path: str,
                 headers: tuple[tuple[str, str], ...] = (), body: bytes = b""):
    """Send one origin-form HTTP request and return (status, ordered headers, body)."""
    port = fixture.port(transport)
    connection_type = http.client.HTTPSConnection if transport == "https" else http.client.HTTPConnection
    kwargs = {"timeout": SOCKET_TIMEOUT}
    if transport == "https":
        kwargs["context"] = origin_client_context()
    connection = connection_type(HOST, port, **kwargs)
    return _exchange(connection, method, path, port, headers, body)


def request_via_proxy_once(fixture: OriginFixture, transport: str, proxy_port: int,
                           method: str, path: str,
                           headers: tuple[tuple[str, str], ...] = (), body: bytes = b"",
                           proxy_headers: tuple[tuple[str, str], ...] = ()):
    """Use an explicitly configured local proxy; future tests supply mapp_proxy.

    HTTP sends an absolute-form target. HTTPS sends CONNECT, then verifies the
    origin certificate inside that tunnel. This helper does not support remote
    outer mTLS; that role is reserved for the later service acceptance gate.
    """
    if not 1 <= proxy_port <= 65535:
        raise ValueError("proxy_port must name an explicit local listener")
    origin_port = fixture.port(transport)
    if transport == "http":
        connection = http.client.HTTPConnection(HOST, proxy_port, timeout=SOCKET_TIMEOUT)
        target = f"http://{HOST}:{origin_port}{path}"
        return _exchange(connection, method, target, origin_port, proxy_headers + headers, body)
    if transport == "https":
        connection = http.client.HTTPSConnection(HOST, proxy_port, timeout=SOCKET_TIMEOUT,
                                                 context=origin_client_context())
        connection.set_tunnel(HOST, origin_port, headers=dict(proxy_headers))
        return _exchange(connection, method, path, origin_port, headers, body)
    raise ValueError("transport must be http or https")


class RawEchoFixture:
    """One owned TCP target for exact opaque relay checks, not MAPP history."""

    def __init__(self, expected: bytes):
        if not expected or len(expected) > MAX_BODY:
            raise ValueError("expected echo payload must be bounded and nonempty")
        self.expected = expected
        self.received = b""
        self.received_event = threading.Event()
        self.peer_closed = threading.Event()
        self._stop = threading.Event()
        self._lock = threading.Lock()
        self._accepted = 0
        self._connection: Optional[socket.socket] = None
        self._listener: Optional[socket.socket] = None
        self._thread: Optional[threading.Thread] = None
        self.port = 0

    @property
    def accepted_connections(self) -> int:
        with self._lock:
            return self._accepted

    def __enter__(self) -> "RawEchoFixture":
        self._listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._listener.bind((HOST, 0))
        self._listener.listen(1)
        self._listener.settimeout(0.2)
        self.port = self._listener.getsockname()[1]
        self._thread = threading.Thread(target=self._serve, name="fixture-raw-echo")
        self._thread.start()
        return self

    def __exit__(self, _kind, _value, _traceback):
        self.close()

    def _serve(self):
        assert self._listener is not None
        listener = self._listener
        while not self._stop.is_set():
            try:
                connection, _address = listener.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with connection:
                with self._lock:
                    self._accepted += 1
                    self._connection = connection
                connection.settimeout(0.2)
                data = bytearray()
                deadline = time.monotonic() + SOCKET_TIMEOUT
                while (len(data) < len(self.expected) and not self._stop.is_set() and
                       time.monotonic() < deadline):
                    try:
                        part = connection.recv(len(self.expected) - len(data))
                    except socket.timeout:
                        continue
                    except OSError:
                        break
                    if not part:
                        self.peer_closed.set()
                        break
                    data.extend(part)
                self.received = bytes(data)
                self.received_event.set()
                if self.received == self.expected:
                    try:
                        connection.sendall(self.received)
                    except OSError:
                        pass
                while not self._stop.is_set():
                    try:
                        if connection.recv(1) == b"":
                            self.peer_closed.set()
                            break
                    except socket.timeout:
                        continue
                    except OSError:
                        self.peer_closed.set()
                        break
                with self._lock:
                    self._connection = None

    def close(self):
        self._stop.set()
        with self._lock:
            connection = self._connection
        if connection is not None:
            try:
                connection.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        if self._listener is not None:
            self._listener.close()
            self._listener = None
        if self._thread is not None:
            self._thread.join(timeout=SOCKET_TIMEOUT)
            if self._thread.is_alive():
                raise RuntimeError("raw echo origin did not stop")
            self._thread = None


def assert_ports_released(ports: tuple[int, ...]) -> None:
    """Start a new listener on every released address within a short bound.

    Call this after the owning fixture has closed its sockets and joined its
    server threads. Windows may time out when probing a closed TCP port, so a
    negative connect result is not used to infer that the old socket closed.
    """
    for port in ports:
        deadline = time.monotonic() + 2.0
        while True:
            try:
                with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
                    probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                    probe.bind((HOST, port))
                    probe.listen(1)
                    probe.settimeout(0.5)
                    with socket.create_connection((HOST, port), timeout=0.5):
                        accepted, _ = probe.accept()
                        accepted.close()
                break
            except OSError:
                if time.monotonic() >= deadline:
                    raise
                time.sleep(0.05)
