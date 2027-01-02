"""Owned WebSocket echo and independent framed client through the actual MAPP CLI."""

from __future__ import annotations

import base64
import hashlib
import importlib.util
import json
import queue
import socket
import ssl
import struct
import subprocess
import sys
import threading
import time
import unittest
import zlib
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("proxy_product_http", ROOT / "tests" /
                                              "proxy-product-e2e.py")
assert spec and spec.loader
http_product = importlib.util.module_from_spec(spec)
spec.loader.exec_module(http_product)
fixture = http_product.fixture
TOKEN = http_product.TOKEN
TIMEOUT = fixture.SOCKET_TIMEOUT


def receive_exact(connection: socket.socket, count: int) -> bytes:
    result = bytearray()
    while len(result) < count:
        chunk = connection.recv(count - len(result))
        if not chunk:
            raise EOFError("owned WebSocket socket closed")
        result.extend(chunk)
    return bytes(result)


def receive_header(connection: socket.socket) -> bytes:
    result = bytearray()
    while not result.endswith(b"\r\n\r\n"):
        if len(result) >= 8192:
            raise ValueError("owned WebSocket header exceeds fixture limit")
        result.extend(receive_exact(connection, 1))
    return bytes(result)


def frame(opcode: int, payload: bytes, *, masked: bool, fin: bool = True,
          rsv1: bool = False) -> bytes:
    first = (0x80 if fin else 0) | (0x40 if rsv1 else 0) | opcode
    length = len(payload)
    second = 0x80 if masked else 0
    if length < 126:
        prefix = bytes([first, second | length])
    elif length <= 65535:
        prefix = bytes([first, second | 126]) + struct.pack("!H", length)
    else:
        prefix = bytes([first, second | 127]) + struct.pack("!Q", length)
    if not masked:
        return prefix + payload
    # A fixed test mask makes the fictional frame deterministic; the product
    # still has to parse and re-mask the independent outbound hop correctly.
    key = b"\x12\x34\x56\x78"
    return prefix + key + bytes(value ^ key[index % 4]
                                for index, value in enumerate(payload))


def receive_wire_frame(connection: socket.socket) -> tuple[int, bool, bytes, bool]:
    first, second = receive_exact(connection, 2)
    opcode = first & 15
    fin = bool(first & 0x80)
    rsv1 = bool(first & 0x40)
    size = second & 127
    if size == 126:
        size = struct.unpack("!H", receive_exact(connection, 2))[0]
    elif size == 127:
        size = struct.unpack("!Q", receive_exact(connection, 8))[0]
    if size > 2 * 1024 * 1024:
        raise ValueError("owned fixture frame exceeds bounded limit")
    mask = receive_exact(connection, 4) if second & 0x80 else None
    payload = receive_exact(connection, size)
    if mask:
        payload = bytes(value ^ mask[index % 4]
                        for index, value in enumerate(payload))
    return opcode, fin, payload, rsv1


def receive_frame(connection: socket.socket) -> tuple[int, bool, bytes]:
    opcode, fin, payload, rsv1 = receive_wire_frame(connection)
    if rsv1:
        raise AssertionError("unexpected compression on an unnegotiated client hop")
    return opcode, fin, payload


def receive_message(connection: socket.socket) -> tuple[int, bytes]:
    opcode, fin, payload = receive_frame(connection)
    result = bytearray(payload)
    while not fin:
        continuation, fin, part = receive_frame(connection)
        if continuation != 0:
            raise AssertionError("expected continued owned logical message")
        result.extend(part)
    return opcode, bytes(result)


def expect_oversized_close(connection: socket.socket) -> None:
    """Accept a WS close or socket termination, never a silent open socket."""
    try:
        kind, _, _ = receive_frame(connection)
        assert kind == 8, "oversized message must not be forwarded"
    except (EOFError, ConnectionResetError, ConnectionAbortedError, BrokenPipeError):
        pass


class OwnedEcho:
    def __init__(self, tls: bool, compress: bool = False,
                 tls_role: str = "inspection_origin_valid",
                 subprotocol: str | None = None, burst: bool = False,
                 response_padding: int = 0, response_padding_byte: bytes = b"z",
                 response_header_size: int | None = None,
                 response_split_tail: bool = False,
                 response_preface: bytes = b"", response_interim: bytes = b""):
        self.tls = tls
        self.compress = compress
        self.tls_role = tls_role
        self.subprotocol = subprotocol
        self.burst = burst
        self.response_padding = response_padding
        self.response_padding_byte = response_padding_byte
        self.response_header_size = response_header_size
        self.response_split_tail = response_split_tail
        self.response_preface = response_preface
        self.response_interim = response_interim
        self.burst_blocked = threading.Event()
        self.burst_frames = 0
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(8)
        self.listener.settimeout(0.2)
        self.port_number = self.listener.getsockname()[1]
        self.stop_event = threading.Event()
        self.accepts = 0
        self.handshakes = 0
        self.handshake_headers: queue.Queue[bytes] = queue.Queue()
        self.response_headers: queue.Queue[bytes] = queue.Queue()
        self.messages: queue.Queue[tuple[int, bytes]] = queue.Queue()
        self.closes: queue.Queue[bytes] = queue.Queue()
        self.pongs: queue.Queue[bytes] = queue.Queue()
        self.compressed_messages: queue.Queue[bool] = queue.Queue()
        self.errors: queue.Queue[Exception] = queue.Queue()
        self.workers: list[threading.Thread] = []
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def port(self, kind: str) -> int:
        return self.port_number

    def run(self):
        role = fixture.inspection_origin_roles()[self.tls_role]
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(str(role["certificate"]), str(role["private_key"]))
        while not self.stop_event.is_set():
            try:
                raw, _ = self.listener.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            self.accepts += 1
            worker = threading.Thread(target=self.handle, args=(raw, context), daemon=True)
            self.workers.append(worker)
            worker.start()

    def handle(self, raw: socket.socket, context: ssl.SSLContext):
        try:
            raw.settimeout(TIMEOUT)
            connection = context.wrap_socket(raw, server_side=True) if self.tls else raw
            with connection:
                request = receive_header(connection)
                self.handshakes += 1
                self.handshake_headers.put(request)
                lines = request.decode("ascii").split("\r\n")
                assert lines[0] == "GET /echo HTTP/1.1", lines[0]
                fields = dict(line.split(": ", 1) for line in lines[1:] if line)
                assert "proxy-authorization" not in {name.lower() for name in fields}
                assert "x-hop-secret" not in {name.lower() for name in fields}
                key = fields["Sec-WebSocket-Key"]
                negotiated_compression = self.compress and \
                    "permessage-deflate" in fields.get("Sec-WebSocket-Extensions", "")
                accept = base64.b64encode(hashlib.sha1(
                    (key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode("ascii")
                ).digest())
                extension = b"Sec-WebSocket-Extensions: permessage-deflate\r\n" \
                    if negotiated_compression else b""
                protocol = (f"Sec-WebSocket-Protocol: {self.subprotocol}\r\n".encode("ascii")
                            if self.subprotocol else b"")
                prefix = (b"HTTP/1.1 101 Switching Protocols\r\n"
                          b"Upgrade: websocket\r\nConnection: Upgrade\r\n"
                          b"Sec-WebSocket-Accept: " + accept + b"\r\n" +
                          extension + protocol)
                padding_count = self.response_padding
                if self.response_header_size is not None:
                    padding_count = self.response_header_size - len(prefix) - \
                        len(b"X-Owned-Padding: \r\n\r\n")
                    assert padding_count >= 0
                assert len(self.response_padding_byte) == 1
                padding = (b"X-Owned-Padding: " +
                           self.response_padding_byte * padding_count + b"\r\n"
                           if padding_count else b"")
                response = self.response_interim + prefix + padding + b"\r\n"
                self.response_headers.put(response)
                if self.response_split_tail:
                    raw.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                    for part in (response[:-3], response[-3:-1], response[-1:]):
                        connection.sendall(part)
                        time.sleep(0.02)
                else:
                    connection.sendall(response + self.response_preface)
                opcode = 0
                parts = bytearray()
                compressed = False
                inflater = zlib.decompressobj(wbits=-15)
                deflater = zlib.compressobj(wbits=-15)
                while True:
                    kind, fin, data, rsv1 = receive_wire_frame(connection)
                    if kind == 8:
                        self.closes.put(data)
                        connection.sendall(frame(8, data, masked=False))
                        return
                    if kind == 9:
                        connection.sendall(frame(10, data, masked=False))
                        continue
                    if kind == 10:
                        self.pongs.put(data)
                        continue
                    if kind in (1, 2):
                        opcode = kind
                        compressed = rsv1
                    elif kind != 0:
                        raise ValueError("unsupported owned fixture opcode")
                    parts.extend(data)
                    if fin:
                        payload = bytes(parts)
                        if compressed:
                            payload = inflater.decompress(payload + b"\x00\x00\xff\xff")
                        self.compressed_messages.put(compressed)
                        self.messages.put((opcode, payload))
                        if negotiated_compression:
                            encoded = (deflater.compress(payload) +
                                       deflater.flush(zlib.Z_SYNC_FLUSH))
                            connection.sendall(frame(opcode, encoded[:-4], masked=False,
                                                     rsv1=True))
                        else:
                            connection.sendall(frame(opcode, payload, masked=False))
                        if payload == b"origin-close":
                            connection.sendall(frame(8, b"\x03\xe9owned-origin-close",
                                                     masked=False))
                            return
                        connection.sendall(frame(9, b"owned-origin-ping", masked=False))
                        parts.clear()
                        if self.burst and payload == b"burst-trigger":
                            # The client intentionally stops reading. The
                            # independent origin must hit TCP backpressure;
                            # MAPP may hold only a bounded logical message.
                            connection.settimeout(0.5)
                            burst_frame = frame(2, b"B" * (256 * 1024), masked=False)
                            try:
                                for _ in range(256):
                                    connection.sendall(burst_frame)
                                    self.burst_frames += 1
                            except socket.timeout:
                                self.burst_blocked.set()
                            self.stop_event.wait(TIMEOUT)
                            return
        except (EOFError, OSError, ssl.SSLError):
            pass
        except Exception as error:  # surfaced in the assertion thread
            self.errors.put(error)
        finally:
            raw.close()

    def close(self):
        self.stop_event.set()
        self.listener.close()
        self.thread.join(timeout=TIMEOUT)
        for worker in self.workers:
            worker.join(timeout=TIMEOUT)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()


def upgrade_response(connection: socket.socket, target: str, host: str, *,
                     token: bool, compression: bool = False,
                     key: str | None = None,
                     subprotocol: str | None = None,
                     additional_subprotocol: str | None = None,
                     nominate: str | None = None) -> bytes:
    key = key if key is not None else base64.b64encode(b"0123456789abcdef").decode("ascii")
    connection_field = "Connection: Upgrade, X-Hop-Secret"
    if nominate:
        connection_field += f", {nominate}"
    headers = [f"GET {target} HTTP/1.1", f"Host: {host}",
               connection_field, "Upgrade: websocket",
               "X-Hop-Secret: fictional-private-header",
               f"Sec-WebSocket-Key: {key}", "Sec-WebSocket-Version: 13"]
    if token:
        headers.append(f"Proxy-Authorization: Bearer {TOKEN}")
    if compression:
        headers.append("Sec-WebSocket-Extensions: permessage-deflate")
    if subprotocol:
        headers.append(f"Sec-WebSocket-Protocol: {subprotocol}")
    if additional_subprotocol:
        headers.append(f"Sec-WebSocket-Protocol: {additional_subprotocol}")
    connection.sendall(("\r\n".join(headers) + "\r\n\r\n").encode("ascii"))
    return receive_header(connection)


def upgrade(connection: socket.socket, target: str, host: str, *, token: bool) -> bytes:
    return upgrade_response(connection, target, host, token=token).split(b"\r\n", 1)[0]


def wait_for_queue(product: http_product.ProductProxy, expected: int) -> list[dict]:
    deadline = time.monotonic() + TIMEOUT
    while time.monotonic() < deadline:
        items = product.command("INTERCEPT LIST", "intercept")["queued"]
        if len(items) == expected:
            return items
        time.sleep(0.01)
    raise AssertionError(f"expected {expected} pending WS messages")


def wait_for_ws_outcomes(product: http_product.ProductProxy,
                         expected: list[str]) -> list[dict]:
    deadline = time.monotonic() + TIMEOUT
    while time.monotonic() < deadline:
        rows = product.command("WS HISTORY", "ws-history")["rows"]
        if len(rows) == len(expected) and [row["outcome"] for row in rows] == expected:
            return rows
        time.sleep(0.01)
    raise AssertionError(f"expected terminal WS outcomes {expected}, got "
                         f"{[row['outcome'] for row in rows]}")


def encoded(payload: bytes) -> str:
    return base64.b64encode(payload).decode("ascii") if payload else "~"


class ProductWebSocket(unittest.TestCase):
    def test_oversized_close_probe_rejects_held_open_socket(self):
        class HeldOpen:
            def recv(self, _):
                raise socket.timeout("owned held-open negative probe")

        with self.assertRaises(socket.timeout):
            expect_oversized_close(HeldOpen())

    def test_slow_consumer_backpressure_and_bounded_stop(self):
        with http_product.product_directory() as root, OwnedEcho(False, burst=True) as echo:
            token_file = root / "bearer"
            token_file.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token_file)
            with http_product.ProductProxy(root / "project.db", token_file, echo) as product:
                connection = socket.socket()
                connection.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
                connection.settimeout(TIMEOUT)
                connection.connect(("127.0.0.1", product.port))
                with connection:
                    self.assertIn(b"101", upgrade_response(connection,
                        f"ws://127.0.0.1:{echo.port_number}/echo",
                        f"127.0.0.1:{echo.port_number}", token=True).split(b"\r\n", 1)[0])
                    connection.sendall(frame(1, b"burst-trigger", masked=True))
                    self.assertEqual(echo.messages.get(timeout=TIMEOUT),
                                     (1, b"burst-trigger"))
                    self.assertTrue(echo.burst_blocked.wait(timeout=TIMEOUT),
                                    "owned origin did not observe slow-consumer backpressure")
                    self.assertLess(echo.burst_frames, 256)
                    self.assertEqual(product.command("STATUS", "status")["state"], "running")
                    started = time.monotonic()
                    stopped = product.command("STOP", "stopped")
                    self.assertLess(time.monotonic() - started, TIMEOUT)
                    self.assertEqual((stopped["state"], stopped["active"]),
                                     ("stopped", 0))
                self.assertTrue(echo.errors.empty())

    def test_multiple_subprotocol_offer_fields_and_unoffered_selection(self):
        with http_product.product_directory() as root, \
             OwnedEcho(False, subprotocol="bar") as selected, \
             OwnedEcho(False, subprotocol="baz") as unoffered:
            token_file = root / "bearer"
            token_file.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token_file)
            for index, echo in enumerate((selected, unoffered)):
                with http_product.ProductProxy(root / f"protocol-{index}.db",
                                               token_file, echo) as product:
                    connection = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                    connection.settimeout(TIMEOUT)
                    with connection:
                        reply = upgrade_response(connection,
                            f"ws://127.0.0.1:{echo.port_number}/echo",
                            f"127.0.0.1:{echo.port_number}", token=True,
                            subprotocol="foo", additional_subprotocol="bar")
                        forwarded = echo.handshake_headers.get(timeout=TIMEOUT)
                        self.assertIn(b"Sec-WebSocket-Protocol: foo, bar\r\n", forwarded)
                        self.assertEqual(forwarded.lower().count(b"sec-websocket-protocol:"), 1)
                        if index == 0:
                            self.assertIn(b"101", reply.split(b"\r\n", 1)[0])
                            self.assertIn(b"Sec-WebSocket-Protocol: bar\r\n", reply)
                            connection.sendall(frame(1, b"chosen-bar", masked=True))
                            self.assertEqual(receive_frame(connection),
                                             (1, True, b"chosen-bar"))
                            self.assertEqual(echo.messages.get(timeout=TIMEOUT),
                                             (1, b"chosen-bar"))
                            connection.sendall(frame(8, b"\x03\xe8", masked=True))
                            self.assertEqual(receive_frame(connection)[0], 8)
                        else:
                            self.assertIn(b"502", reply.split(b"\r\n", 1)[0])
                            self.assertTrue(echo.messages.empty())

    def test_oversized_message_closes_without_origin_payload(self):
        with http_product.product_directory() as root, OwnedEcho(False) as echo:
            token_file = root / "bearer"
            token_file.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token_file)
            with http_product.ProductProxy(root / "project.db", token_file, echo,
                                           ws_retain_payload=True) as product:
                connection = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                connection.settimeout(TIMEOUT)
                with connection:
                    self.assertIn(b"101", upgrade_response(connection,
                        f"ws://127.0.0.1:{echo.port_number}/echo",
                        f"127.0.0.1:{echo.port_number}", token=True).split(b"\r\n", 1)[0])
                    try:
                        connection.sendall(frame(2, b"X" * (1024 * 1024 + 1), masked=True))
                    except (BrokenPipeError, ConnectionResetError):
                        pass  # The size gate can terminate before the sender drains.
                    expect_oversized_close(connection)
                self.assertTrue(echo.messages.empty())
                self.assertEqual(product.command("WS HISTORY", "ws-history")["rows"], [])
                deadline = time.monotonic() + TIMEOUT
                while time.monotonic() < deadline:
                    parent = product.command("HISTORY", "history")["rows"]
                    if len(parent) == 1 and parent[0]["outcome"] == "incomplete":
                        break
                    time.sleep(0.01)
                else:
                    self.fail("oversized WS transfer never reached incomplete history outcome")

                healthy = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                healthy.settimeout(TIMEOUT)
                with healthy:
                    self.assertIn(b"101", upgrade_response(healthy,
                        f"ws://127.0.0.1:{echo.port_number}/echo",
                        f"127.0.0.1:{echo.port_number}", token=True).split(b"\r\n", 1)[0])
                    healthy.sendall(frame(1, b"after-limit", masked=True))
                    self.assertEqual(receive_frame(healthy), (1, True, b"after-limit"))
                    self.assertEqual(echo.messages.get(timeout=TIMEOUT), (1, b"after-limit"))
                    healthy.sendall(frame(8, b"\x03\xe8", masked=True))
                    self.assertEqual(receive_frame(healthy)[0], 8)

    def test_paused_message_timeout_is_cancelled_without_sending(self):
        with http_product.product_directory() as root, OwnedEcho(False) as echo:
            token_file = root / "bearer"
            token_file.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token_file)
            scope = http_product.private_scope_file(root, (
                f"pause-ws intercept request include 127.0.0.1 {echo.port_number} "
                "/echo GET * *",
            ))
            with http_product.ProductProxy(root / "project.db", token_file, echo,
                                           scope_file=scope,
                                           intercept_timeout_ms=250) as product:
                connection = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                connection.settimeout(TIMEOUT)
                with connection:
                    self.assertIn(b"101", upgrade_response(connection,
                        f"ws://127.0.0.1:{echo.port_number}/echo",
                        f"127.0.0.1:{echo.port_number}", token=True).split(b"\r\n", 1)[0])
                    product.command("INTERCEPT ON", "intercept-action")
                    connection.sendall(frame(1, b"owned-timeout", masked=True))
                    self.assertEqual(len(wait_for_queue(product, 1)), 1)
                    deadline = time.monotonic() + TIMEOUT
                    while time.monotonic() < deadline:
                        rows = product.command("WS HISTORY", "ws-history")["rows"]
                        if rows and rows[0]["outcome"] == "cancelled":
                            break
                        time.sleep(0.01)
                    else:
                        self.fail("timed-out WS message did not resolve as cancelled")
                    self.assertTrue(echo.messages.empty())
                    self.assertEqual(product.command("INTERCEPT LIST", "intercept")["queued"], [])
                    product.command("INTERCEPT OFF", "intercept-action")
                    connection.sendall(frame(1, b"after-timeout", masked=True))
                    self.assertEqual(receive_frame(connection), (1, True, b"after-timeout"))
                    self.assertEqual(echo.messages.get(timeout=TIMEOUT), (1, b"after-timeout"))
                    connection.sendall(frame(8, b"\x03\xe8", masked=True))
                    self.assertEqual(receive_frame(connection)[0], 8)

    def test_origin_subprotocol_must_match_offered_case(self):
        with http_product.product_directory() as root, \
             OwnedEcho(False, subprotocol="CHAT") as echo:
            token_file = root / "bearer"
            token_file.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token_file)
            with http_product.ProductProxy(root / "project.db", token_file, echo) as product:
                connection = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                connection.settimeout(TIMEOUT)
                with connection:
                    status = upgrade_response(connection,
                        f"ws://127.0.0.1:{echo.port_number}/echo",
                        f"127.0.0.1:{echo.port_number}", token=True,
                        subprotocol="chat").split(b"\r\n", 1)[0]
                    self.assertIn(b"502", status)
                self.assertEqual(echo.handshakes, 1)
                self.assertTrue(echo.messages.empty())
                self.assertEqual(product.command("WS HISTORY", "ws-history")["rows"], [])

    def test_full_ws_intercept_queue_drops_selected_message(self):
        with http_product.product_directory() as root, OwnedEcho(False) as echo:
            token_file = root / "bearer"
            token_file.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token_file)
            scope = http_product.private_scope_file(root, (
                f"pause-ws intercept request include 127.0.0.1 {echo.port_number} "
                "/echo GET * *",
            ))
            with http_product.ProductProxy(root / "project.db", token_file, echo,
                                           scope_file=scope, intercept_queue_limit=1,
                                           intercept_timeout_ms=1500) as product:
                sockets = []
                try:
                    for _ in range(2):
                        peer = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                        peer.settimeout(TIMEOUT)
                        self.assertIn(b"101", upgrade_response(peer,
                            f"ws://127.0.0.1:{echo.port_number}/echo",
                            f"127.0.0.1:{echo.port_number}", token=True).split(b"\r\n", 1)[0])
                        sockets.append(peer)
                    product.command("INTERCEPT ON", "intercept-action")
                    sockets[0].sendall(frame(1, b"first-paused", masked=True))
                    first = wait_for_queue(product, 1)[0]
                    sockets[1].sendall(frame(1, b"second-queue-full", masked=True))
                    deadline = time.monotonic() + TIMEOUT
                    while time.monotonic() < deadline:
                        rows = product.command("WS HISTORY", "ws-history")["rows"]
                        if len(rows) == 2 and rows[1]["outcome"] == "dropped":
                            break
                        time.sleep(0.01)
                    else:
                        self.fail("selected queue-full WS message was not marked dropped")
                    self.assertEqual(rows[0]["outcome"], "in-flight")
                    self.assertEqual(rows[1]["transmitted_availability"], "none")
                    self.assertTrue(echo.messages.empty())
                    product.command(f"INTERCEPT DROP {first['id']}", "intercept-action")
                    self.assertEqual([row["outcome"] for row in
                                      wait_for_ws_outcomes(product, ["dropped", "dropped"])],
                                     ["dropped", "dropped"])
                finally:
                    for peer in sockets:
                        peer.close()

    def test_inspected_wss_denials_send_no_origin_application_request(self):
        with http_product.product_directory() as root, \
             OwnedEcho(True) as allowed, \
             OwnedEcho(True, tls_role="inspection_origin_wrong_host") as wrong_cert:
            token_file = root / "bearer"
            token_file.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token_file)
            trusted_ca = fixture.inspection_origin_roles()[
                "inspection_origin_valid"]["trust_certificate"]
            public_ca = root / "inspection-public.crt"

            class Origins:
                def port(self, kind: str) -> int:
                    return allowed.port_number if kind == "http" else wrong_cert.port_number

            with http_product.ProductProxy(root / "wrong-cert.db", token_file,
                                           Origins(), root / "wrong-cert-ca",
                                           public_ca, trusted_ca) as product:
                connection = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                connection.settimeout(TIMEOUT)
                with connection:
                    connection.sendall((f"CONNECT localhost:{wrong_cert.port_number} HTTP/1.1\r\n"
                                        f"Host: localhost:{wrong_cert.port_number}\r\n"
                                        f"Proxy-Authorization: Bearer {TOKEN}\r\n\r\n").encode())
                    self.assertIn(b"502", receive_header(connection).split(b"\r\n", 1)[0])
                self.assertEqual(wrong_cert.handshakes, 0)
                self.assertEqual(product.command("WS HISTORY", "ws-history")["rows"], [])

            scope = http_product.private_scope_file(root, (
                f"deny-inner-ws route request exclude localhost {allowed.port_number} "
                "/echo GET * *",
            ))

            class AllowedOrigin:
                def port(self, kind: str) -> int:
                    return allowed.port_number

            with http_product.ProductProxy(root / "inner-denial.db", token_file,
                                           AllowedOrigin(), root / "inner-denial-ca",
                                           public_ca, trusted_ca, scope) as product:
                for host in (f"localhost:{allowed.port_number}",
                             f"localhost:{allowed.port_number + 1}"):
                    connection = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                    connection.settimeout(TIMEOUT)
                    with connection:
                        connection.sendall((f"CONNECT localhost:{allowed.port_number} "
                            f"HTTP/1.1\r\nHost: localhost:{allowed.port_number}\r\n"
                            f"Proxy-Authorization: Bearer {TOKEN}\r\n\r\n").encode())
                        self.assertIn(b"200", receive_header(connection).split(b"\r\n", 1)[0])
                        context = ssl.create_default_context(cafile=str(public_ca))
                        with context.wrap_socket(connection, server_hostname="localhost") as tls:
                            self.assertNotIn(b"101", upgrade_response(tls, "/echo", host,
                                                                        token=False).split(b"\r\n", 1)[0])
                    self.assertEqual(allowed.handshakes, 0)
                self.assertEqual(product.command("WS HISTORY", "ws-history")["rows"], [])

    def test_capture_exclusion_forwards_without_ws_content(self):
        with http_product.product_directory() as root, OwnedEcho(False) as echo:
            token_file = root / "bearer"
            token_file.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token_file)
            scope = http_product.private_scope_file(root, (
                f"private-ws capture response exclude 127.0.0.1 {echo.port_number} "
                "/echo GET 101 *",
            ))
            project = root / "project.db"
            with http_product.ProductProxy(project, token_file, echo,
                                           scope_file=scope,
                                           ws_retain_payload=True) as product:
                connection = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                connection.settimeout(TIMEOUT)
                with connection:
                    self.assertIn(b"101", upgrade_response(connection,
                        f"ws://127.0.0.1:{echo.port_number}/echo",
                        f"127.0.0.1:{echo.port_number}", token=True).split(b"\r\n", 1)[0])
                    secret = b"fictional-scoped-private-body"
                    connection.sendall(frame(2, secret, masked=True))
                    self.assertEqual(receive_frame(connection), (2, True, secret))
                    self.assertEqual(echo.messages.get(timeout=TIMEOUT), (2, secret))
                    connection.sendall(frame(8, b"\x03\xe8", masked=True))
                    self.assertEqual(receive_frame(connection)[0], 8)
                rows = wait_for_ws_outcomes(product, ["forwarded"] * 2)
                self.assertEqual(len(rows), 2)
                self.assertTrue(all(row["original_base64"] is None and
                                    row["transmitted_base64"] is None and
                                    row["original_availability"] == "omitted-by-policy"
                                    for row in rows))
                self.assertEqual(product.command("STATUS", "status")[
                    "response_capture_excluded"], 1)
            saved = json.loads(subprocess.check_output(
                [http_product.MAPP, "proxy", "ws-reopen", "--project", str(project)],
                text=True))
            self.assertEqual(saved["rows"], rows)

    def test_stop_releases_paused_ws_and_sibling_transport(self):
        with http_product.product_directory() as root, OwnedEcho(False) as echo:
            token_file = root / "bearer"
            token_file.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token_file)
            scope = http_product.private_scope_file(root, (
                f"pause-ws intercept request include 127.0.0.1 {echo.port_number} "
                "/echo GET * *",
            ))
            with http_product.ProductProxy(root / "project.db", token_file, echo,
                                           scope_file=scope,
                                           intercept_timeout_ms=1500) as product:
                sockets = []
                try:
                    for _ in range(2):
                        peer = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                        peer.settimeout(TIMEOUT)
                        self.assertIn(b"101", upgrade_response(peer,
                            f"ws://127.0.0.1:{echo.port_number}/echo",
                            f"127.0.0.1:{echo.port_number}", token=True).split(b"\r\n", 1)[0])
                        sockets.append(peer)
                    product.command("INTERCEPT ON", "intercept-action")
                    sockets[0].sendall(frame(1, b"owned-pause", masked=True))
                    self.assertEqual(len(wait_for_queue(product, 1)), 1)
                    sockets[1].sendall(frame(9, b"responsive-sibling", masked=True))
                    self.assertEqual(receive_frame(sockets[1]),
                                     (10, True, b"responsive-sibling"))
                    stopped = product.command("STOP", "stopped")
                    self.assertEqual((stopped["state"], stopped["active"]),
                                     ("stopped", 0))
                    self.assertEqual(product.command("INTERCEPT LIST", "intercept")["queued"], [])
                    self.assertTrue(echo.messages.empty())
                finally:
                    for peer in sockets:
                        peer.close()

    def test_direct_upgrade_denials_never_dial_owned_origin(self):
        with http_product.product_directory() as root, OwnedEcho(False) as echo:
            token_file = root / "bearer"
            token_file.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token_file)
            scope = http_product.private_scope_file(root, (
                f"deny-ws route request exclude 127.0.0.1 {echo.port_number} "
                "/echo GET * *",
            ))
            with http_product.ProductProxy(root / "project.db", token_file, echo,
                                           scope_file=scope) as product:
                cases = (
                    (False, f"ws://127.0.0.1:{echo.port_number}/echo",
                     f"127.0.0.1:{echo.port_number}", None, b"407"),
                    (True, f"ws://127.0.0.1:{echo.port_number}/echo",
                     f"localhost:{echo.port_number}", None, b"400"),
                    (True, f"ws://127.0.0.1:{echo.port_number}/echo",
                     f"127.0.0.1:{echo.port_number}", "invalid-key", b"400"),
                    (True, f"ws://127.0.0.1:{echo.port_number}/echo",
                     f"127.0.0.1:{echo.port_number}", None, b"403"),
                )
                for authorized, target, host, key, expected in cases:
                    connection = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                    connection.settimeout(TIMEOUT)
                    with connection:
                        status = upgrade_response(connection, target, host,
                                                  token=authorized, key=key).split(b"\r\n", 1)[0]
                        self.assertIn(expected, status)
                    self.assertEqual(echo.accepts, 0)
                    self.assertEqual(echo.handshakes, 0)
                for nominated, extra in (("Sec-WebSocket-Protocol", {"subprotocol": "fictional-hop-only"}),
                                         ("Sec-WebSocket-Extensions", {"compression": True})):
                    connection = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                    connection.settimeout(TIMEOUT)
                    with connection:
                        status = upgrade_response(connection,
                            f"ws://127.0.0.1:{echo.port_number}/echo",
                            f"127.0.0.1:{echo.port_number}", token=True,
                            nominate=nominated, **extra).split(b"\r\n", 1)[0]
                        self.assertIn(b"400", status)
                    self.assertEqual(echo.accepts, 0)
                self.assertEqual(product.command("WS HISTORY", "ws-history")["rows"], [])

    def test_read_ahead_frame_and_capture_limit_preserve_forwarding(self):
        with http_product.product_directory() as root, OwnedEcho(False) as echo:
            token_file = root / "bearer"
            token_file.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token_file)
            with http_product.ProductProxy(root / "project.db", token_file, echo,
                                           ws_retain_payload=True) as product:
                connection = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                connection.settimeout(TIMEOUT)
                with connection:
                    key = base64.b64encode(b"0123456789abcdef").decode("ascii")
                    header = (f"GET ws://127.0.0.1:{echo.port_number}/echo HTTP/1.1\r\n"
                              f"Host: 127.0.0.1:{echo.port_number}\r\n"
                              "Connection: Upgrade\r\nUpgrade: websocket\r\n"
                              f"Sec-WebSocket-Key: {key}\r\n"
                              "Sec-WebSocket-Version: 13\r\n"
                              f"Proxy-Authorization: Bearer {TOKEN}\r\n\r\n").encode("ascii")
                    early = b"owned-prefetched-frame"
                    connection.sendall(header + frame(1, early, masked=True))
                    self.assertEqual(receive_header(connection).split(b"\r\n", 1)[0],
                                     b"HTTP/1.1 101 Switching Protocols")
                    self.assertEqual(receive_frame(connection), (1, True, early))
                    self.assertEqual(echo.messages.get(timeout=TIMEOUT), (1, early))
                    large = bytes(range(256)) * 400  # 100 KiB transfer, 64 KiB capture
                    connection.sendall(frame(2, large, masked=True))
                    self.assertEqual(receive_message(connection), (2, large))
                    self.assertEqual(echo.messages.get(timeout=TIMEOUT), (2, large))
                    connection.sendall(frame(8, b"\x03\xe8", masked=True))
                    self.assertEqual(receive_frame(connection)[0], 8)
                rows = wait_for_ws_outcomes(product, ["forwarded"] * 4)
                self.assertEqual([row["outcome"] for row in rows], ["forwarded"] * 4)
                for row in rows[-2:]:
                    self.assertEqual(row["original_size"], len(large))
                    self.assertEqual(row["transmitted_size"], len(large))
                    self.assertEqual(row["original_availability"], "truncated-by-limit")
                    self.assertEqual(row["transmitted_availability"], "truncated-by-limit")
                    self.assertEqual(base64.b64decode(row["original_base64"]), large[:65536])

    def test_both_hops_negotiate_compression_with_logical_history(self):
        with http_product.product_directory() as root, OwnedEcho(False, True) as echo:
            token = root / "bearer"
            token.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token)
            project = root / "project.db"
            with http_product.ProductProxy(project, token, echo,
                                           ws_retain_payload=True) as product:
                connection = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                connection.settimeout(TIMEOUT)
                with connection:
                    reply = upgrade_response(connection,
                        f"ws://127.0.0.1:{echo.port_number}/echo",
                        f"127.0.0.1:{echo.port_number}", token=True,
                        compression=True)
                    self.assertEqual(reply.split(b"\r\n", 1)[0],
                                     b"HTTP/1.1 101 Switching Protocols")
                    self.assertIn(b"sec-websocket-extensions: permessage-deflate",
                                  reply.lower())
                    payload = b"fictional-compressed-message-" * 120
                    compressor = zlib.compressobj(wbits=-15)
                    encoded_text = (compressor.compress(payload) +
                                    compressor.flush(zlib.Z_SYNC_FLUSH))[:-4]
                    connection.sendall(frame(1, encoded_text, masked=True, rsv1=True))
                    opcode, fin, encoded_reply, rsv1 = receive_wire_frame(connection)
                    self.assertEqual((opcode, fin, rsv1), (1, True, True))
                    inflater = zlib.decompressobj(wbits=-15)
                    self.assertEqual(inflater.decompress(encoded_reply +
                                                         b"\x00\x00\xff\xff"), payload)
                    self.assertEqual(echo.messages.get(timeout=TIMEOUT), (1, payload))
                    self.assertTrue(echo.compressed_messages.get(timeout=TIMEOUT))
                    connection.sendall(frame(8, b"\x03\xe8", masked=True))
                    self.assertEqual(receive_frame(connection)[0], 8)
                rows = wait_for_ws_outcomes(product, ["forwarded"] * 2)
                self.assertEqual(len(rows), 2)
                self.assertEqual([base64.b64decode(row["original_base64"])
                                  for row in rows], [payload[:65536]] * 2)
                self.assertEqual([row["original_size"] for row in rows],
                                 [len(payload)] * 2)
                self.assertTrue(echo.errors.empty())

    def test_fragmented_binary_ping_and_negotiated_origin_compression(self):
        with http_product.product_directory() as root, OwnedEcho(False, True) as echo:
            token = root / "bearer"
            token.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token)
            project = root / "project.db"
            with http_product.ProductProxy(project, token, echo) as product:
                connection = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                connection.settimeout(TIMEOUT)
                with connection:
                    self.assertEqual(upgrade(connection,
                        f"ws://127.0.0.1:{echo.port_number}/echo",
                        f"127.0.0.1:{echo.port_number}", token=True),
                        b"HTTP/1.1 101 Switching Protocols")
                    connection.sendall(frame(9, b"owned-client-ping", masked=True))
                    self.assertEqual(receive_frame(connection),
                                     (10, True, b"owned-client-ping"))
                    text = b"fictional-fragment-" * 128
                    connection.sendall(frame(1, text[:713], masked=True, fin=False) +
                                       frame(0, text[713:], masked=True))
                    self.assertEqual(receive_frame(connection), (1, True, text))
                    self.assertEqual(echo.messages.get(timeout=TIMEOUT), (1, text))
                    self.assertTrue(echo.compressed_messages.get(timeout=TIMEOUT))
                    self.assertEqual(echo.pongs.get(timeout=TIMEOUT),
                                     b"owned-origin-ping")
                    binary = bytes(range(256)) * 4
                    connection.sendall(frame(2, binary, masked=True))
                    self.assertEqual(receive_frame(connection), (2, True, binary))
                    self.assertEqual(echo.messages.get(timeout=TIMEOUT), (2, binary))
                    self.assertTrue(echo.compressed_messages.get(timeout=TIMEOUT))
                    connection.sendall(frame(8, b"\x03\xe8", masked=True))
                    self.assertEqual(receive_frame(connection)[0], 8)
                rows = wait_for_ws_outcomes(product, ["forwarded"] * 4)
                self.assertEqual([row["kind"] for row in rows],
                                 ["text", "text", "binary", "binary"])
                self.assertEqual([row["original_size"] for row in rows],
                                 [len(text), len(text), len(binary), len(binary)])
                self.assertTrue(echo.errors.empty())

    def test_ws_and_wss_owned_echo(self):
        with http_product.product_directory() as root, \
             OwnedEcho(False) as plain, OwnedEcho(True) as secure:
            token = root / "bearer"
            token.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token)
            project = root / "project.db"
            ca_store = root / "inspection-ca"
            public_ca = root / "inspection-public.crt"
            origin_ca = fixture.inspection_origin_roles()[
                "inspection_origin_valid"]["trust_certificate"]

            class Origins:
                def port(self, kind: str) -> int:
                    return plain.port_number if kind == "http" else secure.port_number

            with http_product.ProductProxy(project, token, Origins(), ca_store,
                                           public_ca, origin_ca) as product:
                for tls, endpoint in ((False, plain), (True, secure)):
                    connection = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                    connection.settimeout(TIMEOUT)
                    with connection:
                        if tls:
                            connection.sendall((f"CONNECT localhost:{endpoint.port_number} "
                                f"HTTP/1.1\r\nHost: localhost:{endpoint.port_number}\r\n"
                                f"Proxy-Authorization: Bearer {TOKEN}\r\n\r\n").encode())
                            self.assertEqual(receive_header(connection).split(b"\r\n", 1)[0],
                                             b"HTTP/1.1 200 Connection Established")
                            context = ssl.create_default_context(cafile=str(public_ca))
                            connection = context.wrap_socket(connection,
                                                             server_hostname="localhost")
                        with connection:
                            target = "/echo" if tls else \
                                f"ws://127.0.0.1:{endpoint.port_number}/echo"
                            host = f"localhost:{endpoint.port_number}" if tls else \
                                f"127.0.0.1:{endpoint.port_number}"
                            self.assertEqual(upgrade(connection, target, host, token=not tls),
                                             b"HTTP/1.1 101 Switching Protocols")
                            payload = b"owned-message-" + (b"secure" if tls else b"plain")
                            connection.sendall(frame(1, payload, masked=True))
                            self.assertEqual(receive_frame(connection), (1, True, payload))
                            self.assertEqual(endpoint.messages.get(timeout=TIMEOUT),
                                             (1, payload))
                            close_body = b"\x03\xe9owned-goodbye"
                            connection.sendall(frame(8, close_body, masked=True))
                            self.assertEqual(receive_frame(connection),
                                             (8, True, b"\x03\xe9"))
                            self.assertEqual(endpoint.closes.get(timeout=TIMEOUT), close_body)
                origin_initiated = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                origin_initiated.settimeout(TIMEOUT)
                with origin_initiated:
                    self.assertEqual(upgrade(origin_initiated,
                        f"ws://127.0.0.1:{plain.port_number}/echo",
                        f"127.0.0.1:{plain.port_number}", token=True),
                        b"HTTP/1.1 101 Switching Protocols")
                    origin_initiated.sendall(frame(1, b"origin-close", masked=True))
                    self.assertEqual(receive_frame(origin_initiated),
                                     (1, True, b"origin-close"))
                    self.assertEqual(receive_frame(origin_initiated),
                                     (8, True, b"\x03\xe9owned-origin-close"))
                    origin_initiated.sendall(frame(8, b"\x03\xe9", masked=True))
                history = product.command("HISTORY", "history")
                self.assertEqual(len(history["rows"]), 3)
                self.assertEqual([row["received_response"]["status"]
                                  for row in history["rows"]], [101, 101, 101])
                ws_rows = wait_for_ws_outcomes(product, ["forwarded"] * 6)
                self.assertEqual(len(ws_rows), 6)
                self.assertEqual([row["direction"] for row in ws_rows],
                                 ["client-to-origin", "origin-to-client"] * 3)
                self.assertEqual([row["outcome"] for row in ws_rows],
                                 ["forwarded"] * 6)
                self.assertTrue(all(row["original_availability"] == "omitted-by-policy"
                                    and row["original_base64"] is None and
                                    row["transmitted_base64"] is None
                                    for row in ws_rows))
                self.assertTrue(plain.errors.empty() and secure.errors.empty())
            reopened = json.loads(subprocess.check_output(
                [http_product.MAPP, "proxy", "ws-reopen", "--project", str(project)],
                text=True))
            self.assertEqual(reopened["event"], "ws-reopened")
            self.assertEqual(reopened["rows"], ws_rows)

    def test_basic_client_ws_and_wss_still_require_authorization(self):
        # MAP-188's browser credential must pass the same gate as Bearer before
        # either MAP-190 WebSocket path can reach an owned origin.
        with http_product.product_directory() as root, \
             OwnedEcho(False) as plain, OwnedEcho(True) as secure:
            token = root / "bearer"
            token.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token)
            public_ca = root / "inspection-public.crt"
            origin_ca = fixture.inspection_origin_roles()[
                "inspection_origin_valid"]["trust_certificate"]

            class Origins:
                def port(self, kind: str) -> int:
                    return plain.port_number if kind == "http" else secure.port_number

            def basic(value: str) -> str:
                return base64.b64encode(("mapp:" + value).encode("ascii")).decode("ascii")

            def send_upgrade(connection: socket.socket, target: str, host: str,
                             credential: str | None = None) -> bytes:
                headers = [f"GET {target} HTTP/1.1", f"Host: {host}",
                           "Connection: Upgrade", "Upgrade: websocket",
                           "Sec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==",
                           "Sec-WebSocket-Version: 13"]
                if credential is not None:
                    headers.append("Proxy-Authorization: Basic " + credential)
                connection.sendall(("\r\n".join(headers) + "\r\n\r\n").encode("ascii"))
                return receive_header(connection).split(b"\r\n", 1)[0]

            with http_product.ProductProxy(root / "project.db", token, Origins(),
                                           root / "inspection-ca", public_ca,
                                           origin_ca) as product:
                wrong = basic("f" * 64)
                plain_target = f"ws://127.0.0.1:{plain.port_number}/echo"
                plain_host = f"127.0.0.1:{plain.port_number}"
                with socket.create_connection(("127.0.0.1", product.port), TIMEOUT) as client:
                    client.settimeout(TIMEOUT)
                    self.assertTrue(send_upgrade(client, plain_target, plain_host, wrong)
                                    .startswith(b"HTTP/1.1 407"))
                self.assertEqual(plain.accepts, 0)
                self.assertTrue(plain.messages.empty())
                self.assertEqual(product.command("WS HISTORY", "ws-history")["rows"], [])

                with socket.create_connection(("127.0.0.1", product.port), TIMEOUT) as client:
                    client.settimeout(TIMEOUT)
                    self.assertTrue(send_upgrade(client, plain_target, plain_host,
                                                 basic(TOKEN))
                                    .startswith(b"HTTP/1.1 101 "))
                    client.sendall(frame(1, b"basic-ws-owned", masked=True))
                    self.assertEqual(receive_frame(client), (1, True, b"basic-ws-owned"))
                    self.assertEqual(plain.messages.get(timeout=TIMEOUT),
                                     (1, b"basic-ws-owned"))
                    client.sendall(frame(8, b"\x03\xe8", masked=True))
                    self.assertEqual(receive_frame(client)[0], 8)

                with socket.create_connection(("127.0.0.1", product.port), TIMEOUT) as raw:
                    raw.settimeout(TIMEOUT)
                    raw.sendall((f"CONNECT localhost:{secure.port_number} HTTP/1.1\r\n"
                                 f"Host: localhost:{secure.port_number}\r\n"
                                 f"Proxy-Authorization: Basic {wrong}\r\n\r\n").encode("ascii"))
                    self.assertTrue(receive_header(raw).split(b"\r\n", 1)[0]
                                    .startswith(b"HTTP/1.1 407"))
                self.assertEqual(secure.accepts, 0)
                self.assertTrue(secure.messages.empty())
                self.assertEqual(len(wait_for_ws_outcomes(product, ["forwarded"] * 2)), 2)

                with socket.create_connection(("127.0.0.1", product.port), TIMEOUT) as raw:
                    raw.settimeout(TIMEOUT)
                    raw.sendall((f"CONNECT localhost:{secure.port_number} HTTP/1.1\r\n"
                                 f"Host: localhost:{secure.port_number}\r\n"
                                 f"Proxy-Authorization: Basic {basic(TOKEN)}\r\n\r\n")
                                .encode("ascii"))
                    self.assertTrue(receive_header(raw).split(b"\r\n", 1)[0]
                                    .startswith(b"HTTP/1.1 200 "))
                    context = ssl.create_default_context(cafile=str(public_ca))
                    with context.wrap_socket(raw, server_hostname="localhost") as client:
                        client.settimeout(TIMEOUT)
                        self.assertTrue(send_upgrade(client, "/echo",
                                                     f"localhost:{secure.port_number}")
                                        .startswith(b"HTTP/1.1 101 "))
                        client.sendall(frame(2, b"basic-wss-owned", masked=True))
                        self.assertEqual(receive_frame(client), (2, True, b"basic-wss-owned"))
                        self.assertEqual(secure.messages.get(timeout=TIMEOUT),
                                         (2, b"basic-wss-owned"))
                        client.sendall(frame(8, b"\x03\xe8", masked=True))
                        self.assertEqual(receive_frame(client)[0], 8)

                rows = wait_for_ws_outcomes(product, ["forwarded"] * 4)
                self.assertEqual([row["direction"] for row in rows],
                                 ["client-to-origin", "origin-to-client"] * 2)
                self.assertTrue(all(row["outcome"] == "forwarded" and
                                    row["original_availability"] == "omitted-by-policy"
                                    for row in rows))
                self.assertTrue(plain.errors.empty() and secure.errors.empty())
                output = "".join(product.output)
                self.assertNotIn(TOKEN, output)
                self.assertNotIn(basic(TOKEN), output)

    def test_scoped_ws_message_edit_drop_and_retained_evidence(self):
        with http_product.product_directory() as root, OwnedEcho(False) as echo:
            token = root / "bearer"
            token.write_text(TOKEN + "\n", encoding="ascii")
            http_product.secure_token_file(token)
            project = root / "project.db"
            scope = http_product.private_scope_file(root, (
                f"ws-request intercept request include 127.0.0.1 {echo.port_number} "
                "/echo GET * *",
                f"ws-response intercept response include 127.0.0.1 {echo.port_number} "
                "/echo GET 101 *",
            ))
            with http_product.ProductProxy(project, token, echo, scope_file=scope,
                                           ws_retain_payload=True,
                                           intercept_timeout_ms=1500) as product:
                product.command("INTERCEPT ON", "intercept-action")
                connection = socket.create_connection(("127.0.0.1", product.port), TIMEOUT)
                connection.settimeout(TIMEOUT)
                with connection:
                    self.assertEqual(upgrade(connection,
                        f"ws://127.0.0.1:{echo.port_number}/echo",
                        f"127.0.0.1:{echo.port_number}", token=True),
                        b"HTTP/1.1 101 Switching Protocols")

                    original = b"owned-original"
                    edited = b"owned-edited"
                    delivered = b"owned-delivered"
                    connection.sendall(frame(1, original, masked=True))
                    request = wait_for_queue(product, 1)[0]
                    self.assertTrue(request["websocket"])
                    self.assertEqual((request["phase"], request["ws_kind"],
                                      request["ws_ordinal"]), ("request", "text", 1))
                    self.assertTrue(echo.messages.empty())
                    before = product.command(f"INTERCEPT VIEW {request['id']} 1",
                                             "intercept-view")
                    self.assertEqual(before["source_kind"], "websocket-logical-message")
                    self.assertEqual(base64.b64decode(before["source_body_b64"]), original)
                    revision = product.command(
                        f"INTERCEPT EDIT {request['id']} 1 BODY {encoded(edited)}",
                        "intercept-edit")["revision"]
                    self.assertEqual(revision, 2)
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {request['id']} 1 BODY {encoded(b'stale')}",
                        "error")["reason"], "intercept-stale-revision")
                    self.assertEqual(product.command(
                        f"INTERCEPT EDIT {request['id']} 2 HEADER Host {encoded(b'bad')}",
                        "error")["reason"], "intercept-invalid-edit")
                    product.command(f"INTERCEPT FORWARD {request['id']}", "intercept-action")
                    self.assertEqual(echo.messages.get(timeout=TIMEOUT), (1, edited))

                    response = wait_for_queue(product, 1)[0]
                    self.assertEqual((response["phase"], response["ws_kind"],
                                      response["ws_ordinal"]), ("response", "text", 2))
                    observed = product.command(f"INTERCEPT VIEW {response['id']} 1",
                                               "intercept-view")
                    self.assertEqual(base64.b64decode(observed["source_body_b64"]), edited)
                    product.command(f"INTERCEPT EDIT {response['id']} 1 BODY "
                                    f"{encoded(delivered)}", "intercept-edit")
                    product.command(f"INTERCEPT FORWARD {response['id']}", "intercept-action")
                    self.assertEqual(receive_frame(connection), (1, True, delivered))
                    history = wait_for_ws_outcomes(product, ["forwarded"] * 2)
                    self.assertEqual(len(history), 2)
                    self.assertEqual([base64.b64decode(row["original_base64"])
                                      for row in history], [original, edited])
                    self.assertEqual([base64.b64decode(row["transmitted_base64"])
                                      for row in history], [edited, delivered])

                    source_binary = b"\x00\xffsource"
                    edited_binary = b"\x00\xfetransmitted"
                    connection.sendall(frame(2, source_binary, masked=True))
                    binary_request = wait_for_queue(product, 1)[0]
                    self.assertEqual(binary_request["ws_kind"], "binary")
                    product.command(f"INTERCEPT EDIT {binary_request['id']} 1 BODY "
                                    f"{encoded(edited_binary)}", "intercept-edit")
                    product.command(f"INTERCEPT FORWARD {binary_request['id']}",
                                    "intercept-action")
                    self.assertEqual(echo.messages.get(timeout=TIMEOUT),
                                     (2, edited_binary))
                    binary_response = wait_for_queue(product, 1)[0]
                    product.command(f"INTERCEPT FORWARD {binary_response['id']}",
                                    "intercept-action")
                    self.assertEqual(receive_frame(connection),
                                     (2, True, edited_binary))

                    connection.sendall(frame(1, b"drop-selected", masked=True))
                    dropped = wait_for_queue(product, 1)[0]
                    product.command(f"INTERCEPT DROP {dropped['id']}", "intercept-action")
                    self.assertTrue(echo.messages.empty())
                    connection.settimeout(0.1)
                    with self.assertRaises(socket.timeout):
                        receive_frame(connection)
                    connection.settimeout(TIMEOUT)

                    connection.sendall(frame(1, b"response-drop", masked=True))
                    request_to_forward = wait_for_queue(product, 1)[0]
                    product.command(f"INTERCEPT FORWARD {request_to_forward['id']}",
                                    "intercept-action")
                    self.assertEqual(echo.messages.get(timeout=TIMEOUT),
                                     (1, b"response-drop"))
                    response_to_drop = wait_for_queue(product, 1)[0]
                    self.assertEqual(response_to_drop["phase"], "response")
                    product.command(f"INTERCEPT DROP {response_to_drop['id']}",
                                    "intercept-action")
                    connection.settimeout(0.1)
                    with self.assertRaises(socket.timeout):
                        receive_frame(connection)
                    connection.settimeout(TIMEOUT)
                    product.command("INTERCEPT OFF", "intercept-action")
                    connection.sendall(frame(1, b"after-drop", masked=True))
                    self.assertEqual(receive_frame(connection),
                                     (1, True, b"after-drop"))
                    self.assertEqual(echo.messages.get(timeout=TIMEOUT),
                                     (1, b"after-drop"))
                    expected_outcomes = (["forwarded"] * 4 +
                                         ["dropped", "forwarded", "dropped"] +
                                         ["forwarded"] * 2)
                    rows = wait_for_ws_outcomes(product, expected_outcomes)
                    self.assertEqual([row["outcome"] for row in rows],
                                     expected_outcomes)
                    self.assertEqual(rows[4]["transmitted_availability"], "none")
                    self.assertEqual(rows[6]["direction"], "origin-to-client")
                    self.assertEqual(rows[6]["transmitted_availability"], "none")
                    connection.sendall(frame(8, b"\x03\xe8", masked=True))
                    self.assertEqual(receive_frame(connection)[0], 8)
            reopened = json.loads(subprocess.check_output(
                [http_product.MAPP, "proxy", "ws-reopen", "--project", str(project)],
                text=True))
            self.assertEqual(len(reopened["rows"]), 9)
            self.assertEqual(base64.b64decode(reopened["rows"][0]["original_base64"]),
                             original)
            dropped_response = reopened["rows"][6]
            self.assertEqual((dropped_response["direction"], dropped_response["outcome"],
                              dropped_response["transmitted_availability"],
                              dropped_response["transmitted_base64"]),
                             ("origin-to-client", "dropped", "none", None))
            self.assertEqual(base64.b64decode(dropped_response["original_base64"]),
                             b"response-drop")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: proxy-product-ws.py MAPP_EXECUTABLE")
    http_product.MAPP = sys.argv[1]
    unittest.main(argv=[sys.argv[0]])
