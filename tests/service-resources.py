"""Saturate shared service partitions against an isolated synthetic origin."""

import http.client
import importlib.util
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

spec = importlib.util.spec_from_file_location("e2e", Path(__file__).with_name("proxy-e2e.py"))
e2e = importlib.util.module_from_spec(spec)
spec.loader.exec_module(e2e)
e2e.HOST_BINARY, peer_binary = sys.argv[1:]
fixture = e2e.fixture


def wait(host, **expected):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        values = host.command("COUNTS", "COUNTS").split()[1:]
        names = ("active refused streams stream_refused pending queue_refused expired "
                 "header_refused idle forced failed gaps incomplete body_refused").split()
        assert len(values) == len(names)
        counts = dict(zip(names, map(int, values)))
        if expected.items() <= counts.items():
            return counts
        time.sleep(0.01)
    raise AssertionError((expected, counts))


def connect(port):
    return socket.create_connection((fixture.HOST, port), timeout=5)


def closed(client):
    try:
        assert client.recv(1) == b""
    except ConnectionResetError:
        pass


def saturation(host, origin, ca):
    authority = f"127.0.0.1:{origin.port('http')}"
    other = int(host.command("OTHER", "OTHER").split()[3])

    def request(path, token=e2e.TEST_TOKEN):
        return (f"GET http://{authority}/{path} HTTP/1.1\r\nHost: {authority}\r\n"
                f"Proxy-Authorization: Bearer {token}\r\nConnection: close\r\n\r\n").encode()

    def check_other():
        with connect(other) as client:
            client.sendall(request("ok", "b" * 64))
            with client.makefile("rb") as stream:
                status, _, body = e2e.read_raw_response(stream)
                assert (status, body) == (200, b"OK")

    with connect(host.port) as first, connect(host.port) as second:
        wait(host, active=2)
        with connect(host.port) as excess:
            closed(excess)
        wait(host, refused=1)
        check_other()
        first.sendall(request("paused")[:-2] + b"Content-Length: 17\r\n\r\n" + b"x" * 17)
        wait(host, pending=1)
        host.command("CHECK_BODY_LIMIT", "REFUSED")
        wait(host, pending=1, body_refused=1)
        second.sendall(request("paused"))
        closed(second)
        wait(host, queue_refused=1)
        closed(first)
        wait(host, active=0, pending=0, expired=1)
    assert e2e.raw_status(host.port, request("x" * 600)) == 400
    wait(host, header_refused=1)
    assert origin.accepted_connections("http") == 1
    with connect(host.port) as idle:
        closed(idle)
    wait(host, idle=1, active=0)

    # The fixture submits streams 1 and 3 together. Only the first gets
    # a request at the origin. Repeating proves the stream slot was returned.
    token = ca.parent / "synthetic-token"
    token.write_text(e2e.TEST_TOKEN)
    for attempt in (1, 2):
        result = subprocess.run(
            [peer_binary, "client", str(host.port), str(origin.port("https")),
             str(token), str(ca)], input="CLOSE\n", text=True, timeout=10,
            capture_output=True)
        assert result.returncode == 0, (result.stderr, result.stdout)
        assert "RESULT 1 200 2 " in result.stdout and "RESET 3 7" in result.stdout, result.stdout
        wait(host, streams=0, active=0, stream_refused=attempt)
        assert len(origin.transcript.snapshot()) == 1 + attempt

    # A tiny retention limit must not change a successful transfer.
    with connect(host.port) as client:
        client.sendall(request("large-binary"))
        response = http.client.HTTPResponse(client)
        response.begin()
        assert response.status == 200 and response.read() == fixture.large_binary_body()
    wait(host, active=0, failed=0, gaps=1, incomplete=1)
    rss = e2e.RealProductStreamingTests._linux_rss_kib
    baseline = rss(host.process.pid)
    with connect(host.port) as slow:
        slow.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
        slow.sendall(request("slow-stream"))
        response = http.client.HTTPResponse(slow)
        response.begin()
        assert int(response.getheader("Content-Length")) == fixture.SLOW_RESPONSE_SIZE
        time.sleep(0.25)
        assert not origin.slow_response_finished.is_set()
        check_other()
        if baseline is not None:
            growth = rss(host.process.pid) - baseline
            assert growth <= 16 * 1024, growth
            print(f"Warmed RSS growth {growth} KiB")
        with connect(host.port) as queued:
            queued.sendall(request("paused"))
            wait(host, active=2, pending=1)
            before = time.monotonic()
            assert host.command("STOP", "STOPPED") == "STOPPED forced 0 0"
            elapsed = time.monotonic() - before
            print(f"Stop elapsed {elapsed:.3f} s")
            assert elapsed < 1
            closed(queued)
        response.close()
    wait(host, pending=0, active=0, streams=0, forced=1, failed=1, gaps=1)
    assert origin.slow_response_cancelled.wait(5)
    check_other()
    with socket.socket() as replacement:
        replacement.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        replacement.bind((fixture.HOST, host.port))


with tempfile.TemporaryDirectory(prefix="mapp-limits-") as directory, \
        fixture.OriginFixture("limits", "inspection_origin_valid") as origin:
    store, ca, trust = e2e.RealProductInspectionTests.paths(directory)
    with e2e.ProductHost(origin.port("http"), inspect_port=origin.port("https"),
                         origin_ca=trust, ca_store=store, public_ca=ca, reduced=True) as host:
        saturation(host, origin, ca)
