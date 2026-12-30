"""Executable, offline MAP-176 origin/client fixture acceptance checks."""

from __future__ import annotations

import base64
import http.client
import json
import socket
import ssl
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from unittest import mock


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "fixtures" / "proxy-v1"))
import fixture  # noqa: E402 - load the fixture beside this repository test


class HeaderProbe:
    """Single-use local proxy preface probe; never forwards application data."""

    def __init__(self, response: bytes):
        self.response = response
        self.seen = b""
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind((fixture.HOST, 0))
        self.listener.listen(1)
        self.listener.settimeout(fixture.SOCKET_TIMEOUT)
        self.port = self.listener.getsockname()[1]
        self.thread = threading.Thread(target=self._serve, name="proxy-preface-probe")
        self.error = None

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, _kind, _value, _traceback):
        self.listener.close()
        self.thread.join(timeout=fixture.SOCKET_TIMEOUT)
        if self.listener.fileno() != -1:
            raise RuntimeError("proxy preface probe listener did not close")
        if self.thread.is_alive():
            raise RuntimeError("proxy preface probe did not stop")
        if self.error:
            raise self.error
        fixture.assert_ports_released((self.port,))

    def _serve(self):
        try:
            connection, _address = self.listener.accept()
            with connection:
                connection.settimeout(fixture.SOCKET_TIMEOUT)
                while b"\r\n\r\n" not in self.seen and len(self.seen) < 8192:
                    part = connection.recv(1024)
                    if not part:
                        break
                    self.seen += part
                connection.sendall(self.response)
        except Exception as error:
            self.error = error


class ProxyFixtureTests(unittest.TestCase):
    def test_port_normalization_when_one_port_prefixes_another(self):
        request = fixture.ReceivedRequest("project-A", "http", b"GET /ok HTTP/1.1\r\n",
            (("Host", "127.0.0.1:12345"), ("X-Other", "127.0.0.1:1234")), b"", b"", ())
        self.assertEqual(request.normalized((1234, 12345))["headers"],
                         [["Host", "127.0.0.1:<port>"], ["X-Other", "127.0.0.1:<port>"]])

    def test_distinct_test_only_tls_roles(self):
        metadata = fixture.tls_roles()
        self.assertTrue(metadata["test_only"])
        self.assertEqual(set(metadata["roles"]),
                         {"origin", "proxy_server", "mtls_client", "inspection_ca"})
        certificates = []
        for role in metadata["roles"].values():
            certificate = role["certificate"].read_text(encoding="ascii")
            private_key = role["private_key"].read_text(encoding="ascii")
            certificates.append(ssl.PEM_cert_to_DER_cert(certificate))
            self.assertIn("BEGIN PRIVATE KEY", private_key)
            self.assertTrue(role["certificate"].name.endswith("-test.crt"))
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            context.load_cert_chain(str(role["certificate"]), str(role["private_key"]))
        self.assertEqual(len(certificates), len(set(certificates)))
        origin_context = fixture.origin_client_context()
        self.assertTrue(origin_context.check_hostname)
        self.assertEqual(origin_context.verify_mode, ssl.CERT_REQUIRED)
        # A CA trust anchor also works with Apple's Python 3.9/LibreSSL.
        self.assertEqual(origin_context.cert_store_stats()["x509_ca"], 1)
        remote_context = fixture.remote_proxy_client_context()
        self.assertTrue(remote_context.check_hostname)
        self.assertEqual(remote_context.verify_mode, ssl.CERT_REQUIRED)

    def test_http_https_transcripts_streams_disconnect_and_isolation(self):
        with fixture.OriginFixture("project-A") as project_a, fixture.OriginFixture("project-B") as project_b:
            for transport in ("http", "https"):
                with self.subTest(transport=transport):
                    before = len(project_a.transcript.snapshot())
                    status, response_headers, body = fixture.request_once(
                        project_a, transport, "GET", "/ok", (("X-Case", "one"),))
                    self.assertEqual((status, body), (200, b"OK"))
                    self.assertIn(("Content-Length", "2"), response_headers)
                    self.assertIn(("Date", "Thu, 01 Jan 1970 00:00:00 GMT"), response_headers)
                    received = project_a.transcript.snapshot()[before]
                    self.assertEqual(received.request_line, b"GET /ok HTTP/1.1\r\n")
                    self.assertEqual(received.headers, (
                        ("Host", f"{fixture.HOST}:{project_a.port(transport)}"),
                        ("X-Case", "one")))
                    self.assertEqual((received.body, received.wire_body, received.trailers),
                                     (b"", b"", ()))
                    self.assertEqual(received.transport, transport)
                    self.assertFalse(any(name.lower() == "proxy-authorization" for name, _ in received.headers))

                    upload = b"synthetic\x00upload\xff"
                    status, _, body = fixture.request_once(project_a, transport, "POST", "/upload",
                        (("X-Tag", "first"), ("X-Tag", "second"), ("Cookie", "a=1; b=two")), upload)
                    self.assertEqual((status, body), (201, b"UPLOADED"))
                    received = project_a.transcript.snapshot()[-1]
                    self.assertEqual(received.body, upload)
                    self.assertEqual(received.wire_body, upload)
                    self.assertEqual([value for name, value in received.headers if name == "X-Tag"],
                                     ["first", "second"])
                    self.assertIn(("Cookie", "a=1; b=two"), received.headers)

                    wire = b"5\r\nWiki\x00\r\n5\r\npedia\r\n0\r\nX-End: yes\r\n\r\n"
                    status, _, body = fixture.request_once(project_a, transport, "POST", "/upload",
                        (("Transfer-Encoding", "chunked"), ("Trailer", "X-End")), wire)
                    self.assertEqual((status, body), (201, b"UPLOADED"))
                    received = project_a.transcript.snapshot()[-1]
                    self.assertEqual(received.body, b"Wiki\x00pedia")
                    self.assertEqual(received.wire_body, wire)
                    self.assertEqual(received.trailers, (("X-End", "yes"),))

                    status, response_headers, body = fixture.request_once(project_a, transport,
                        "GET", "/cookie", (("Cookie", "a=1; b=two"),))
                    self.assertEqual((status, body), (200, b"COOKIE"))
                    self.assertEqual([value for name, value in response_headers if name == "Set-Cookie"],
                                     ["a=1; HttpOnly", "b=two; HttpOnly"])
                    self.assertIn(("Cookie", "a=1; b=two"), project_a.transcript.snapshot()[-1].headers)

                    status, response_headers, body = fixture.request_once(project_a, transport,
                        "GET", "/repeat", (("X-Repeat", "one"), ("X-Repeat", "two")))
                    self.assertEqual((status, body), (200, b"REPEATED"))
                    self.assertEqual([value for name, value in response_headers if name == "X-Repeat"],
                                     ["first", "second"])
                    self.assertEqual([value for name, value in project_a.transcript.snapshot()[-1].headers
                                      if name == "X-Repeat"], ["one", "two"])

                    binary = b"\x00\xff\x10\x80PNG\r\n"
                    status, _, body = fixture.request_once(project_a, transport, "POST", "/binary", body=binary)
                    self.assertEqual((status, body), (200, b"\x00\xffOK"))
                    self.assertEqual(project_a.transcript.snapshot()[-1].body, binary)

                    project_a.first_event_sent.clear()
                    project_a.release_events.clear()
                    self._assert_incremental_events(project_a, transport)
                    self._assert_controlled_disconnect(project_a, transport)
                    status, _, body = fixture.request_once(project_a, transport, "HEAD", "/ok")
                    self.assertEqual((status, body), (200, b""))

            status, _, body = fixture.request_once(project_b, "https", "GET", "/ok",
                (("X-Case", "project-B"),))
            self.assertEqual((status, body), (200, b"OK"))
            self.assertEqual(len(project_a.transcript.snapshot()), 18)
            self.assertEqual(len(project_b.transcript.snapshot()), 1)
            self.assertTrue(all(item.project == "project-A" for item in project_a.transcript.snapshot()))
            self.assertTrue(all(item.project == "project-B" for item in project_b.transcript.snapshot()))
            self.assertNotEqual(set(project_a.ports()), set(project_b.ports()))

            before = len(project_a.transcript.snapshot())
            with socket.create_connection((fixture.HOST, project_a.port("https")),
                                          timeout=fixture.SOCKET_TIMEOUT) as connection:
                with self.assertRaises(ssl.SSLCertVerificationError):
                    fixture.origin_client_context().wrap_socket(connection,
                                                                 server_hostname="wrong.invalid")
            self.assertEqual(len(project_a.transcript.snapshot()), before)

            with tempfile.TemporaryDirectory() as directory:
                a_path = Path(directory) / "project-A.json"
                b_path = Path(directory) / "project-B.json"
                project_a.transcript.write_json(a_path, project_a.ports())
                project_b.transcript.write_json(b_path, project_b.ports())
                a_records = json.loads(a_path.read_text(encoding="utf-8"))
                b_records = json.loads(b_path.read_text(encoding="utf-8"))
                self.assertEqual(a_records[0], {
                    "project": "project-A", "transport": "http",
                    "request_line": "GET /ok HTTP/1.1\r\n",
                    "headers": [["Host", "127.0.0.1:<port>"], ["X-Case", "one"]],
                    "body_base64": "", "wire_body_base64": "", "trailers": []})
                self.assertEqual(base64.b64decode(a_records[1]["body_base64"]), b"synthetic\x00upload\xff")
                self.assertTrue(all(row["project"] == "project-A" for row in a_records))
                self.assertTrue(all(row["project"] == "project-B" for row in b_records))
                self.assertNotIn("project-B", a_path.read_text(encoding="utf-8"))

            a_ports, b_ports = project_a.ports(), project_b.ports()
        fixture.assert_ports_released(a_ports + b_ports)

    def _open_response(self, project, transport, path):
        port = project.port(transport)
        if transport == "https":
            connection = http.client.HTTPSConnection(fixture.HOST, port,
                timeout=fixture.SOCKET_TIMEOUT, context=fixture.origin_client_context())
        else:
            connection = http.client.HTTPConnection(fixture.HOST, port, timeout=fixture.SOCKET_TIMEOUT)
        connection.request("GET", path)
        return connection, connection.getresponse()

    def _assert_incremental_events(self, project, transport):
        connection, response = self._open_response(project, transport, "/events")
        try:
            self.assertEqual(response.status, 200)
            self.assertTrue(project.first_event_sent.wait(fixture.SOCKET_TIMEOUT))
            self.assertEqual(response.read(len(b"data: one\n\n")), b"data: one\n\n")
            self.assertFalse(project.release_events.is_set())
            project.release_events.set()
            self.assertEqual(response.read(), b"data: two\n\n")
        finally:
            project.release_events.set()
            connection.close()

    def _assert_controlled_disconnect(self, project, transport):
        connection, response = self._open_response(project, transport, "/disconnect")
        try:
            self.assertEqual(response.status, 200)
            with self.assertRaises(http.client.IncompleteRead) as caught:
                response.read()
            self.assertEqual(caught.exception.partial, b"part")
            self.assertEqual(caught.exception.expected, 8)
        finally:
            connection.close()

    def test_explicit_proxy_client_prefaces_without_product_forwarding(self):
        with fixture.OriginFixture("proxy-client") as origin:
            with HeaderProbe(b"HTTP/1.1 202 Accepted\r\nContent-Length: 4\r\nConnection: close\r\n\r\nSTUB") as probe:
                status, _, body = fixture.request_via_proxy_once(origin, "http", probe.port,
                    "GET", "/ok", (("X-Case", "one"),),
                    proxy_headers=(("Proxy-Authorization", "Bearer fixture-only"),))
                self.assertEqual((status, body), (202, b"STUB"))
                self.assertTrue(probe.seen.startswith(
                    f"GET http://{fixture.HOST}:{origin.port('http')}/ok HTTP/1.1\r\n".encode("ascii")))
                self.assertIn(b"Proxy-Authorization: Bearer fixture-only\r\n", probe.seen)
            with HeaderProbe(b"HTTP/1.1 502 Bad Gateway\r\nContent-Length: 0\r\n\r\n") as probe:
                with self.assertRaisesRegex(OSError, "Tunnel connection failed"):
                    fixture.request_via_proxy_once(origin, "https", probe.port, "GET", "/ok")
                self.assertTrue(probe.seen.startswith(
                    f"CONNECT {fixture.HOST}:{origin.port('https')} HTTP/1.".encode("ascii")))
            self.assertEqual(origin.transcript.snapshot(), ())
            ports = origin.ports()
        fixture.assert_ports_released(ports)

    def test_startup_failure_releases_partially_started_listeners(self):
        origin = fixture.OriginFixture("startup-failure")
        actual_start = threading.Thread.start

        def fail_https_start(thread):
            if thread.name.endswith("-https"):
                raise RuntimeError("synthetic thread start failure")
            return actual_start(thread)

        with mock.patch.object(threading.Thread, "start", fail_https_start):
            with self.assertRaisesRegex(RuntimeError, "synthetic thread start failure"):
                with origin:
                    pass
        self.assertEqual(origin._servers, {})
        self.assertEqual(len(origin.released_ports), 2)
        fixture.assert_ports_released(origin.released_ports)


if __name__ == "__main__":
    unittest.main()
