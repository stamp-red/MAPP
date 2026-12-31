"""Synthetic, loopback-only HTTP CONNECT and SOCKS5 upstream fixtures.

Targets are mapped to explicit numeric loopback endpoints. This module never
resolves a target name or dials an unlisted destination. Credentials and
relayed application bytes are never stored in its transcript.
"""

from __future__ import annotations

import base64
import binascii
import hmac
import ipaddress
import select
import socket
import socketserver
import threading
import time
from dataclasses import dataclass
from typing import Mapping, Optional


HOST = "127.0.0.1"
HANDSHAKE_TIMEOUT = 4.0
MAX_HTTP_HEADER = 16 * 1024
MAX_HTTP_LINE = 4096
RELAY_CHUNK = 16 * 1024
MAX_RELAY_BYTES = 256 * 1024 * 1024
MAX_RELAY_LIFETIME = 120.0


def _port(value: int) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not 1 <= value <= 65535:
        raise ValueError("invalid port")
    return value


def _host(value: str) -> str:
    if not value or len(value) > 253:
        raise ValueError("invalid target host")
    try:
        return ipaddress.ip_address(value).compressed.lower()
    except ValueError:
        raw = value.encode("ascii")
        if any(byte not in b"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-"
               for byte in raw) or value.startswith(".") or value.endswith("."):
            raise ValueError("invalid target host")
        return value.lower()


def _endpoint(value: tuple[str, int]) -> tuple[str, int]:
    address = ipaddress.ip_address(value[0])
    if not address.is_loopback:
        raise ValueError("fixture route must dial a numeric loopback address")
    return address.compressed.lower(), _port(value[1])


def _authority(raw: bytes) -> tuple[str, int]:
    if len(raw) > MAX_HTTP_LINE:
        raise ValueError("authority too long")
    text = raw.decode("ascii")
    if text.startswith("["):
        closing = text.find("]")
        if closing < 0 or text[closing + 1:closing + 2] != ":":
            raise ValueError("bad IPv6 authority")
        host, raw_port = text[1:closing], text[closing + 2:]
        if ipaddress.ip_address(host).version != 6:
            raise ValueError("bad IPv6 authority")
    else:
        if text.count(":") != 1:
            raise ValueError("bad authority")
        host, raw_port = text.rsplit(":", 1)
    if not raw_port or not raw_port.isascii() or not raw_port.isdecimal():
        raise ValueError("bad authority port")
    return _host(host), _port(int(raw_port))


def _exact(connection: socket.socket, count: int) -> bytes:
    if not 0 <= count <= MAX_HTTP_HEADER:
        raise ValueError("bad handshake length")
    result = bytearray()
    while len(result) < count:
        part = connection.recv(count - len(result))
        if not part:
            raise EOFError("client disconnected during handshake")
        result.extend(part)
    return bytes(result)


def _http_lines(connection: socket.socket) -> list[bytes]:
    data = bytearray()
    while not data.endswith(b"\r\n\r\n"):
        if len(data) >= MAX_HTTP_HEADER:
            raise ValueError("HTTP CONNECT headers too large")
        part = connection.recv(1)
        if not part:
            raise EOFError("client disconnected during HTTP CONNECT")
        data.extend(part)
    lines = bytes(data[:-4]).split(b"\r\n")
    if any(len(line) > MAX_HTTP_LINE or b"\x00" in line for line in lines):
        raise ValueError("bad HTTP CONNECT line")
    return lines


@dataclass(frozen=True)
class UpstreamAttempt:
    protocol: str
    target_host: Optional[str]
    target_port: Optional[int]
    auth_ok: bool
    connected: bool
    denial: Optional[str]
    dial_endpoint: Optional[tuple[str, int]]


class UpstreamTranscript:
    def __init__(self):
        self._rows: list[UpstreamAttempt] = []
        self._lock = threading.Lock()

    def append(self, row: UpstreamAttempt) -> None:
        with self._lock:
            self._rows.append(row)

    def snapshot(self) -> tuple[UpstreamAttempt, ...]:
        with self._lock:
            return tuple(self._rows)


class _Server(socketserver.ThreadingMixIn, socketserver.TCPServer):
    daemon_threads = False
    block_on_close = True
    allow_reuse_address = False
    request_queue_size = 8

    def __init__(self, fixture: "UpstreamFixture"):
        self.fixture = fixture
        super().__init__((HOST, 0), _Handler)

    def get_request(self):
        client, address = super().get_request()
        client.settimeout(HANDSHAKE_TIMEOUT)
        self.fixture._register(client, accepted=True)
        return client, address

    def handle_error(self, _request, _address):
        # Test teardown can close an active relay; the transcript is the oracle.
        pass


class _Handler(socketserver.BaseRequestHandler):
    def handle(self):
        try:
            self.server.fixture._serve(self.request)
        finally:
            self.server.fixture._unregister(self.request)


class UpstreamFixture:
    """A test upstream with exact target-to-loopback route mapping.

    protocol is "http-connect" or "socks5". A route maps (target host, port)
    to (numeric loopback IP, port). The fixture rejects its own listener as a
    target or dial endpoint, even when a route explicitly points back to it.
    """

    def __init__(self, protocol: str,
                 routes: Mapping[tuple[str, int], tuple[str, int]], *,
                 username: Optional[str] = None, password: Optional[str] = None,
                 idle_timeout: float = 8.0, stall_handshake: bool = False):
        if protocol not in ("http-connect", "socks5"):
            raise ValueError("unsupported upstream protocol")
        if (username is None) != (password is None):
            raise ValueError("both synthetic credential fields are required")
        if username is not None:
            if not username or ":" in username or not password or \
                    any(char in username + password for char in "\r\n\x00") or \
                    len(username.encode("utf-8")) > 255 or len(password.encode("utf-8")) > 255:
                raise ValueError("invalid synthetic credential")
        if not isinstance(idle_timeout, (int, float)) or not 1 <= idle_timeout <= 30:
            raise ValueError("invalid idle timeout")
        self.protocol = protocol
        self._routes = {(_host(host), _port(port)): _endpoint(endpoint)
                        for (host, port), endpoint in routes.items()}
        self._basic = (username + ":" + password).encode("utf-8") if username else None
        self._username = username.encode("utf-8") if username else None
        self._password = password.encode("utf-8") if password else None
        self.idle_timeout = float(idle_timeout)
        self.stall_handshake = stall_handshake
        self.handshake_reached = threading.Event()
        self.handshake_cancelled = threading.Event()
        self.transcript = UpstreamTranscript()
        self._lock = threading.Lock()
        self._active: set[socket.socket] = set()
        self._accepted = 0
        self._dial_attempts = 0
        self._dialed = 0
        self._premature_bytes = 0
        self._stop = threading.Event()
        self._server: Optional[_Server] = None
        self._thread: Optional[threading.Thread] = None

    def __enter__(self) -> "UpstreamFixture":
        self._server = _Server(self)
        self._thread = threading.Thread(target=self._server.serve_forever,
                                        name=f"fixture-upstream-{self.protocol}")
        self._thread.start()
        return self

    def __exit__(self, _kind, _value, _traceback):
        self.close()

    @property
    def port(self) -> int:
        if self._server is None:
            raise RuntimeError("upstream fixture is not running")
        return self._server.server_address[1]

    def accepted_connections(self) -> int:
        with self._lock:
            return self._accepted

    def dial_attempts(self) -> int:
        with self._lock:
            return self._dial_attempts

    def dialed_connections(self) -> int:
        with self._lock:
            return self._dialed

    def premature_application_bytes(self) -> int:
        """Bytes sent before this fixture answered the upstream handshake."""
        with self._lock:
            return self._premature_bytes

    def _register(self, connection: socket.socket, *, accepted: bool = False) -> None:
        with self._lock:
            self._active.add(connection)
            if accepted:
                self._accepted += 1

    def _unregister(self, connection: socket.socket) -> None:
        with self._lock:
            self._active.discard(connection)

    def close(self) -> None:
        server, thread = self._server, self._thread
        if server is None:
            return
        self._stop.set()
        with self._lock:
            active = tuple(self._active)
        for connection in active:
            try:
                connection.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            connection.close()
        server.shutdown()
        server.server_close()
        if thread is not None:
            thread.join(timeout=HANDSHAKE_TIMEOUT)
            if thread.is_alive():
                raise RuntimeError("upstream fixture listener did not stop")
        self._server = None
        self._thread = None

    def _record(self, target: Optional[tuple[str, int]], auth_ok: bool, connected: bool,
                denial: Optional[str], endpoint: Optional[tuple[str, int]] = None) -> None:
        self.transcript.append(UpstreamAttempt(
            self.protocol, target[0] if target else None, target[1] if target else None,
            auth_ok, connected, denial, endpoint))

    def _route(self, target: tuple[str, int]) -> tuple[Optional[tuple[str, int]], Optional[str]]:
        if target[1] == self.port and target[0] in (HOST, "localhost", "::1"):
            return None, "loop"
        endpoint = self._routes.get(target)
        if endpoint is None:
            return None, "not-allowed"
        if endpoint == (HOST, self.port):
            return None, "loop"
        return endpoint, None

    def _dial(self, endpoint: tuple[str, int]) -> socket.socket:
        address = ipaddress.ip_address(endpoint[0])
        family = socket.AF_INET6 if address.version == 6 else socket.AF_INET
        origin = socket.socket(family, socket.SOCK_STREAM)
        origin.settimeout(HANDSHAKE_TIMEOUT)
        with self._lock:
            self._dial_attempts += 1
        try:
            origin.connect(endpoint)
        except Exception:
            origin.close()
            raise
        self._register(origin)
        with self._lock:
            self._dialed += 1
        return origin

    def _serve(self, client: socket.socket) -> None:
        if self.protocol == "http-connect":
            self._serve_http(client)
        else:
            self._serve_socks(client)

    def _hold_handshake(self, client: socket.socket) -> str:
        """Wait for the product to cancel a deliberately unanswered handshake."""
        self.handshake_reached.set()
        deadline = time.monotonic() + HANDSHAKE_TIMEOUT * 3
        try:
            client.settimeout(0.2)
        except OSError:
            self.handshake_cancelled.set()
            return "cancelled-handshake"
        try:
            while not self._stop.is_set() and time.monotonic() < deadline:
                try:
                    data = client.recv(RELAY_CHUNK)
                except socket.timeout:
                    continue
                except OSError:
                    self.handshake_cancelled.set()
                    return "cancelled-handshake"
                if not data:
                    self.handshake_cancelled.set()
                    return "cancelled-handshake"
                with self._lock:
                    self._premature_bytes += len(data)
        finally:
            try:
                client.settimeout(HANDSHAKE_TIMEOUT)
            except OSError:
                pass
        return "fixture-stopped" if self._stop.is_set() else "fixture-timeout"

    @staticmethod
    def _http_reply(client: socket.socket, status: int) -> None:
        reason = {200: b"Connection Established", 400: b"Bad Request",
                  403: b"Forbidden", 405: b"Method Not Allowed",
                  407: b"Proxy Authentication Required", 502: b"Bad Gateway"}[status]
        challenge = b'Proxy-Authenticate: Basic realm="MAPP fixture"\r\n' if status == 407 else b""
        client.sendall(b"HTTP/1.1 " + str(status).encode("ascii") + b" " + reason +
                       b"\r\n" + challenge + b"Content-Length: 0\r\nConnection: close\r\n\r\n")

    def _serve_http(self, client: socket.socket) -> None:
        target: Optional[tuple[str, int]] = None
        auth_ok = False
        recorded = False

        def record(connected: bool, denial: Optional[str],
                   endpoint: Optional[tuple[str, int]] = None) -> None:
            nonlocal recorded
            if not recorded:
                self._record(target, auth_ok, connected, denial, endpoint)
                recorded = True

        try:
            lines = _http_lines(client)
            parts = lines[0].split(b" ")
            if len(parts) != 3 or parts[2] != b"HTTP/1.1":
                raise ValueError("bad HTTP CONNECT request line")
            if parts[0] != b"CONNECT":
                record(False, "unsupported-method")
                self._http_reply(client, 405)
                return
            target = _authority(parts[1])
            headers: dict[bytes, bytes] = {}
            for line in lines[1:]:
                name, separator, value = line.partition(b":")
                key = name.lower()
                if not separator or not name or key in headers:
                    raise ValueError("invalid or repeated HTTP CONNECT header")
                headers[key] = value.strip(b" \t")
            if b"host" in headers and _authority(headers[b"host"]) != target:
                raise ValueError("HTTP CONNECT Host mismatch")
            supplied = headers.get(b"proxy-authorization")
            if self._basic is None:
                auth_ok = supplied is None
            elif supplied is not None:
                scheme, separator, token = supplied.partition(b" ")
                if separator and scheme.lower() == b"basic":
                    try:
                        auth_ok = hmac.compare_digest(
                            base64.b64decode(token, validate=True), self._basic)
                    except binascii.Error:
                        pass
            if not auth_ok:
                record(False, "authentication")
                self._http_reply(client, 407)
                return
            if self.stall_handshake:
                record(False, self._hold_handshake(client))
                return
            endpoint, denial = self._route(target)
            if endpoint is None:
                record(False, denial)
                self._http_reply(client, 403)
                return
            try:
                origin = self._dial(endpoint)
            except OSError:
                record(False, "connect-failed", endpoint)
                self._http_reply(client, 502)
                return
            record(True, None, endpoint)
            try:
                self._http_reply(client, 200)
                self._relay(client, origin)
            finally:
                self._unregister(origin)
                origin.close()
        except (OSError, EOFError, UnicodeError, ValueError):
            if not recorded:
                record(False, "malformed-or-disconnected")
                try:
                    self._http_reply(client, 400)
                except OSError:
                    pass

    @staticmethod
    def _socks_reply(client: socket.socket, code: int) -> None:
        # BND.ADDR and BND.PORT are inert fixture metadata.
        client.sendall(bytes((5, code, 0, 1, 127, 0, 0, 1, 0, 0)))

    def _serve_socks(self, client: socket.socket) -> None:
        target: Optional[tuple[str, int]] = None
        auth_ok = False
        recorded = False

        def record(connected: bool, denial: Optional[str],
                   endpoint: Optional[tuple[str, int]] = None) -> None:
            nonlocal recorded
            if not recorded:
                self._record(target, auth_ok, connected, denial, endpoint)
                recorded = True

        try:
            version, count = _exact(client, 2)
            if version != 5 or not 1 <= count <= 16:
                raise ValueError("bad SOCKS5 methods")
            methods = _exact(client, count)
            selected = 2 if self._basic is not None else 0
            if selected not in methods:
                client.sendall(b"\x05\xff")
                record(False, "authentication-method")
                return
            client.sendall(bytes((5, selected)))
            if selected == 2:
                version, size = _exact(client, 2)
                if version != 1 or size == 0:
                    raise ValueError("bad SOCKS5 username")
                username = _exact(client, size)
                password_size = _exact(client, 1)[0]
                if password_size == 0:
                    raise ValueError("bad SOCKS5 password")
                password = _exact(client, password_size)
                auth_ok = hmac.compare_digest(username, self._username) & \
                    hmac.compare_digest(password, self._password)
                client.sendall(b"\x01\x00" if auth_ok else b"\x01\x01")
                if not auth_ok:
                    record(False, "authentication")
                    return
            else:
                auth_ok = True
            version, command, reserved, address_type = _exact(client, 4)
            if version != 5 or reserved != 0:
                raise ValueError("bad SOCKS5 request")
            if command != 1:
                record(False, "unsupported-command")
                self._socks_reply(client, 7)
                return
            if address_type == 1:
                host = socket.inet_ntop(socket.AF_INET, _exact(client, 4))
            elif address_type == 3:
                size = _exact(client, 1)[0]
                if size == 0:
                    raise ValueError("empty SOCKS5 domain")
                host = _exact(client, size).decode("ascii")
            elif address_type == 4:
                host = socket.inet_ntop(socket.AF_INET6, _exact(client, 16))
            else:
                record(False, "unsupported-address")
                self._socks_reply(client, 8)
                return
            target = (_host(host), _port(int.from_bytes(_exact(client, 2), "big")))
            if self.stall_handshake:
                record(False, self._hold_handshake(client))
                return
            endpoint, denial = self._route(target)
            if endpoint is None:
                record(False, denial)
                self._socks_reply(client, 2)
                return
            try:
                origin = self._dial(endpoint)
            except OSError:
                record(False, "connect-failed", endpoint)
                self._socks_reply(client, 5)
                return
            record(True, None, endpoint)
            try:
                self._socks_reply(client, 0)
                self._relay(client, origin)
            finally:
                self._unregister(origin)
                origin.close()
        except (OSError, EOFError, UnicodeError, ValueError):
            if not recorded:
                record(False, "malformed-or-disconnected")
                try:
                    self._socks_reply(client, 1)
                except OSError:
                    pass

    def _relay(self, client: socket.socket, origin: socket.socket) -> None:
        client.settimeout(self.idle_timeout)
        origin.settimeout(self.idle_timeout)
        readers = [client, origin]
        totals = {client: 0, origin: 0}
        idle_deadline = time.monotonic() + self.idle_timeout
        lifetime_deadline = time.monotonic() + MAX_RELAY_LIFETIME
        while readers and not self._stop.is_set():
            now = time.monotonic()
            if now >= idle_deadline or now >= lifetime_deadline:
                return
            try:
                ready, _, _ = select.select(readers, [], [], 0.2)
            except (OSError, ValueError):
                return
            for source in ready:
                sink = origin if source is client else client
                try:
                    data = source.recv(RELAY_CHUNK)
                except OSError:
                    return
                if not data:
                    readers.remove(source)
                    try:
                        sink.shutdown(socket.SHUT_WR)
                    except OSError:
                        pass
                    continue
                totals[source] += len(data)
                if totals[source] > MAX_RELAY_BYTES:
                    return
                try:
                    sink.sendall(data)
                except OSError:
                    return
                idle_deadline = time.monotonic() + self.idle_timeout
