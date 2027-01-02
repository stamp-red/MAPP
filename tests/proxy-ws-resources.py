"""Owned WebSocket product checks against a reduced shared service budget."""

import importlib.util
import socket
import sys
import tempfile
import time
from pathlib import Path


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


root = Path(__file__).parent
e2e = load("resource_e2e", root / "proxy-e2e.py")
ws = load("resource_ws", root / "proxy-product-ws.py")
e2e.HOST_BINARY = sys.argv[1]
fixture = e2e.fixture


def counts(host, **minimum):
    names = ("active refused streams stream_refused pending queue_refused expired "
             "header_refused idle forced failed gaps incomplete body_refused denied invalid").split()
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        fields = host.command("COUNTS", "COUNTS").split()[1:]
        assert len(fields) == len(names), fields
        value = dict(zip(names, map(int, fields)))
        if all(value[key] >= floor for key, floor in minimum.items()):
            return value
        time.sleep(0.02)
    raise AssertionError((minimum, value))


def rows(host, expected):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        fields = host.command("WS_ROWS", "WS_ROWS").split()
        if int(fields[1]) >= expected:
            assert int(fields[1]) == len(fields) - 2
            return [tuple(map(int, field.split(","))) for field in fields[2:]]
        time.sleep(0.02)
    raise AssertionError((expected, fields))


def connect(host, echo):
    client = socket.create_connection((fixture.HOST, host.port), timeout=5)
    client.settimeout(5)
    status = ws.upgrade(client, f"ws://127.0.0.1:{echo.port_number}/echo",
                        f"127.0.0.1:{echo.port_number}", token=True)
    assert status.startswith(b"HTTP/1.1 101 "), status
    return client


def graceful_close(client):
    client.sendall(ws.frame(8, b"\x03\xe8", masked=True))
    for _ in range(3):
        if ws.receive_frame(client)[0] == 8:
            break
    else:
        raise AssertionError("owned WS close not acknowledged")


def run_budget(host, echo):
    # The unselected 20-byte binary message crosses the 16-byte retention cap.
    # Forwarding must still carry every byte; both journal sides keep 16 only.
    assert host.command("WS_INTERCEPT_OFF", "OFF") == "OFF"
    payload = b"fictional-bytes-1234"
    assert len(payload) == 20
    with connect(host, echo) as client:
        client.sendall(ws.frame(2, payload, masked=True))
        assert ws.receive_message(client) == (2, payload)
        assert echo.messages.get(timeout=5) == (2, payload)
        graceful_close(client)
    recorded = rows(host, 2)
    assert len(recorded) == 2 and all(row == (20, 16, 3, 20, 16, 3, 1)
                                      for row in recorded), recorded
    assert counts(host, body_refused=0, queue_refused=0)["failed"] == 0

    # A selected message larger than the configured editable body budget is
    # dropped before an application frame reaches the approved origin.
    assert host.command("WS_INTERCEPT_ON", "ON") == "ON"
    with connect(host, echo) as client:
        client.sendall(ws.frame(2, payload, masked=True))
        try:
            assert client.recv(1) == b""
        except ConnectionResetError:
            pass
    state = counts(host, body_refused=1, pending=0)
    assert state["queue_refused"] == 0 and echo.messages.empty(), state
    recorded = rows(host, 3)
    assert recorded[2] == (20, 16, 3, 0, 0, 0, 2), recorded[2]

    # Editing beyond 16 bytes fails, while forwarding the original selected
    # 8-byte message still succeeds and leaves paired bounded evidence.
    with connect(host, echo) as client:
        client.sendall(ws.frame(2, b"approved", masked=True))
        counts(host, pending=1)
        assert host.command("WS_EDIT_OVER_LIMIT", "EDIT_REFUSED") == "EDIT_REFUSED"
        assert counts(host, body_refused=2)["queue_refused"] == 0
        assert host.command("WS_FORWARD", "FORWARDED") == "FORWARDED"
        assert ws.receive_message(client) == (2, b"approved")
        assert echo.messages.get(timeout=5) == (2, b"approved")
        graceful_close(client)
    recorded = rows(host, 5)
    assert recorded[3:] == [(8, 8, 1, 8, 8, 1, 1)] * 2, recorded[3:]

    # The one-entry queue refuses a second selected message without release
    # of the first. The timeout then cancels that first item exactly once.
    with connect(host, echo) as first, connect(host, echo) as second:
        first.sendall(ws.frame(2, b"queueone", masked=True))
        counts(host, pending=1)
        second.sendall(ws.frame(2, b"queuetwo", masked=True))
        state = counts(host, queue_refused=1, pending=1)
        assert state["body_refused"] == 2 and echo.messages.empty(), state
        state = counts(host, expired=1)
        assert state["pending"] == 0 and echo.messages.empty(), state
    recorded = rows(host, 7)
    assert all(row[3:6] == (0, 0, 0) for row in recorded[5:]) and \
           sorted(row[6] for row in recorded[5:]) == [2, 3], recorded[5:]

    # The protocol's 1 MiB ceiling is distinct from the 16-byte capture cap.
    # A rejected oversized frame is a body refusal and incomplete transfer.
    assert host.command("WS_INTERCEPT_OFF", "OFF") == "OFF"
    with connect(host, echo) as client:
        try:
            client.sendall(ws.frame(2, b"z" * (1024 * 1024 + 1), masked=True))
        except (BrokenPipeError, ConnectionResetError):
            pass
        ws.expect_oversized_close(client)
    state = counts(host, body_refused=3, failed=1)
    assert state["queue_refused"] == 1 and state["invalid"] == 0 and \
           echo.messages.empty() and len(rows(host, 7)) == 7, state


with tempfile.TemporaryDirectory(prefix="mapp-ws-resource-") as directory, \
        fixture.OriginFixture("ws-resource-tls", "inspection_origin_valid") as tls, \
        ws.OwnedEcho(False) as echo:
    store, ca, trust = e2e.RealProductInspectionTests.paths(directory)
    with e2e.ProductHost(echo.port_number, inspect_port=tls.port("https"),
                         origin_ca=trust, ca_store=store, public_ca=ca,
                         ws_limits=True) as host:
        run_budget(host, echo)
    with ws.OwnedEcho(False, response_padding=600) as padded:
        with e2e.ProductHost(padded.port_number, inspect_port=tls.port("https"),
                             origin_ca=trust, ca_store=store, public_ca=ca,
                             ws_limits=True) as host:
            with socket.create_connection((fixture.HOST, host.port), timeout=5) as client:
                client.settimeout(5)
                status = ws.upgrade(client,
                                    f"ws://127.0.0.1:{padded.port_number}/echo",
                                    f"127.0.0.1:{padded.port_number}", token=True)
                assert status.startswith(b"HTTP/1.1 502 "), status
            state = counts(host, header_refused=1)
            assert state["failed"] == 1 and rows(host, 0) == [], state
            assert padded.messages.empty()

print("owned reduced-budget WS forwarding, retention, fail-closed queue, "
      "timeout, transfer and 101 header limits passed")
