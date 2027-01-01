"""Owned WebSocket echo and independent framed client through the actual MAPP CLI."""

from __future__ import annotations

import base64
import hashlib
import importlib.util
import json
import os
import queue
import socket
import ssl
import struct
import subprocess
import sys
import threading
import unittest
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


def frame(opcode: int, payload: bytes, *, masked: bool, fin: bool = True) -> bytes:
    first = (0x80 if fin else 0) | opcode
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


def receive_frame(connection: socket.socket) -> tuple[int, bool, bytes]:
    first, second = receive_exact(connection, 2)
    opcode = first & 15
    fin = bool(first & 0x80)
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
    return opcode, fin, payload


class OwnedEcho:
    def __init__(self, tls: bool):
        self.tls = tls
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(8)
        self.listener.settimeout(0.2)
        self.port_number = self.listener.getsockname()[1]
        self.stop_event = threading.Event()
        self.accepts = 0
        self.messages: queue.Queue[tuple[int, bytes]] = queue.Queue()
        self.errors: queue.Queue[Exception] = queue.Queue()
        self.workers: list[threading.Thread] = []
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def port(self, kind: str) -> int:
        return self.port_number

    def run(self):
        role = fixture.inspection_origin_roles()["inspection_origin_valid"]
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
                lines = request.decode("ascii").split("\r\n")
                assert lines[0] == "GET /echo HTTP/1.1", lines[0]
                fields = dict(line.split(": ", 1) for line in lines[1:] if line)
                assert "proxy-authorization" not in {name.lower() for name in fields}
                key = fields["Sec-WebSocket-Key"]
                accept = base64.b64encode(hashlib.sha1(
                    (key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode("ascii")
                ).digest())
                connection.sendall(b"HTTP/1.1 101 Switching Protocols\r\n"
                                   b"Upgrade: websocket\r\nConnection: Upgrade\r\n"
                                   b"Sec-WebSocket-Accept: " + accept + b"\r\n\r\n")
                opcode = 0
                parts = bytearray()
                while True:
                    kind, fin, data = receive_frame(connection)
                    if kind == 8:
                        connection.sendall(frame(8, data, masked=False))
                        return
                    if kind == 9:
                        connection.sendall(frame(10, data, masked=False))
                        continue
                    if kind == 10:
                        continue
                    if kind in (1, 2):
                        opcode = kind
                    elif kind != 0:
                        raise ValueError("unsupported owned fixture opcode")
                    parts.extend(data)
                    if fin:
                        payload = bytes(parts)
                        self.messages.put((opcode, payload))
                        connection.sendall(frame(opcode, payload, masked=False))
                        parts.clear()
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


def upgrade(connection: socket.socket, target: str, host: str, *, token: bool):
    key = base64.b64encode(b"0123456789abcdef").decode("ascii")
    headers = [f"GET {target} HTTP/1.1", f"Host: {host}",
               "Connection: Upgrade", "Upgrade: websocket",
               f"Sec-WebSocket-Key: {key}", "Sec-WebSocket-Version: 13"]
    if token:
        headers.append(f"Proxy-Authorization: Bearer {TOKEN}")
    connection.sendall(("\r\n".join(headers) + "\r\n\r\n").encode("ascii"))
    response = receive_header(connection)
    return response.split(b"\r\n", 1)[0]


class ProductWebSocket(unittest.TestCase):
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
                            connection.sendall(frame(8, b"\x03\xe8", masked=True))
                            self.assertEqual(receive_frame(connection)[0], 8)
                history = product.command("HISTORY", "history")
                self.assertEqual(len(history["rows"]), 2)
                self.assertEqual([row["received_response"]["status"]
                                  for row in history["rows"]], [101, 101])
                ws_history = product.command("WS HISTORY", "ws-history")
                self.assertEqual(len(ws_history["rows"]), 4)
                self.assertEqual([row["direction"] for row in ws_history["rows"]],
                                 ["client-to-origin", "origin-to-client"] * 2)
                self.assertEqual([row["outcome"] for row in ws_history["rows"]],
                                 ["forwarded"] * 4)
                self.assertTrue(all(row["original_availability"] == "omitted-by-policy"
                                    and row["original_base64"] is None and
                                    row["transmitted_base64"] is None
                                    for row in ws_history["rows"]))
                self.assertTrue(plain.errors.empty() and secure.errors.empty())
            reopened = json.loads(subprocess.check_output(
                [http_product.MAPP, "proxy", "ws-reopen", "--project", str(project)],
                text=True))
            self.assertEqual(reopened["event"], "ws-reopened")
            self.assertEqual(reopened["rows"], ws_history["rows"])


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: proxy-product-ws.py MAPP_EXECUTABLE")
    http_product.MAPP = sys.argv[1]
    unittest.main(argv=[sys.argv[0]])
