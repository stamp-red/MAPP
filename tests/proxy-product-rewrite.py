"""Owned client -> MAPP -> owned origin acceptance for project rewrite rules."""

from __future__ import annotations

import base64
import hashlib
import importlib.util
import queue
import socket
import subprocess
import sys
import threading
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def load(name: str, file: str):
    spec = importlib.util.spec_from_file_location(name, ROOT / "tests" / file)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


http = load("map192_http", "proxy-product-e2e.py")
ws = load("map192_ws", "proxy-product-ws.py")
fixture = http.fixture
H2_PEER = ""


def token(value: bytes) -> str:
    return base64.b64encode(value).decode("ascii") if value else "~"


def optional_hex(value: str | None) -> str:
    return value.encode("utf-8").hex() if value else ("-" if value == "" else ".")


def rule(name: str, target: int, before: bytes, after: bytes, port: int, *,
         header: str = "", path: str, method: str = "GET", enabled: bool = True,
         status: int | None = None, host: str = "127.0.0.1") -> dict:
    return dict(id=name, target=target, find=before, replace=after,
                host=host, port=port, path=path, method=method,
                header=header, enabled=enabled, status=status)


def wire(rules: list[dict]) -> bytes:
    rows = ["MR1"]
    for item in rules:
        fields = [item["id"].encode().hex(), "1" if item["enabled"] else "0",
                  str(item["target"]), optional_hex(item["header"]),
                  item["find"].hex(), item["replace"].hex(),
                  optional_hex(item["host"]), str(item["port"]),
                  optional_hex(item["path"]), optional_hex(item["method"]),
                  str(item["status"]) if item["status"] else ".", "."]
        rows.append("\t".join(fields))
    return ("\n".join(rows) + "\n").encode("ascii")


def save(product, rules: list[dict], revision: int) -> dict:
    state = product.command(f"RULE SAVE {revision} {token(wire(rules))}", "rules")
    assert state["revision"] == revision + 1 and state["active"] is True, state
    return state


def preview(product, target: int, value: bytes, port: int, *, header: str = "",
            path: str, method: str = "GET", status: int | None = None,
            media: str = "") -> dict:
    line = (f"RULE PREVIEW {target} {token(b'127.0.0.1')} {port} "
            f"{token(path.encode())} {token(method.encode())} "
            f"{status if status else '~'} {token(media.encode())} "
            f"{token(header.encode())} {token(value)}")
    return product.command(line, "rule-preview")


def headers(fields) -> dict[str, str]:
    return {name.lower(): value for name, value in fields}


def wait_rows(product, count: int, *, websocket: bool = False) -> list[dict]:
    command, event = ("WS HISTORY", "ws-history") if websocket else ("HISTORY", "history")
    deadline = time.monotonic() + fixture.SOCKET_TIMEOUT
    rows = []
    while time.monotonic() < deadline:
        rows = product.command(command, event)["rows"]
        if len(rows) == count and all(row["outcome"] in ("complete", "forwarded") for row in rows):
            return rows
        time.sleep(0.02)
    raise AssertionError(f"expected {count} terminal {'WS' if websocket else 'HTTP'} rows; "
                         f"observed {len(rows)}")


def ready_view(product, item: dict) -> dict:
    deadline = time.monotonic() + fixture.SOCKET_TIMEOUT
    view = {}
    while time.monotonic() < deadline:
        view = product.command(f"INTERCEPT VIEW {item['id']} 1", "intercept-view")
        if view["body_ready"]:
            return view
        time.sleep(0.02)
    raise AssertionError(f"bounded queued body did not become reviewable: {view!r}")


class RewriteProduct(unittest.TestCase):
    def test_paused_h2_source_rule_stage_manual_choice_and_revert(self):
        roles = fixture.inspection_origin_roles()["inspection_origin_valid"]
        origin = subprocess.Popen(
            [H2_PEER, "origin", str(roles["certificate"]), str(roles["private_key"])],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, bufsize=1)
        try:
            line = origin.stdout.readline().split()
            self.assertEqual((line[0], len(line)), ("PORT", 2))
            port = int(line[1])

            class H2Origin:
                def port(self, _kind: str) -> int:
                    return port

            with http.product_directory() as root:
                bearer = root / "bearer"
                bearer.write_text(http.TOKEN + "\n", encoding="ascii")
                http.secure_token_file(bearer)
                public_ca = root / "inspection-public-ca.crt"
                scope = http.private_scope_file(root, (
                    f"h2-paused-request intercept request include localhost {port} "
                    "/rewrite-owned POST * *",
                    f"h2-paused-response intercept response include localhost {port} "
                    "/rewrite-owned POST 200 text/plain",
                ))
                rules = [rule("h2-req-header", 0, b"A", b"B", port,
                              header="x-owned-request", path="/rewrite-owned",
                              method="POST", host="localhost"),
                         rule("h2-req-body", 1, b"A", b"BB", port,
                              path="/rewrite-owned", method="POST", host="localhost"),
                         rule("h2-resp-header", 2, b"A", b"B", port,
                              header="x-owned-response", path="/rewrite-owned",
                              method="POST", status=200, host="localhost"),
                         rule("h2-resp-body", 3, b"A", b"BB", port,
                              path="/rewrite-owned", method="POST", status=200,
                              host="localhost")]
                with http.ProductProxy(root / "project.db", bearer, H2Origin(),
                                       root / "inspection-ca", public_ca,
                                       roles["trust_certificate"], scope_file=scope) as product:
                    save(product, rules, 1)
                    product.command("INTERCEPT ON", "intercept-action")
                    for number, expected in enumerate((b"CCC", b"A")):
                        peer = subprocess.Popen(
                            [H2_PEER, "client-rewrite-pause", str(product.port), str(port),
                             str(bearer), str(public_ca)], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            text=True, bufsize=1)
                        try:
                            request = http.wait_for_intercepts(product, 1)["queued"][0]
                            self.assertEqual((request["phase"], request["client_stream_id"]),
                                             ("request", 1))
                            view = ready_view(product, request)
                            self.assertIn(b"x-owned-request: a\r\n",
                                          base64.b64decode(view["source_header_b64"]).lower())
                            self.assertIn(b"x-owned-request: b\r\n",
                                          base64.b64decode(view["staged_header_b64"]).lower())
                            self.assertEqual(base64.b64decode(view["source_body_b64"]), b"A")
                            self.assertEqual(base64.b64decode(view["staged_body_b64"]), b"BB")
                            action = (f"INTERCEPT EDIT {request['id']} 1 BODY {token(expected)}"
                                      if expected == b"CCC" else
                                      f"INTERCEPT EDIT {request['id']} 1 REVERT")
                            self.assertEqual(product.command(action, "intercept-edit")
                                             ["revision"], 2)
                            product.command(f"INTERCEPT FORWARD {request['id']}",
                                            "intercept-action")
                            response = http.wait_for_intercepts(product, 1)["queued"][0]
                            self.assertEqual((response["phase"], response["client_stream_id"]),
                                             ("response", 1))
                            view = ready_view(product, response)
                            self.assertIn(b"x-owned-response: a\r\n",
                                          base64.b64decode(view["source_header_b64"]).lower())
                            self.assertIn(b"x-owned-response: b\r\n",
                                          base64.b64decode(view["staged_header_b64"]).lower())
                            self.assertEqual(base64.b64decode(view["source_body_b64"]), b"A")
                            self.assertEqual(base64.b64decode(view["staged_body_b64"]), b"BB")
                            action = (f"INTERCEPT EDIT {response['id']} 1 BODY {token(expected)}"
                                      if expected == b"CCC" else
                                      f"INTERCEPT EDIT {response['id']} 1 REVERT")
                            self.assertEqual(product.command(action, "intercept-edit")
                                             ["revision"], 2)
                            product.command(f"INTERCEPT FORWARD {response['id']}",
                                            "intercept-action")
                            output = []
                            lines = queue.Queue()
                            threading.Thread(target=lambda: [lines.put(line) for line in
                                             peer.stdout], daemon=True).start()
                            while True:
                                line = lines.get(timeout=fixture.SOCKET_TIMEOUT)
                                if not line:
                                    raise AssertionError("owned H2 peer ended before completion: " +
                                                         peer.stderr.read())
                                output.append(line.strip())
                                if line.startswith("VERIFIED TLS h2 localhost"):
                                    break
                            self.assertIn(f"RESULT 1 200 {len(expected)} " +
                                          hashlib.sha256(expected).hexdigest(), output)
                            self.assertIn(f"OWNED_HEADER 1 " +
                                          ("B" if expected == b"CCC" else "A"), output)
                            self.assertIn(f"OWNED_LENGTH 1 {len(expected)}", output)
                            peer.stdin.write("CLOSE\n")
                            peer.stdin.flush()
                            peer.stdin.close()
                            self.assertEqual(peer.wait(timeout=fixture.SOCKET_TIMEOUT), 0,
                                             peer.stderr.read())
                            rows = wait_rows(product, 2 * (number + 1))
                            row = rows[2 * number]
                            self.assertEqual(row["original_request"]["body"]["observed_bytes"], 1)
                            self.assertEqual(row["transmitted_request"]["body"]["observed_bytes"],
                                             len(expected))
                            self.assertEqual(row["received_response"]["body"]["observed_bytes"], 1)
                            self.assertEqual(row["delivered_response"]["body"]["observed_bytes"],
                                             len(expected))
                        finally:
                            if peer.poll() is None:
                                peer.kill()
                                peer.wait(timeout=fixture.SOCKET_TIMEOUT)
                            for pipe in (peer.stdin, peer.stdout, peer.stderr):
                                if pipe is not None:
                                    pipe.close()
            origin.terminate()
            upstream, error = origin.communicate(timeout=fixture.SOCKET_TIMEOUT)
            self.assertIn("ORIGIN 1 POST /rewrite-owned 3 " +
                          hashlib.sha256(b"CCC").hexdigest(), upstream, error)
            self.assertIn("ORIGIN 1 POST /rewrite-owned 1 " +
                          hashlib.sha256(b"A").hexdigest(), upstream, error)
            self.assertIn("ORIGIN_HEADER 1 B", upstream, error)
            self.assertIn("ORIGIN_HEADER 1 A", upstream, error)
            self.assertIn("ORIGIN_LENGTH 1 3", upstream, error)
            self.assertIn("ORIGIN_LENGTH 1 1", upstream, error)
        finally:
            if origin.poll() is None:
                origin.terminate()
                origin.wait(timeout=fixture.SOCKET_TIMEOUT)
            for pipe in (origin.stdin, origin.stdout, origin.stderr):
                if pipe is not None:
                    pipe.close()

    def test_paused_http_source_rule_stage_manual_choice_and_revert(self):
        with http.product_directory() as root, fixture.OriginFixture("map192-paused") as origin:
            bearer = root / "bearer"
            bearer.write_text(http.TOKEN + "\n", encoding="ascii")
            http.secure_token_file(bearer)
            port = origin.port("http")
            scope = http.private_scope_file(root, (
                f"paused-request intercept request include 127.0.0.1 {port} "
                "/rewrite-owned POST * *",
                f"paused-response intercept response include 127.0.0.1 {port} "
                "/rewrite-owned POST 200 text/plain",
            ))
            rules = [rule("request-header", 0, b"A", b"B", port,
                          header="X-Owned-Request", path="/rewrite-owned", method="POST"),
                     rule("request-body", 1, b"A", b"B", port,
                          path="/rewrite-owned", method="POST"),
                     rule("response-header", 2, b"A", b"B", port,
                          header="X-Owned-Response", path="/rewrite-owned", method="POST",
                          status=200),
                     rule("response-body", 3, b"A", b"B", port,
                          path="/rewrite-owned", method="POST", status=200)]
            with http.ProductProxy(root / "project.db", bearer, origin,
                                   scope_file=scope) as product:
                save(product, rules, 1)
                product.command("INTERCEPT ON", "intercept-action")
                with ThreadPoolExecutor(max_workers=1) as clients:
                    for expected in (b"C", b"A"):
                        pending = clients.submit(fixture.request_via_proxy_once,
                            origin, "http", product.port, "POST", "/rewrite-owned",
                            (("X-Owned-Request", "A"), ("Content-Type", "text/plain")),
                            b"A", (("Proxy-Authorization", "Bearer " + http.TOKEN),))
                        request = http.wait_for_intercepts(product, 1)["queued"][0]
                        self.assertEqual(request["phase"], "request")
                        self.assertEqual(origin.accepted_connections("http"),
                                         0 if expected == b"C" else 1)
                        view = ready_view(product, request)
                        self.assertIn(b"X-Owned-Request: A\r\n",
                                      base64.b64decode(view["source_header_b64"]))
                        self.assertIn(b"X-Owned-Request: B\r\n",
                                      base64.b64decode(view["staged_header_b64"]))
                        self.assertEqual(base64.b64decode(view["source_body_b64"]), b"A")
                        self.assertEqual(base64.b64decode(view["staged_body_b64"]), b"B")
                        if expected == b"C":
                            edit = product.command(
                                f"INTERCEPT EDIT {request['id']} 1 BODY {token(b'C')}",
                                "intercept-edit")
                        else:
                            edit = product.command(
                                f"INTERCEPT EDIT {request['id']} 1 REVERT", "intercept-edit")
                        self.assertEqual(edit["revision"], 2)
                        self.assertEqual(product.command(
                            f"INTERCEPT FORWARD {request['id']}",
                            "intercept-action")["affected"], 1)
                        response = http.wait_for_intercepts(product, 1)["queued"][0]
                        self.assertEqual(response["phase"], "response")
                        view = ready_view(product, response)
                        self.assertIn(b"X-Owned-Response: A\r\n",
                                      base64.b64decode(view["source_header_b64"]))
                        self.assertIn(b"X-Owned-Response: B\r\n",
                                      base64.b64decode(view["staged_header_b64"]))
                        self.assertEqual(base64.b64decode(view["source_body_b64"]), b"A")
                        self.assertEqual(base64.b64decode(view["staged_body_b64"]), b"B")
                        if expected == b"C":
                            edit = product.command(
                                f"INTERCEPT EDIT {response['id']} 1 BODY {token(b'C')}",
                                "intercept-edit")
                            self.assertEqual(edit["revision"], 2)
                        else:
                            changed_status = product.command(
                                f"INTERCEPT EDIT {response['id']} 1 STATUS 201",
                                "intercept-edit")
                            self.assertEqual(changed_status["revision"], 2)
                            edit = product.command(
                                f"INTERCEPT EDIT {response['id']} 2 REVERT", "intercept-edit")
                            self.assertEqual(edit["revision"], 3)
                            restored = product.command(
                                f"INTERCEPT VIEW {response['id']} 3", "intercept-view")
                            self.assertIn(b" 200 ",
                                          base64.b64decode(restored["staged_header_b64"]))
                        product.command(f"INTERCEPT FORWARD {response['id']}",
                                        "intercept-action")
                        status, response_headers, response_body = pending.result(
                            timeout=fixture.SOCKET_TIMEOUT)
                        self.assertEqual((status, response_body), (200, expected))
                        self.assertEqual(headers(response_headers)["x-owned-response"],
                                         "B" if expected == b"C" else "A")
                        upstream = origin.transcript.snapshot()[-1]
                        self.assertEqual(upstream.body, expected)
                        self.assertEqual(headers(upstream.headers)["x-owned-request"],
                                         "B" if expected == b"C" else "A")
                rows = wait_rows(product, 2)
                self.assertEqual([row["outcome"] for row in rows], ["complete", "complete"])

    def test_paused_ws_source_rule_stage_manual_choice_and_revert(self):
        with http.product_directory() as root, ws.OwnedEcho(False) as echo:
            bearer = root / "bearer"
            bearer.write_text(http.TOKEN + "\n", encoding="ascii")
            http.secure_token_file(bearer)
            scope = http.private_scope_file(root, (
                f"paused-ws intercept request include 127.0.0.1 {echo.port_number} "
                "/echo GET * *",
            ))
            selected = rule("ws-rule", 4, b"A", b"B", echo.port_number, path="/echo")
            handshake_header = rule("upgrade-header-excluded", 0, b"A", b"B",
                                    echo.port_number, header="X-Owned-Note", path="/echo")
            with http.ProductProxy(root / "project.db", bearer, echo,
                                   scope_file=scope, ws_retain_payload=True) as product:
                save(product, [selected, handshake_header], 1)
                self.assertEqual(base64.b64decode(preview(
                    product, 0, b"A", echo.port_number, header="X-Owned-Note",
                    path="/echo")["result_base64"]), b"B")
                product.command("INTERCEPT ON", "intercept-action")
                connection = socket.create_connection(("127.0.0.1", product.port),
                                                      fixture.SOCKET_TIMEOUT)
                connection.settimeout(fixture.SOCKET_TIMEOUT)
                with connection:
                    authority = f"127.0.0.1:{echo.port_number}"
                    connection.sendall((
                        f"GET ws://{authority}/echo HTTP/1.1\r\nHost: {authority}\r\n"
                        "Connection: Upgrade\r\nUpgrade: websocket\r\n"
                        "Sec-WebSocket-Key: MDEyMzQ1Njc4OWFiY2RlZg==\r\n"
                        "Sec-WebSocket-Version: 13\r\nX-Owned-Note: A\r\n"
                        f"Proxy-Authorization: Bearer {http.TOKEN}\r\n\r\n"
                    ).encode("ascii"))
                    self.assertTrue(ws.receive_header(connection).startswith(
                        b"HTTP/1.1 101 Switching Protocols\r\n"))
                    forwarded_upgrade = echo.handshake_headers.get(
                        timeout=fixture.SOCKET_TIMEOUT).lower()
                    self.assertIn(b"x-owned-note: a\r\n", forwarded_upgrade)
                    self.assertNotIn(b"x-owned-note: b\r\n", forwarded_upgrade)
                    for expected in (b"C", b"A"):
                        connection.sendall(ws.frame(1, b"A", masked=True))
                        item = ws.wait_for_queue(product, 1)[0]
                        view = product.command(f"INTERCEPT VIEW {item['id']} 1",
                                               "intercept-view")
                        self.assertEqual(base64.b64decode(view["source_body_b64"]), b"A")
                        self.assertEqual(base64.b64decode(view["staged_body_b64"]), b"B")
                        action = (f"INTERCEPT EDIT {item['id']} 1 BODY {token(b'C')}"
                                  if expected == b"C" else
                                  f"INTERCEPT EDIT {item['id']} 1 REVERT")
                        self.assertEqual(product.command(action, "intercept-edit")["revision"], 2)
                        product.command(f"INTERCEPT FORWARD {item['id']}",
                                        "intercept-action")
                        self.assertEqual(echo.messages.get(timeout=fixture.SOCKET_TIMEOUT),
                                         (1, expected))
                        self.assertEqual(ws.receive_message(connection), (1, expected))
                    connection.sendall(ws.frame(8, b"\x03\xe9", masked=True))
                    self.assertEqual(ws.receive_frame(connection)[0], 8)
                rows = wait_rows(product, 4, websocket=True)
                self.assertEqual([base64.b64decode(row["transmitted_base64"])
                                  for row in rows], [b"C", b"C", b"A", b"A"])
                self.assertEqual([base64.b64decode(row["original_base64"])
                                  for row in rows], [b"A", b"C", b"A", b"A"])

    def test_selected_unsafe_body_fails_before_origin_and_streaming_is_unchanged(self):
        with http.product_directory() as root, fixture.OriginFixture("map192-bounds") as origin:
            bearer = root / "bearer"
            bearer.write_text(http.TOKEN + "\n", encoding="ascii")
            http.secure_token_file(bearer)
            port = origin.port("http")
            rules = [rule("bounded-request", 1, b"A", b"B", port,
                          path="/rewrite-owned", method="POST"),
                     rule("binary-unselected", 3, b"A", b"B", port,
                          path="/binary"),
                     rule("sse-unselected", 3, b"data", b"changed", port,
                          path="/events"),
                     rule("sse-ows-unselected", 3, b"data", b"changed", port,
                          path="/events-ows")]
            with http.ProductProxy(root / "project.db", bearer, origin) as product:
                save(product, rules, 1)
                before = origin.accepted_connections("http")
                for body in (b"A" * 65537, b"\xff"):
                    status, _, _ = fixture.request_via_proxy_once(
                        origin, "http", product.port, "POST", "/rewrite-owned",
                        headers=(("Content-Type", "text/plain"),), body=body,
                        proxy_headers=(("Proxy-Authorization",
                                        "Bearer " + http.TOKEN),))
                    self.assertEqual(status, 422)
                    self.assertEqual(origin.accepted_connections("http"), before)
                status, _, body = http.authorized_http_request(origin, product.port,
                                                               "/binary")
                self.assertEqual((status, body), (200, b"\x00\xffOK"))
                for path in ("/events", "/events-ows"):
                    origin.first_event_sent.clear()
                    origin.release_events.clear()
                    with ThreadPoolExecutor(max_workers=1) as clients:
                        pending = clients.submit(http.authorized_http_request,
                                                 origin, product.port, path)
                        self.assertTrue(origin.first_event_sent.wait(fixture.SOCKET_TIMEOUT))
                        origin.release_events.set()
                        status, _, body = pending.result(timeout=fixture.SOCKET_TIMEOUT)
                    self.assertEqual((status, body),
                                     (200, b"data: one\n\ndata: two\n\n"))

    def test_h1_and_h2_clients_rewrite_owned_h2_origin_response(self):
        roles = fixture.inspection_origin_roles()["inspection_origin_valid"]
        origin = subprocess.Popen(
            [H2_PEER, "origin", str(roles["certificate"]), str(roles["private_key"])],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, bufsize=1)
        try:
            ready = queue.Queue()
            threading.Thread(target=lambda: ready.put(origin.stdout.readline()),
                             daemon=True).start()
            line = ready.get(timeout=fixture.SOCKET_TIMEOUT).split()
            self.assertEqual((line[0], len(line)), ("PORT", 2))
            port = int(line[1])

            class H2Origin:
                def port(self, _kind: str) -> int:
                    return port

            with http.product_directory() as root:
                bearer = root / "bearer"
                bearer.write_text(http.TOKEN + "\n", encoding="ascii")
                http.secure_token_file(bearer)
                public_ca = root / "inspection-public-ca.crt"
                rules = []
                for target, header in ((0, "x-owned-request"),
                                       (2, "x-owned-response"), (3, "")):
                    pairs = (("first", b"A", b"BB"), ("second", b"BB", b"CCC")) \
                        if target == 3 else (("first", b"A", b"B"),
                                             ("second", b"B", b"C"))
                    for name, before, after in pairs:
                        rules.append(rule(f"h2-{target}-{name}", target, before, after,
                                          port, header=header, path="/rewrite-owned",
                                          status=200 if target >= 2 else None,
                                          host="localhost"))
                for target, header in ((0, "x-owned-request"), (1, ""),
                                       (2, "x-owned-response"), (3, "")):
                    for name, before, after in (("first", b"A", b"BB"),
                                                ("second", b"BB", b"CCC")):
                        rules.append(rule(f"h2-post-{target}-{name}", target,
                                          before, after, port, header=header,
                                          path="/rewrite-owned", method="POST",
                                          status=200 if target >= 2 else None,
                                          host="localhost"))
                with http.ProductProxy(root / "project.db", bearer, H2Origin(),
                                       root / "inspection-ca", public_ca,
                                       roles["trust_certificate"]) as product:
                    save(product, rules, 1)
                    response = http.inspected_request(product.port, port, public_ca,
                                                      "GET", "/rewrite-owned",
                                                      include_headers=True)
                    self.assertEqual((response[0], response[2]), (200, b"CCC"))
                    self.assertEqual(headers(response[1])["x-owned-response"], "C")
                    self.assertEqual(headers(response[1])["content-length"], "3")
                    posted = http.inspected_request(
                        product.port, port, public_ca, "POST", "/rewrite-owned", b"A",
                        include_headers=True,
                        request_headers=(("X-Owned-Request", "A"),
                                         ("Content-Type", "text/plain")))
                    self.assertEqual((posted[0], posted[2]), (200, b"CCC"),
                                     headers(posted[1]))
                    self.assertEqual(headers(posted[1])["content-length"], "3")
                    self.assertEqual(headers(posted[1])["x-owned-response"], "CCC")
                    client = subprocess.run(
                        [H2_PEER, "client-rewrite", str(product.port), str(port),
                         str(bearer), str(public_ca)], input="CLOSE\n", text=True,
                        capture_output=True, timeout=fixture.SOCKET_TIMEOUT * 3)
                    self.assertEqual(client.returncode, 0, client.stderr)
                    self.assertIn("VERIFIED TLS h2 localhost", client.stdout)
                    self.assertIn("OWNED_HEADER 1 C", client.stdout)
                    self.assertIn("RESULT 1 200 3 " + hashlib.sha256(b"CCC").hexdigest(),
                                  client.stdout)
                    posted_h2 = subprocess.run(
                        [H2_PEER, "client-rewrite-pause", str(product.port), str(port),
                         str(bearer), str(public_ca)], input="CLOSE\n", text=True,
                        capture_output=True, timeout=fixture.SOCKET_TIMEOUT * 3)
                    self.assertEqual(posted_h2.returncode, 0, posted_h2.stderr)
                    self.assertIn("RESULT 1 200 3 " + hashlib.sha256(b"CCC").hexdigest(),
                                  posted_h2.stdout)
                    self.assertIn("OWNED_LENGTH 1 3", posted_h2.stdout)
                    rows = wait_rows(product, 6)
                    self.assertEqual([row["protocol"] for row in rows],
                                     ["HTTP/1.1", "HTTP/1.1", "HTTP/2", "HTTP/2",
                                      "HTTP/2", "HTTP/2"])
                    self.assertEqual([row["origin_protocol"] for row in rows],
                                     ["HTTP/2"] * 6)
                    self.assertEqual([row["delivered_response"]["body"]["observed_bytes"]
                                      for row in rows],
                                     [3, 3, 3, len(b"fictional-portable-h2-origin\x00\xff"),
                                      3, len(b"fictional-portable-h2-origin\x00\xff")])
                    self.assertEqual((rows[1]["original_request"]["body"]["observed_bytes"],
                                      rows[1]["transmitted_request"]["body"]["observed_bytes"],
                                      rows[1]["received_response"]["body"]["observed_bytes"],
                                      rows[1]["delivered_response"]["body"]["observed_bytes"]),
                                     (1, 3, 1, 3))
                    for phase, expected_length in (("original_request", "1"),
                                                   ("transmitted_request", "3"),
                                                   ("received_response", "1"),
                                                   ("delivered_response", "3")):
                        fields = {field["name"].lower(): field["value"]
                                  for field in rows[1][phase]["headers"]}
                        self.assertEqual(fields.get("content-length"), expected_length,
                                         (phase, fields))
                    self.assertEqual((rows[4]["original_request"]["body"]["observed_bytes"],
                                      rows[4]["transmitted_request"]["body"]["observed_bytes"],
                                      rows[4]["received_response"]["body"]["observed_bytes"],
                                      rows[4]["delivered_response"]["body"]["observed_bytes"]),
                                     (1, 3, 1, 3))
                paused_scope = http.private_scope_file(root, (
                    f"inspected-post intercept request include localhost {port} "
                    "/rewrite-owned POST * *",
                ))
                paused_rules = [rule("inspected-header", 0, b"A", b"BB", port,
                                     header="x-owned-request", path="/rewrite-owned",
                                     method="POST", host="localhost"),
                                rule("inspected-body", 1, b"A", b"BB", port,
                                     path="/rewrite-owned", method="POST",
                                     host="localhost")]
                with http.ProductProxy(root / "paused.db", bearer, H2Origin(),
                                       root / "inspection-ca", public_ca,
                                       roles["trust_certificate"],
                                       scope_file=paused_scope) as paused:
                    save(paused, paused_rules, 1)
                    paused.command("INTERCEPT ON", "intercept-action")
                    with ThreadPoolExecutor(max_workers=1) as clients:
                        pending = clients.submit(
                            http.inspected_request, paused.port, port, public_ca,
                            "POST", "/rewrite-owned", b"A", include_headers=True,
                            request_headers=(("X-Owned-Request", "A"),
                                             ("Content-Type", "text/plain")))
                        queued = http.wait_for_intercepts(paused, 1)["queued"][0]
                        self.assertEqual(queued["phase"], "request")
                        view = ready_view(paused, queued)
                        self.assertIn(b"x-owned-request: a\r\n",
                                      base64.b64decode(view["source_header_b64"]).lower())
                        self.assertIn(b"x-owned-request: bb\r\n",
                                      base64.b64decode(view["staged_header_b64"]).lower())
                        self.assertEqual(base64.b64decode(view["source_body_b64"]), b"A")
                        self.assertEqual(base64.b64decode(view["staged_body_b64"]), b"BB")
                        paused.command(f"INTERCEPT FORWARD {queued['id']}",
                                       "intercept-action")
                        received = pending.result(timeout=fixture.SOCKET_TIMEOUT)
                    self.assertEqual((received[0], received[2]), (200, b"A"))
                    paired = wait_rows(paused, 1)[0]
                    self.assertEqual((paired["original_request"]["body"]["observed_bytes"],
                                      paired["transmitted_request"]["body"]["observed_bytes"]),
                                     (1, 2))
            origin.terminate()
            upstream_output, upstream_error = origin.communicate(
                timeout=fixture.SOCKET_TIMEOUT)
            self.assertIn("ORIGIN_HEADER 1 C\n", upstream_output, upstream_error)
            self.assertIn("ORIGIN_HEADER 1 CCC\n", upstream_output, upstream_error)
            self.assertIn("ORIGIN 1 POST /rewrite-owned 3 " +
                          hashlib.sha256(b"CCC").hexdigest(), upstream_output, upstream_error)
            self.assertIn("ORIGIN 1 POST /rewrite-owned 2 " +
                          hashlib.sha256(b"BB").hexdigest(), upstream_output, upstream_error)
            self.assertIn("ORIGIN_HEADER 1 BB\n", upstream_output, upstream_error)
        finally:
            if origin.poll() is None:
                origin.terminate()
                try:
                    origin.wait(timeout=fixture.SOCKET_TIMEOUT)
                except subprocess.TimeoutExpired:
                    origin.kill()
                    origin.wait(timeout=fixture.SOCKET_TIMEOUT)
            if origin.stdin and not origin.stdin.closed: origin.stdin.close()
            if origin.stdout and not origin.stdout.closed: origin.stdout.close()
            if origin.stderr and not origin.stderr.closed: origin.stderr.close()

    def test_live_capture_and_rule_revisions_share_project_writer(self):
        with http.product_directory() as root, fixture.OriginFixture("map192-race") as origin:
            bearer = root / "bearer"
            bearer.write_text(http.TOKEN + "\n", encoding="ascii")
            http.secure_token_file(bearer)
            selected = rule("live-header", 0, b"A", b"B", origin.port("http"),
                            header="X-Owned-Request", path="/rewrite-owned")
            with http.ProductProxy(root / "project.db", bearer, origin) as product:
                save(product, [selected], 1)

                def request_owned():
                    result = fixture.request_via_proxy_once(
                        origin, "http", product.port, "GET", "/rewrite-owned",
                        headers=(("X-Owned-Request", "A"),),
                        proxy_headers=(("Proxy-Authorization",
                                        "Bearer " + http.TOKEN),))
                    self.assertEqual((result[0], result[2]), (200, b"A"))

                with ThreadPoolExecutor(max_workers=3) as clients:
                    jobs = [clients.submit(request_owned) for _ in range(36)]
                    revision = 2
                    for cycle in range(12):
                        state = save(product, [dict(selected, enabled=cycle % 2 == 0)], revision)
                        revision = state["revision"]
                        state = product.command(f"RULE UNDO {revision}", "rules")
                        self.assertEqual(state["revision"], revision + 1)
                        revision = state["revision"]
                        state = product.command(f"RULE REDO {revision}", "rules")
                        self.assertEqual(state["revision"], revision + 1)
                        revision = state["revision"]
                    for job in jobs:
                        job.result(timeout=fixture.SOCKET_TIMEOUT * 3)
                rows = wait_rows(product, 36)
                self.assertEqual(len(rows), 36)
                self.assertEqual(len(origin.transcript.snapshot()), 36)
                self.assertEqual({headers(item.headers)["x-owned-request"]
                                  for item in origin.transcript.snapshot()} - {"A", "B"}, set())
                self.assertTrue(all(row["outcome"] == "complete" for row in rows))

    def test_http_order_preview_wire_undo_reopen_and_fail_closed(self):
        with http.product_directory() as root, fixture.OriginFixture("map192-http") as origin:
            bearer = root / "bearer"
            bearer.write_text(http.TOKEN + "\n", encoding="ascii")
            http.secure_token_file(bearer)
            project = root / "project.db"
            port = origin.port("http")
            rules = []
            for target, header in ((0, "X-Owned-Request"), (1, ""),
                                   (2, "X-Owned-Response"), (3, "")):
                pairs = (("first", b"A", b"BB"), ("second", b"BB", b"CCC")) \
                    if target in (1, 3) else (("first", b"A", b"B"),
                                              ("second", b"B", b"C"))
                for name, before, after in pairs:
                    rules.append(rule(f"{target}-{name}", target, before, after, port,
                                      header=header, path="/rewrite-owned", method="POST",
                                      status=200 if target >= 2 else None))

            def exchange(product, expected_header: bytes, expected_body: bytes):
                status, response_headers, body = fixture.request_via_proxy_once(
                    origin, "http", product.port, "POST", "/rewrite-owned",
                    headers=(("X-Owned-Request", "A"), ("Content-Type", "text/plain")),
                    body=b"A", proxy_headers=(("Proxy-Authorization",
                                                "Bearer " + http.TOKEN),))
                self.assertEqual((status, body), (200, expected_body))
                self.assertEqual(headers(response_headers)["x-owned-response"],
                                 expected_header.decode())
                self.assertEqual(headers(response_headers)["content-length"],
                                 str(len(expected_body)))
                observed = origin.transcript.snapshot()[-1]
                self.assertEqual(observed.body, expected_body)
                self.assertEqual(headers(observed.headers)["x-owned-request"],
                                 expected_header.decode())
                self.assertEqual(headers(observed.headers)["content-length"],
                                 str(len(expected_body)))
                self.assertNotIn("proxy-authorization", headers(observed.headers))
                return observed

            with http.ProductProxy(project, bearer, origin) as product:
                self.assertEqual(product.command("RULE LIST", "rules")["revision"], 1)
                state = save(product, rules, 1)
                self.assertEqual(len(state["rules"]), 8)
                for target, header in ((0, "X-Owned-Request"), (1, ""),
                                       (2, "X-Owned-Response"), (3, "")):
                    result = preview(product, target, b"A", port, header=header,
                                     path="/rewrite-owned", method="POST",
                                     status=200 if target >= 2 else None,
                                     media="text/plain" if target in (1, 3) else "")
                    self.assertEqual(base64.b64decode(result["result_base64"]),
                                     b"CCC" if target in (1, 3) else b"C")
                    self.assertEqual(result["changed_rules"],
                                     [f"{target}-first", f"{target}-second"])
                exchange(product, b"C", b"CCC")
                rows = wait_rows(product, 1)
                self.assertEqual((rows[0]["original_request"]["body"]["observed_bytes"],
                                  rows[0]["transmitted_request"]["body"]["observed_bytes"]),
                                 (1, 3))
                self.assertEqual((rows[0]["received_response"]["body"]["observed_bytes"],
                                  rows[0]["delivered_response"]["body"]["observed_bytes"]),
                                 (1, 3))
                original = headers((field["name"], field["value"]) for field in
                                   rows[0]["original_request"]["headers"])
                transmitted = headers((field["name"], field["value"]) for field in
                                      rows[0]["transmitted_request"]["headers"])
                received = headers((field["name"], field["value"]) for field in
                                   rows[0]["received_response"]["headers"])
                delivered = headers((field["name"], field["value"]) for field in
                                    rows[0]["delivered_response"]["headers"])
                self.assertEqual((original["x-owned-request"],
                                  transmitted["x-owned-request"]),
                                 ("[redacted]", "[redacted]"))
                self.assertEqual((received["x-owned-response"],
                                  delivered["x-owned-response"]),
                                 ("[redacted]", "[redacted]"))
                self.assertEqual((original["content-length"], transmitted["content-length"],
                                  received["content-length"], delivered["content-length"]),
                                 ("1", "3", "1", "3"))
                self.assertEqual(rows[0]["outcome"], "complete")

                reordered = [part for target in range(4) for part in
                             (rules[2 * target + 1], rules[2 * target])]
                save(product, reordered, 2)
                self.assertEqual(base64.b64decode(preview(
                    product, 1, b"A", port, path="/rewrite-owned", method="POST",
                    media="text/plain")["result_base64"]), b"BB")
                exchange(product, b"B", b"BB")
                disabled = [dict(item, enabled=False) for item in reordered]
                save(product, disabled, 3)
                exchange(product, b"A", b"A")
                self.assertEqual(product.command("RULE UNDO 4", "rules")["revision"], 5)
                exchange(product, b"B", b"BB")
                self.assertEqual(product.command("RULE REDO 5", "rules")["revision"], 6)
                exchange(product, b"A", b"A")

                invalid = rule("route-change", 0, b"127.0.0.1", b"other.invalid",
                               port, header="Host", path="/rewrite-owned", method="POST")
                self.assertEqual(product.command(
                    f"RULE SAVE 6 {token(wire([invalid]))}", "error")["reason"],
                    "rules-invalid")
                self.assertEqual(product.command("RULE LIST", "rules")["revision"], 6)
                self.assertEqual(len(origin.transcript.snapshot()), 5)
                wait_rows(product, 5)
            with http.ProductProxy(project, bearer, origin) as reopened:
                state = reopened.command("RULE LIST", "rules")
                self.assertEqual((state["revision"], len(state["rules"])), (6, 8))
                exchange(reopened, b"A", b"A")

    def test_websocket_text_both_directions_binary_and_live_revision(self):
        with http.product_directory() as root, ws.OwnedEcho(False) as echo:
            bearer = root / "bearer"
            bearer.write_text(http.TOKEN + "\n", encoding="ascii")
            http.secure_token_file(bearer)
            project = root / "project.db"
            rules = [rule("client-first", 4, b"A", b"B", echo.port_number,
                          path="/echo"),
                     rule("client-second", 4, b"B", b"C", echo.port_number,
                          path="/echo"),
                     rule("origin-text", 5, b"C", b"D", echo.port_number,
                          path="/echo")]
            with http.ProductProxy(project, bearer, echo, ws_retain_payload=True) as product:
                save(product, rules, 1)
                connection = socket.create_connection(("127.0.0.1", product.port),
                                                      fixture.SOCKET_TIMEOUT)
                connection.settimeout(fixture.SOCKET_TIMEOUT)
                with connection:
                    self.assertEqual(ws.upgrade(connection,
                        f"ws://127.0.0.1:{echo.port_number}/echo",
                        f"127.0.0.1:{echo.port_number}", token=True),
                        b"HTTP/1.1 101 Switching Protocols")
                    connection.sendall(ws.frame(1, b"A", masked=True))
                    self.assertEqual(echo.messages.get(timeout=fixture.SOCKET_TIMEOUT),
                                     (1, b"C"))
                    self.assertEqual(ws.receive_message(connection), (1, b"D"))
                    # The established bridge uses the new project revision for
                    # the next logical message, while each message stays pinned.
                    save(product, [dict(item, enabled=False) for item in rules], 2)
                    connection.sendall(ws.frame(1, b"A", masked=True))
                    self.assertEqual(echo.messages.get(timeout=fixture.SOCKET_TIMEOUT),
                                     (1, b"A"))
                    self.assertEqual(ws.receive_message(connection), (1, b"A"))
                    connection.sendall(ws.frame(2, b"A\x00\xff", masked=True))
                    self.assertEqual(echo.messages.get(timeout=fixture.SOCKET_TIMEOUT),
                                     (2, b"A\x00\xff"))
                    self.assertEqual(ws.receive_message(connection), (2, b"A\x00\xff"))
                    connection.sendall(ws.frame(8, b"\x03\xe9", masked=True))
                    self.assertEqual(ws.receive_frame(connection)[0], 8)
                rows = wait_rows(product, 6, websocket=True)
                self.assertEqual([(row["direction"], row["kind"]) for row in rows],
                                 [("client-to-origin", "text"), ("origin-to-client", "text"),
                                  ("client-to-origin", "text"), ("origin-to-client", "text"),
                                  ("client-to-origin", "binary"), ("origin-to-client", "binary")])
                self.assertEqual(base64.b64decode(rows[0]["original_base64"]), b"A")
                self.assertEqual(base64.b64decode(rows[0]["transmitted_base64"]), b"C")
                self.assertEqual(base64.b64decode(rows[1]["original_base64"]), b"C")
                self.assertEqual(base64.b64decode(rows[1]["transmitted_base64"]), b"D")
                self.assertTrue(echo.errors.empty())


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: proxy-product-rewrite.py MAPP_EXECUTABLE H2_PEER")
    http.MAPP = sys.argv[1]
    H2_PEER = sys.argv[2]
    # The WS module imports its own HTTP test helper, so set that handle too.
    ws.http_product.MAPP = sys.argv[1]
    unittest.main(argv=[sys.argv[0]])
