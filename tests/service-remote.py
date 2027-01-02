"""Controlled owned HTTP origin through the real mTLS service ingress."""
import base64
import datetime
import hashlib
import http.server
import importlib.util
import pathlib
import queue
import socket
import socketserver
import ssl
import subprocess
import sys
import tempfile
import threading
import time

MODULE = pathlib.Path(__file__).with_name("service-client-auth.py")
spec = importlib.util.spec_from_file_location("owned_client_auth", MODULE)
auth = importlib.util.module_from_spec(spec)
spec.loader.exec_module(auth)
WS_MODULE = pathlib.Path(__file__).with_name("proxy-product-ws.py")
ws_spec = importlib.util.spec_from_file_location("owned_product_ws", WS_MODULE)
ws = importlib.util.module_from_spec(ws_spec)
ws_spec.loader.exec_module(ws)
TOKEN = "0123456789abcdef" * 4


class OwnedOrigin(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, upload_timeout=4):
        self.accepts = 0
        self.requests = []
        self.upload_timeout = upload_timeout
        self.upload_started = threading.Event()
        self.upload_closed = threading.Event()
        self.upload_bytes = bytearray()
        self.upload_close_reason = None
        super().__init__(("127.0.0.1", 0), OwnedHandler)

    def get_request(self):
        result = super().get_request()
        self.accepts += 1
        return result


class OwnedHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_GET(self):
        self.server.requests.append((self.path, dict(self.headers)))
        body = ("owned:" + self.path).encode("ascii")
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        assert self.path == "/slow-upload", self.path
        self.server.requests.append((self.path, dict(self.headers)))
        expected = int(self.headers["Content-Length"])
        self.connection.settimeout(self.server.upload_timeout)
        reason = "complete"
        try:
            while len(self.server.upload_bytes) < expected:
                piece = self.rfile.read(min(4096, expected - len(self.server.upload_bytes)))
                if not piece:
                    reason = "eof"
                    break
                self.server.upload_bytes.extend(piece)
                self.server.upload_started.set()
        except socket.timeout:
            reason = "timeout"
        except (ConnectionResetError, ConnectionAbortedError, BrokenPipeError):
            reason = "reset"
        except OSError:
            reason = "other-error"
        finally:
            self.server.upload_close_reason = reason
            self.server.upload_closed.set()
        if len(self.server.upload_bytes) == expected:
            self.send_response(200)
            self.send_header("Content-Length", "0")
            self.end_headers()

    def log_message(self, *_):
        pass


class OwnedTunnel(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self):
        self.accepts = 0
        self.payloads = []
        super().__init__(("127.0.0.1", 0), OwnedTunnelHandler)

    def get_request(self):
        result = super().get_request()
        self.accepts += 1
        return result


class OwnedTunnelHandler(socketserver.BaseRequestHandler):
    def handle(self):
        self.request.settimeout(3)
        while True:
            try:
                payload = self.request.recv(4096)
            except (socket.timeout, OSError):
                return
            if not payload:
                return
            self.server.payloads.append(payload)
            self.request.sendall(payload)


def server_certificates(root):
    key, cert = root / "server.key", root / "server.pem"
    auth.run_openssl("req", "-x509", "-newkey", "ec", "-pkeyopt",
                     "ec_paramgen_curve:P-256", "-noenc", "-days", "30",
                     "-subj", "/CN=localhost",
                     "-addext", "basicConstraints=critical,CA:FALSE",
                     "-addext", "keyUsage=critical,digitalSignature",
                     "-addext", "extendedKeyUsage=serverAuth",
                     "-addext", "subjectAltName=DNS:localhost,IP:127.0.0.1",
                     "-keyout", key, "-out", cert)
    return key, cert


def reissued_ca_with_key(root, key, name):
    cert = root / f"{name}.pem"
    auth.run_openssl("req", "-x509", "-new", "-key", key, "-days", "30",
                     "-subj", f"/CN={name}",
                     "-addext", "basicConstraints=critical,CA:TRUE",
                     "-addext", "keyUsage=critical,keyCertSign,cRLSign",
                     "-out", cert)
    return cert


def server_leaf_with_key(root, key):
    cert = root / "shared-key-server.pem"
    auth.run_openssl("req", "-x509", "-new", "-key", key, "-days", "30",
                     "-subj", "/CN=localhost",
                     "-addext", "basicConstraints=critical,CA:FALSE",
                     "-addext", "keyUsage=critical,digitalSignature",
                     "-addext", "extendedKeyUsage=serverAuth",
                     "-addext", "subjectAltName=DNS:localhost,IP:127.0.0.1",
                     "-out", cert)
    return cert


def short_lived_client(root):
    key, csr, cert = (root / f"expiring-client.{suffix}"
                      for suffix in ("key", "csr", "pem"))
    auth.run_openssl("req", "-new", "-newkey", "ec", "-pkeyopt",
                     "ec_paramgen_curve:P-256", "-noenc", "-subj",
                     "/CN=owned-expiring-client", "-keyout", key, "-out", csr)
    issued = root / "issued"
    issued.mkdir()
    (root / "index.txt").write_text("")
    (root / "serial").write_text("1000\n")
    config = root / "short-lived-ca.cnf"
    config.write_text(
        "[ca]\ndefault_ca=owned\n[owned]\n"
        f"database={root / 'index.txt'}\nnew_certs_dir={issued}\n"
        f"certificate={root / 'ca.pem'}\nprivate_key={root / 'ca.key'}\n"
        f"serial={root / 'serial'}\ndefault_md=sha256\n"
        "policy=names\nunique_subject=no\n"
        "[names]\ncommonName=supplied\n"
        "[client]\nbasicConstraints=critical,CA:FALSE\n"
        "keyUsage=critical,digitalSignature\n"
        "extendedKeyUsage=clientAuth\n")
    now = datetime.datetime.now(datetime.timezone.utc)
    expiry = now + datetime.timedelta(seconds=12)
    date = lambda value: value.strftime("%Y%m%d%H%M%SZ")
    auth.run_openssl("ca", "-batch", "-notext", "-config", config,
                     "-extensions", "client", "-startdate",
                     date(now - datetime.timedelta(seconds=60)),
                     "-enddate", date(expiry), "-in", csr, "-out", cert)
    return cert, key, expiry.timestamp()


def connect(port, server_cert, client_cert=None, client_key=None, trust=None,
            server_name="localhost", protocols=("http/1.1",)):
    context = ssl.create_default_context(cafile=str(trust or server_cert))
    context.set_alpn_protocols(list(protocols))
    if client_cert:
        context.load_cert_chain(str(client_cert), str(client_key))
    raw = socket.create_connection(("127.0.0.1", port), timeout=3)
    raw.settimeout(3)
    return context.wrap_socket(raw, server_hostname=server_name)


def request(connection, origin_port, credential=True, path="/owned"):
    header = (f"GET http://127.0.0.1:{origin_port}{path} HTTP/1.1\r\n"
              f"Host: 127.0.0.1:{origin_port}\r\n")
    if credential:
        header += f"Proxy-Authorization: Bearer {TOKEN}\r\n"
    connection.sendall((header + "Connection: keep-alive\r\n\r\n").encode("ascii"))
    data = b""
    while b"\r\n\r\n" not in data:
        block = connection.recv(4096)
        assert block, data
        data += block
    head, body = data.split(b"\r\n\r\n", 1)
    if b"Content-Length:" in head:
        length = int(next(line.split(b":", 1)[1].strip() for line in head.split(b"\r\n")
                          if line.lower().startswith(b"content-length:")))
        while len(body) < length:
            body += connection.recv(4096)
        body = body[:length]
    return head, body


def read_header(connection):
    result = bytearray()
    while not result.endswith(b"\r\n\r\n"):
        assert len(result) < 8192
        part = connection.recv(1)
        assert part, result
        result.extend(part)
    return bytes(result)


def assert_closed(connection):
    try:
        assert connection.recv(1) == b"", "revoked session remained open"
    except (ssl.SSLError, ConnectionResetError, ConnectionAbortedError):
        pass


def command(process, text):
    process.stdin.write(text + "\n")
    process.stdin.flush()
    answer = process.stdout.readline().strip()
    assert answer, process.stderr.read()
    return answer


def wait_rows(process, count):
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        row = command(process, "COUNTS")
        fields = row.split()
        assert fields[0] == "COUNTS", row
        if int(fields[1]) == count:
            return [int(value) for value in fields[1:]]
        time.sleep(0.02)
    raise AssertionError(("history count", count, row))


def wait_counter(process, index, threshold):
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        fields = command(process, "COUNTS").split()
        assert fields[0] == "COUNTS", fields
        if int(fields[index]) >= threshold:
            return [int(value) for value in fields[1:]]
        time.sleep(0.02)
    raise AssertionError(("counter", index, threshold, fields))


def denied_exchange(port, server_cert, origin_port, client_cert=None, client_key=None):
    denied = False
    try:
        with connect(port, server_cert, client_cert, client_key) as client:
            client.sendall(
                (f"GET http://127.0.0.1:{origin_port}/blocked HTTP/1.1\r\n"
                 f"Host: 127.0.0.1:{origin_port}\r\n"
                 f"Proxy-Authorization: Bearer {TOKEN}\r\n\r\n").encode())
            denied = not client.recv(32)
    except (ssl.SSLError, ConnectionResetError, BrokenPipeError):
        denied = True
    assert denied, "denied certificate received an HTTP response"


def assert_stalled_origin_is_not_a_closed_leg():
    held = OwnedOrigin(upload_timeout=0.2)
    worker = threading.Thread(target=held.serve_forever, daemon=True)
    worker.start()
    try:
        with socket.create_connection(("127.0.0.1", held.server_port), timeout=2) as client:
            client.sendall(
                ("POST /slow-upload HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                 "Content-Length: 1048576\r\n\r\n").encode("ascii") + b"u" * 4096)
            assert held.upload_started.wait(1)
            assert held.upload_closed.wait(2)
            assert held.upload_close_reason == "timeout", held.upload_close_reason
            assert held.upload_close_reason not in {"eof", "reset"}
    finally:
        held.shutdown()
        held.server_close()


def main(admin_binary, remote_binary, h2_peer_binary):
    import grp
    import os
    import pwd
    assert os.geteuid() != 0
    assert_stalled_origin_is_not_a_closed_leg()
    user = pwd.getpwuid(os.getuid()).pw_name
    group = next(item for item in grp.getgrall() if item.gr_gid > 0 and user in item.gr_mem)
    with tempfile.TemporaryDirectory(prefix="mapp-remote-") as temp:
        root = pathlib.Path(temp)
        runtime, state = root / "run", root / "state"
        runtime.mkdir(mode=0o750)
        state.mkdir(mode=0o700)
        admin = auth.start_host(admin_binary, runtime, state, group)
        with auth.connected(runtime) as client:
            project = auth.exchange(client, 1, "CreateProject")[6]
            other = auth.exchange(client, 2, "CreateProject")[6]
        auth.stop_host(admin)
        ca, (client_cert, tunnel_cert, ws_cert, _, trust_cert) = auth.make_certificates(root, 5)
        other_root = root / "untrusted"
        other_root.mkdir()
        other_ca, (untrusted_cert, _) = auth.make_certificates(other_root)
        _, other_server_cert = server_certificates(other_root)
        server_key, server_cert = server_certificates(root)
        for name, content in (("client-auth/inbound-ca.pem", ca),
                              ("listener-server/cert.pem", server_cert),
                              ("listener-server/key.pem", server_key)):
            path = state / "trust" / name
            path.write_bytes(content.read_bytes())
            path.chmod(0o600)
        admin = auth.start_host(admin_binary, runtime, state, group)
        with auth.connected(runtime) as control:
            identity, _ = auth.enroll(control, project, 10, "a" * 32, client_cert)
        auth.stop_host(admin)
        origin = OwnedOrigin()
        thread = threading.Thread(target=origin.serve_forever, daemon=True)
        thread.start()
        tunnel = OwnedTunnel()
        tunnel_thread = threading.Thread(target=tunnel.serve_forever, daemon=True)
        tunnel_thread.start()
        websocket = ws.OwnedEcho(tls=False)
        h2_role = ws.fixture.inspection_origin_roles()["inspection_origin_valid"]
        h2_origin = subprocess.Popen(
            [h2_peer_binary, "origin", str(h2_role["certificate"]),
             str(h2_role["private_key"])], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, text=True, bufsize=1)
        h2_ready = h2_origin.stdout.readline().strip().split()
        assert len(h2_ready) == 2 and h2_ready[0] == "PORT", h2_ready
        h2_port = int(h2_ready[1])
        token_file = root / "token.txt"
        token_file.write_text(TOKEN)
        token_file.chmod(0o600)
        public_inspection_ca = root / "inspection-ca.pem"
        inspection_store = state / "trust" / "inspection-ca"
        other_remote = subprocess.Popen(
            [remote_binary, str(runtime), str(group.gr_gid), group.gr_name, str(state),
             other, str(origin.server_port), str(tunnel.server_address[1]),
             str(websocket.port_number), str(h2_port),
             str(h2_role["trust_certificate"]), str(inspection_store),
             str(public_inspection_ca)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, text=True, bufsize=1)
        try:
            wrong_ready = other_remote.stdout.readline().strip().split()
            assert len(wrong_ready) == 3 and wrong_ready[0] == "READY", wrong_ready
            denied_exchange(int(wrong_ready[1]), server_cert, origin.server_port,
                            client_cert, root / "client1.key")
            wait_counter(other_remote, 7, 1)
            with auth.connected(runtime) as control:
                status = auth.exchange(control, 90, "ClientIngressStatus", other)
                assert status[3] == "OK" and "identity_denied=1" in status[6], status
            assert origin.accepts == 0 and wait_rows(other_remote, 0)[0] == 0
            assert command(other_remote, "STOP").startswith("STOPPED")
            out, err = other_remote.communicate(timeout=6)
            assert other_remote.returncode == 0 and not err, (out, err)
        finally:
            if other_remote.poll() is None:
                command(other_remote, "STOP")
                other_remote.communicate(timeout=6)
        remote = subprocess.Popen([remote_binary, str(runtime), str(group.gr_gid),
                                   group.gr_name, str(state), project,
                                   str(origin.server_port), str(tunnel.server_address[1]),
                                   str(websocket.port_number), str(h2_port),
                                   str(h2_role["trust_certificate"]), str(inspection_store),
                                   str(public_inspection_ca)],
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True, bufsize=1)
        try:
            line = remote.stdout.readline().strip().split()
            assert len(line) == 3 and line[0] == "READY", (line, remote.stderr.read())
            port = int(line[1])
            assert wait_rows(remote, 0)[0] == 0
            denied_exchange(port, server_cert, origin.server_port)
            denied_exchange(port, server_cert, origin.server_port,
                            untrusted_cert, other_root / "client1.key")
            wait_counter(remote, 6, 2)
            wrong_trust_denied = False
            try:
                with connect(port, server_cert, client_cert, root / "client1.key",
                             trust=ca):
                    pass
            except ssl.SSLCertVerificationError:
                wrong_trust_denied = True
            assert wrong_trust_denied, "client accepted untrusted proxy server certificate"
            wrong_name_denied = False
            try:
                with connect(port, server_cert, client_cert, root / "client1.key",
                             server_name="unowned.invalid"):
                    pass
            except ssl.SSLCertVerificationError:
                wrong_name_denied = True
            assert wrong_name_denied, "client accepted the wrong server hostname"
            unsupported_h2_denied = False
            try:
                with connect(port, server_cert, client_cert, root / "client1.key",
                             protocols=("h2",)):
                    pass
            except ssl.SSLError:
                unsupported_h2_denied = True
            assert unsupported_h2_denied, "outer h2 was silently admitted"
            assert origin.accepts == 0 and wait_rows(remote, 0)[0] == 0
            held = [socket.create_connection(("127.0.0.1", port), timeout=2)
                    for _ in range(8)]
            try:
                wait_counter(remote, 4, 8)
                with socket.create_connection(("127.0.0.1", port), timeout=2):
                    pass
                wait_counter(remote, 9, 1)
                with auth.connected(runtime) as control:
                    status = auth.exchange(control, 91, "ClientIngressStatus", project)
                    assert status[3] == "OK" and "pending=8" in status[6]
                    assert "capacity_denied=1" in status[6], status
                assert origin.accepts == 0 and wait_rows(remote, 0)[0] == 0
            finally:
                for item in held:
                    item.close()
            with connect(port, server_cert, client_cert, root / "client1.key") as denied:
                head, _ = request(denied, origin.server_port, credential=False)
                assert head.startswith(b"HTTP/1.1 407"), head
            assert origin.accepts == 0
            with connect(port, server_cert, client_cert, root / "client1.key") as client:
                head, body = request(client, origin.server_port)
                assert head.startswith(b"HTTP/1.1 200") and body == b"owned:/owned", (head, body)
                assert origin.accepts == 1 and origin.requests[-1][0] == "/owned"
                assert all(name.lower() != "proxy-authorization"
                           for name in origin.requests[-1][1])
                assert wait_rows(remote, 1)[0] == 1
                row = command(remote, "ROWS").split()
                assert row[:2] == ["ROWS", "1"] and len(row) == 3, row
                fields = row[2].split(",")
                assert fields[1] == "GET" and fields[2] == f"127.0.0.1:{origin.server_port}"
                assert fields[3:6] == ["200", "200", "1"] and fields[6:] == ["HTTP/1.1", "1"], row
                with auth.connected(runtime) as control:
                    revoked = auth.exchange(control, 80, "RevokeClient", project, identity)
                    assert revoked[3] == "OK" and revoked[6] == identity, revoked
                    status_reply = auth.exchange(control, 81, "ClientIngressStatus", project)
                    assert status_reply[3] == "OK" and "current_closed=1" in status_reply[6], status_reply
                assert_closed(client)
                assert origin.accepts == 1 and wait_rows(remote, 1)[0] == 1
            try:
                with connect(port, server_cert, client_cert, root / "client1.key") as revoked:
                    request(revoked, origin.server_port)
                raise AssertionError("revoked identity forwarded")
            except (ssl.SSLError, OSError, AssertionError) as failure:
                assert str(failure) != "revoked identity forwarded"
            assert origin.accepts == 1 and wait_rows(remote, 1)[0] == 1
            with auth.connected(runtime) as control:
                tunnel_id, _ = auth.enroll(control, project, 100, "b" * 32, tunnel_cert)
            with connect(port, server_cert, tunnel_cert, root / "client2.key") as client:
                tunnel_port = tunnel.server_address[1]
                client.sendall(
                    (f"CONNECT localhost:{tunnel_port} HTTP/1.1\r\n"
                     f"Host: localhost:{tunnel_port}\r\n"
                     f"Proxy-Authorization: Bearer {TOKEN}\r\n\r\n").encode())
                assert read_header(client).startswith(b"HTTP/1.1 200")
                client.sendall(b"owned-tunnel-payload")
                assert client.recv(64) == b"owned-tunnel-payload"
                assert tunnel.accepts == 1 and tunnel.payloads == [b"owned-tunnel-payload"]
                with auth.connected(runtime) as control:
                    revoked = auth.exchange(control, 120, "RevokeClient", project, tunnel_id)
                    assert revoked[3] == "OK", revoked
                assert_closed(client)
                assert tunnel.payloads == [b"owned-tunnel-payload"]
            with auth.connected(runtime) as control:
                ws_id, _ = auth.enroll(control, project, 130, "c" * 32, ws_cert)
            with connect(port, server_cert, ws_cert, root / "client3.key") as client:
                ws_port = websocket.port_number
                line = ws.upgrade(client, f"ws://127.0.0.1:{ws_port}/echo",
                                  f"127.0.0.1:{ws_port}", token=True)
                assert line.startswith(b"HTTP/1.1 101"), line
                client.sendall(ws.frame(1, b"owned-ws-message", masked=True))
                assert ws.receive_message(client) == (1, b"owned-ws-message")
                assert websocket.accepts == 1
                assert websocket.messages.get(timeout=3) == (1, b"owned-ws-message")
                with auth.connected(runtime) as control:
                    synthetic_other_uid = 65432 if os.getuid() != 65432 else 65431
                    owner_revoke = auth.exchange(control, 149, "Revoke", project,
                                                 str(synthetic_other_uid))
                    assert owner_revoke[3] == "OK", owner_revoke
                    revoked = auth.exchange(control, 150, "RevokeClient", project, ws_id)
                    assert revoked[3] == "OK", revoked
                assert_closed(client)
            assert wait_rows(remote, 2)[0] == 2
            final_rows = command(remote, "ROWS").split()
            assert final_rows[:2] == ["ROWS", "2"] and len(final_rows) == 4, final_rows
            websocket_row = final_rows[3].split(",")
            assert websocket_row[1] == "GET" and websocket_row[3:5] == ["101", "101"]
            assert websocket_row[5] == "3" and websocket_row[6] == "HTTP/1.1", final_rows
            with auth.connected(runtime) as control:
                h2_id, _ = auth.enroll(control, project, 160, "d" * 32, root / "client4.pem")
            peer = subprocess.Popen(
                [h2_peer_binary, "client-remote-slow-revoke", str(port), str(h2_port),
                 str(token_file), str(public_inspection_ca), str(server_cert),
                 str(root / "client4.pem"), str(root / "client4.key")],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                text=True, bufsize=1)
            peer_lines = queue.Queue()
            def read_peer():
                for line in peer.stdout:
                    peer_lines.put(line.rstrip("\n"))
                peer_lines.put(None)
            peer_reader = threading.Thread(target=read_peer, daemon=True)
            peer_reader.start()
            observed = []
            try:
                while not any(line.startswith("SIBLING_COMPLETE ") for line in observed):
                    try:
                        line = peer_lines.get(timeout=15)
                    except queue.Empty as timeout:
                        peer.kill()
                        _, detail = peer.communicate(timeout=3)
                        raise AssertionError(("nested H2 stalled", observed, detail)) from timeout
                    assert line is not None, (observed, peer.stderr.read())
                    observed.append(line)
                progress = next(line.split() for line in observed
                                if line.startswith("SIBLING_COMPLETE "))
                assert len(progress) == 3 and progress[1] == "1"
                assert 0 < int(progress[2]) < 2 * 1024 * 1024, progress
                assert "VERIFIED outer mTLS http/1.1 localhost" in observed, observed
                with auth.connected(runtime) as control:
                    revoked = auth.exchange(control, 180, "RevokeClient", project, h2_id)
                    assert revoked[3] == "OK", revoked
                peer.stdin.write("REVOKE\n")
                peer.stdin.flush()
                peer.stdin.close()
                assert peer.wait(timeout=8) == 0, peer.stderr.read()
                peer_reader.join(timeout=3)
                while not peer_lines.empty():
                    line = peer_lines.get_nowait()
                    if line is not None:
                        observed.append(line)
                assert any(line.startswith("REVOKED_FLOW ") for line in observed), observed
                assert "VERIFIED TLS h2 localhost" in observed, observed
            finally:
                if peer.poll() is None:
                    peer.kill()
                    peer.wait(timeout=3)
            assert wait_rows(remote, 4)[0] == 4
            assert origin.accepts == 1 and tunnel.accepts == 1 and websocket.accepts == 1
            expiring_cert, expiring_key, expiry = short_lived_client(root)
            with auth.connected(runtime) as control:
                expiring_id, _ = auth.enroll(control, project, 200, "f" * 32, expiring_cert)
                assert expiring_id not in {identity, tunnel_id, ws_id, h2_id}
            with connect(port, server_cert, expiring_cert, expiring_key) as active:
                head, body = request(active, origin.server_port, path="/before-expiry")
                assert head.startswith(b"HTTP/1.1 200") and body == b"owned:/before-expiry"
                assert wait_rows(remote, 5)[0] == 5
                deadline = time.monotonic() + 16
                while time.time() <= expiry + 1 and time.monotonic() < deadline:
                    time.sleep(0.05)
                assert time.time() > expiry, "owned certificate did not reach its expiry"
                assert_closed(active)
            before = origin.accepts
            denied_exchange(port, server_cert, origin.server_port,
                            expiring_cert, expiring_key)
            assert origin.accepts == before and wait_rows(remote, 5)[0] == 5
            with auth.connected(runtime) as control:
                trust_id, _ = auth.enroll(control, project, 220, "1" * 32, trust_cert)
                assert trust_id not in {identity, tunnel_id, ws_id, h2_id, expiring_id}
            with connect(port, server_cert, trust_cert, root / "client5.key") as active:
                head, body = request(active, origin.server_port, path="/before-trust-removal")
                assert head.startswith(b"HTTP/1.1 200") and body == b"owned:/before-trust-removal"
                assert wait_rows(remote, 6)[0] == 6
                inbound = state / "trust" / "client-auth" / "inbound-ca.pem"
                held_ca = state / "trust" / "client-auth" / "inbound-ca.held"
                inbound.rename(held_ca)
                try:
                    assert_closed(active)
                    before = origin.accepts
                    denied_exchange(port, server_cert, origin.server_port,
                                    trust_cert, root / "client5.key")
                    assert origin.accepts == before and wait_rows(remote, 6)[0] == 6
                finally:
                    held_ca.rename(inbound)
            server_path = state / "trust" / "listener-server" / "cert.pem"
            server_path.write_bytes(other_server_cert.read_bytes())
            assert command(remote, "RESTART") == "RESTART_DENIED"
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=1):
                    raise AssertionError("invalid server rotation left a data listener")
            except ConnectionRefusedError:
                pass
            server_path.write_bytes(server_cert.read_bytes())
            restarted = command(remote, "RESTART").split()
            assert len(restarted) == 2 and restarted[0] == "RESTARTED", restarted
            port = int(restarted[1])
            with connect(port, server_cert, trust_cert, root / "client5.key") as active:
                head, body = request(active, origin.server_port, path="/after-restart")
                assert head.startswith(b"HTTP/1.1 200") and body == b"owned:/after-restart"
            assert wait_rows(remote, 7)[0] == 7
            inbound.write_bytes(other_ca.read_bytes())
            rotated = command(remote, "RESTART").split()
            assert len(rotated) == 2 and rotated[0] == "RESTARTED", rotated
            port = int(rotated[1])
            before = origin.accepts
            denied_exchange(port, server_cert, origin.server_port,
                            trust_cert, root / "client5.key")
            assert origin.accepts == before and wait_rows(remote, 7)[0] == 7
            with auth.connected(runtime) as control:
                rotated_id, _ = auth.enroll(control, project, 240,
                                            "2" * 32, untrusted_cert)
                assert rotated_id not in {identity, tunnel_id, ws_id, h2_id,
                                          expiring_id, trust_id}
            with connect(port, server_cert, untrusted_cert,
                         other_root / "client1.key") as active:
                head, body = request(active, origin.server_port, path="/after-ca-rotation")
                assert head.startswith(b"HTTP/1.1 200") and body == b"owned:/after-ca-rotation"
            assert wait_rows(remote, 8)[0] == 8 and origin.accepts == before + 1
            first_upload = b"fictional-owned-upload-prefix".ljust(4096, b"u")
            with connect(port, server_cert, untrusted_cert,
                         other_root / "client1.key") as active:
                active.sendall(
                    (f"POST http://127.0.0.1:{origin.server_port}/slow-upload HTTP/1.1\r\n"
                     f"Host: 127.0.0.1:{origin.server_port}\r\n"
                     f"Proxy-Authorization: Bearer {TOKEN}\r\n"
                     "Content-Length: 1048576\r\nConnection: keep-alive\r\n\r\n").encode("ascii")
                    + first_upload)
                assert origin.upload_started.wait(3), "owned origin did not receive upload prefix"
                assert bytes(origin.upload_bytes) == first_upload
                assert wait_rows(remote, 9)[0] == 9
                inflight = command(remote, "ROWS").split()
                assert len(inflight) == 11 and inflight[1] == "9", inflight
                assert inflight[-1].split(",")[1:6] == [
                    "POST", f"127.0.0.1:{origin.server_port}", "0", "0", "0"], inflight
                with auth.connected(runtime) as control:
                    revoked = auth.exchange(control, 270, "RevokeClient", project, rotated_id)
                    assert revoked[3] == "OK", revoked
                assert_closed(active)
                try:
                    active.sendall(b"late-bytes-after-revoke")
                except (ssl.SSLError, OSError):
                    pass
                assert origin.upload_closed.wait(3), "origin upload leg remained open"
                assert origin.upload_close_reason in {"eof", "reset"}, \
                    ("origin upload closed without a transport terminal", origin.upload_close_reason)
            deadline = time.monotonic() + 3
            while time.monotonic() < deadline:
                upload_row = command(remote, "ROWS").split()
                if len(upload_row) == 11 and upload_row[1] == "9" and \
                        upload_row[-1].split(",")[5] != "0":
                    break
                time.sleep(0.02)
            assert len(upload_row) == 11 and upload_row[1] == "9", upload_row
            fields = upload_row[-1].split(",")
            assert fields[1:5] == ["POST", f"127.0.0.1:{origin.server_port}", "0", "0"]
            assert fields[5:] == ["4", "HTTP/1.1", "1"], upload_row
            assert bytes(origin.upload_bytes) == first_upload
            assert origin.accepts == before + 2 and len(origin.requests) >= 4
            stable_accepts = origin.accepts
            inspection_state_path = inspection_store / "ca-state.bin"
            inspection_state = inspection_state_path.read_bytes()
            inspection_state_path.write_bytes(inspection_state + b"UNRECOGNIZED-TAIL\n")
            assert command(remote, "RESTART") == "RESTART_DENIED", \
                "malformed inspection CA tail was accepted"
            inspection_state_path.write_bytes(inspection_state)
            restarted = command(remote, "RESTART").split()
            assert len(restarted) == 2 and restarted[0] == "RESTARTED", restarted
            private_marker = b"-----BEGIN PRIVATE KEY-----"
            assert inspection_state.startswith(b"-----BEGIN CERTIFICATE-----")
            assert private_marker in inspection_state
            inspection_key = root / "inspection-key-copy.pem"
            inspection_key.write_bytes(inspection_state[inspection_state.index(private_marker):])
            inspection_key.chmod(0o600)
            reissued = reissued_ca_with_key(root, inspection_key, "reissued-inspection-ca")
            assert reissued.read_bytes() != public_inspection_ca.read_bytes()
            inbound.write_bytes(reissued.read_bytes())
            assert command(remote, "RESTART") == "RESTART_DENIED", \
                "reissued inspection signing key became inbound client trust"
            inbound.write_bytes(other_ca.read_bytes())
            restarted = command(remote, "RESTART").split()
            assert len(restarted) == 2 and restarted[0] == "RESTARTED", restarted
            port = int(restarted[1])
            server_key_path = state / "trust" / "listener-server" / "key.pem"
            shared_inbound_leaf = server_leaf_with_key(root, other_root / "ca.key")
            ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER).load_cert_chain(
                str(shared_inbound_leaf), str(other_root / "ca.key"))
            server_path.write_bytes(shared_inbound_leaf.read_bytes())
            server_key_path.write_bytes((other_root / "ca.key").read_bytes())
            assert command(remote, "RESTART") == "RESTART_DENIED", \
                "inbound client signing key became the server key"
            server_path.write_bytes(server_cert.read_bytes())
            server_key_path.write_bytes(server_key.read_bytes())
            restarted = command(remote, "RESTART").split()
            assert len(restarted) == 2 and restarted[0] == "RESTARTED", restarted
            port = int(restarted[1])
            shared_inspection_leaf = server_leaf_with_key(root, inspection_key)
            ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER).load_cert_chain(
                str(shared_inspection_leaf), str(inspection_key))
            server_path.write_bytes(shared_inspection_leaf.read_bytes())
            server_key_path.write_bytes(inspection_key.read_bytes())
            assert command(remote, "RESTART") == "RESTART_DENIED", \
                "inspection signing key became the server key"
            server_path.write_bytes(server_cert.read_bytes())
            server_key_path.write_bytes(server_key.read_bytes())
            restarted = command(remote, "RESTART").split()
            assert len(restarted) == 2 and restarted[0] == "RESTARTED", restarted
            assert origin.accepts == stable_accepts and wait_rows(remote, 9)[0] == 9
            print("SERVICE_REMOTE owned TLS, HTTP, CONNECT, WS, nested H2, expiry, rotation and live revoke passed")
        finally:
            if remote.poll() is None:
                assert command(remote, "STOP").startswith("STOPPED")
            out, err = remote.communicate(timeout=6)
            assert remote.returncode == 0 and not err, (out, err)
            origin.shutdown()
            origin.server_close()
            tunnel.shutdown()
            tunnel.server_close()
            websocket.close()
            h2_origin.kill()
            h2_origin.communicate(timeout=3)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2], sys.argv[3])
