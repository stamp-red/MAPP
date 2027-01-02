"""Owned client -> MAPP replay editor command -> owned origin acceptance."""

from __future__ import annotations

import base64
import importlib.util
import os
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "fixtures" / "proxy-v1"))
import fixture  # noqa: E402

spec = importlib.util.spec_from_file_location("product_e2e", ROOT / "tests" / "proxy-product-e2e.py")
assert spec and spec.loader
product = importlib.util.module_from_spec(spec)
spec.loader.exec_module(product)
product.MAPP = sys.argv[1]


def encoded(data: bytes) -> str:
    return base64.b64encode(data).decode("ascii") if data else "~"


def send(proxy, source: int, command_id: str, method: str, target: str,
         headers: str = "", body: bytes = b"", protocol: str = "h1",
         event: str = "replay") -> dict:
    line = " ".join(("REPLAY", "SEND", str(source), command_id, protocol,
                     encoded(method.encode()), encoded(target.encode()),
                     encoded(headers.encode()), encoded(body)))
    return proxy.command(line, event)


def terminal(proxy, command_id: str) -> dict:
    deadline = time.monotonic() + fixture.SOCKET_TIMEOUT * 3
    while time.monotonic() < deadline:
        result = proxy.command("REPLAY STATUS " + command_id, "replay")
        if result["state"] != "sending":
            return result
        time.sleep(0.03)
    raise AssertionError("replay did not reach a terminal paired outcome")


def complete_rows(proxy, count: int) -> list[dict]:
    deadline = time.monotonic() + fixture.SOCKET_TIMEOUT * 3
    while time.monotonic() < deadline:
        rows = proxy.command("HISTORY", "history")["rows"]
        if len(rows) == count and all(row["outcome"] == "complete" for row in rows):
            return rows
        time.sleep(0.02)
    raise AssertionError("paired history did not reach complete state")


def main() -> None:
    with product.product_directory() as root, \
            fixture.OriginFixture("owned-replay", "inspection_origin_valid") as origin:
        token = root / "client-token.txt"
        token.write_text(product.TOKEN, encoding="ascii")
        product.secure_token_file(token)
        project = root / "owned.db"
        origin_ca = fixture.inspection_origin_roles()["inspection_origin_valid"]["trust_certificate"]
        with product.ProductProxy(project, token, origin,
                root / "inspection-ca", root / "inspection-public.crt",
                origin_ca) as proxy:
            status, _, body = product.authorized_http_request(
                origin, proxy.port, "/cookie?fictional-original=1",
                (("Cookie", "original=fictional"), ("X-Repeat", "selected")))
            assert status == 200 and body == b"COOKIE"
            original = complete_rows(proxy, 1)
            assert len(original) == 1 and original[0]["outcome"] == "complete", original
            source = original[0]
            assert source["original_request"]["target"].endswith("?[redacted]")
            assert ("Cookie", "[redacted]") in [
                (h["name"], h["value"]) for h in source["original_request"]["headers"]]
            assert source["original_request"]["body"]["retained_bytes"] == 0
            before = origin.accepted_connections("http")
            authority = f"{fixture.HOST}:{origin.port('http')}"
            invalid = send(proxy, source["id"], "a" * 32, "GET",
                           f"http://{authority}/cookie?[redacted]", event="error")
            assert invalid == {"event": "error", "reason": "replay-invalid-draft"}, invalid
            assert origin.accepted_connections("http") == before
            denied = send(proxy, source["id"], "b" * 32, "GET",
                          "http://127.0.0.1:1/cookie", event="error")
            assert denied == {"event": "error", "reason": "replay-invalid-draft"}, denied
            assert origin.accepted_connections("http") == before
            forged = send(proxy, source["id"], "2" * 32, "GET",
                          f"http://{authority}/cookie?chosen=fictional",
                          "Forwarded: for=198.51.100.1", event="error")
            assert forged == {"event": "error", "reason": "replay-invalid-draft"}, forged
            assert origin.accepted_connections("http") == before
            for index, header in enumerate((
                "Client-IP: 203.0.113.7",
                "x-client-ip: 203.0.113.7",
                "X-Client-IP-Original: 203.0.113.7",
                "Proxy-Authenticate: Basic fictional",
                "Keep-Alive: timeout=5",
            )):
                rejected = send(proxy, source["id"], f"{index + 4:032x}", "GET",
                                f"http://{authority}/cookie?chosen=fictional",
                                header, event="error")
                assert rejected == {"event": "error", "reason": "replay-invalid-draft"}, (
                    header, rejected)
                assert origin.accepted_connections("http") == before, header
                assert len(origin.transcript.snapshot()) == 1, header
                assert len(proxy.command("HISTORY", "history")["rows"]) == 1, header
            injected = send(proxy, source["id"], "3" * 32, "GET",
                            f"http://{authority}/ok\r\nX-Owned: injected", event="error")
            assert injected == {"event": "error", "reason": "replay-invalid-draft"}, injected
            assert origin.accepted_connections("http") == before

            command_id = "c" * 32
            final_target = f"http://{authority}/cookie?selected=fictional"
            started = send(proxy, source["id"], command_id, "GET", final_target,
                           "Cookie: chosen=fictional\nX-Repeat: final")
            assert started["state"] == "sending", started
            receipt = terminal(proxy, command_id)
            assert receipt["state"] == "complete" and receipt["source_id"] == source["id"], receipt
            assert receipt["exchange_id"] > source["id"] and receipt["replay_status"] == 200
            assert origin.accepted_connections("http") == before + 1
            transcript = origin.transcript.snapshot()
            assert len(transcript) == 2, transcript
            replayed = transcript[-1]
            assert b"/cookie?selected=fictional HTTP/1.1" in replayed.request_line, replayed
            assert ("Cookie", "chosen=fictional") in replayed.headers, replayed
            assert ("X-Repeat", "final") in replayed.headers, replayed
            assert all(name.lower() != "proxy-authorization" for name, _ in replayed.headers)
            rows = complete_rows(proxy, 2)
            assert len(rows) == 2 and rows[0] == source, rows
            assert rows[1]["source"] == "replay" and rows[1]["replay_of"] == source["id"]
            assert rows[1]["outcome"] == "complete" and rows[1]["delivered_response"]["status"] == 200
            known = send(proxy, source["id"], command_id, "GET", final_target,
                         "Cookie: chosen=fictional\nX-Repeat: final", event="error")
            assert known == {"event": "error", "reason": "replay-command-already-used"}, known
            assert origin.accepted_connections("http") == before + 1
            changed_retry = send(proxy, source["id"], command_id, "GET",
                                 f"http://{authority}/ok?changed-draft=fictional", event="error")
            assert changed_retry == {"event": "error", "reason": "replay-command-already-used"}, changed_retry
            assert origin.accepted_connections("http") == before + 1
            verified = product.inspected_request(
                proxy.port, origin.port("https"), root / "inspection-public.crt",
                "POST", "/upload?private=fictional", b"source-body")
            assert verified == (201, b"UPLOADED"), verified
            https_source = complete_rows(proxy, 3)[-1]
            assert https_source["scheme"] == "https" and https_source["id"] > receipt["exchange_id"]
            https_before = origin.accepted_connections("https")
            https_command = "d" * 32
            https_started = send(proxy, https_source["id"], https_command, "POST",
                                 "/upload?chosen=fictional", "Cookie: replay=fictional",
                                 b"owned-replay-body")
            assert https_started["state"] == "sending", https_started
            https_receipt = terminal(proxy, https_command)
            assert https_receipt["state"] == "complete" and https_receipt["replay_status"] == 201, https_receipt
            assert origin.accepted_connections("https") == https_before + 1
            https_row = complete_rows(proxy, 4)[-1]
            assert https_row["replay_of"] == https_source["id"] and https_row["scheme"] == "https"
            assert https_row["original_request"]["body"]["observed_bytes"] == len(b"owned-replay-body")
            assert https_row["transmitted_request"]["body"]["observed_bytes"] == len(b"owned-replay-body")
            replayed_https = origin.transcript.snapshot()[-1]
            assert b"/upload?chosen=fictional HTTP/1.1" in replayed_https.request_line
            assert replayed_https.body == b"owned-replay-body", replayed_https
            assert ("Cookie", "replay=fictional") in replayed_https.headers, replayed_https
            assert all(name.lower() != "proxy-authorization" for name, _ in replayed_https.headers)
            h2_before = origin.accepted_connections("https")
            h2_command = "e" * 32
            h2_started = send(proxy, https_source["id"], h2_command, "GET", "/ok?chosen=h2",
                              "X-Repeat: h2-selected", protocol="h2")
            assert h2_started["state"] == "sending", h2_started
            h2_receipt = terminal(proxy, h2_command)
            assert h2_receipt["state"] == "complete" and h2_receipt["replay_status"] == 200, h2_receipt
            assert origin.accepted_connections("https") == h2_before + 2, (
                h2_before, origin.accepted_connections("https"), h2_receipt)
            assert len(origin.transcript.snapshot()) == 5
            h2_row = complete_rows(proxy, 5)[-1]
            assert h2_row["replay_of"] == https_source["id"] and h2_row["protocol"] == "HTTP/2", h2_row
            h2_origin = origin.transcript.snapshot()[-1]
            assert b"/ok?chosen=h2 HTTP/1.1" in h2_origin.request_line, h2_origin
            assert any(name.lower() == "x-repeat" and value == "h2-selected"
                       for name, value in h2_origin.headers), h2_origin
            assert all(name.lower() != "proxy-authorization" for name, _ in h2_origin.headers)
            head_before = origin.accepted_connections("http")
            head_command = "f" * 32
            head_started = send(proxy, source["id"], head_command, "HEAD",
                                f"http://{authority}/ok?chosen=head")
            assert head_started["state"] == "sending", head_started
            head_receipt = terminal(proxy, head_command)
            assert head_receipt["state"] == "complete" and head_receipt["replay_status"] == 200, head_receipt
            assert origin.accepted_connections("http") == head_before + 1
            assert origin.transcript.snapshot()[-1].request_line.startswith(b"HEAD /ok?chosen=head ")
            assert complete_rows(proxy, 6)[-1]["replay_of"] == source["id"]
            cancel_command = "1" * 32
            cancel_before = origin.accepted_connections("http")
            cancel_start = send(proxy, source["id"], cancel_command, "GET",
                                f"http://{authority}/large-binary?gate=first-chunk")
            assert cancel_start["state"] == "sending", cancel_start
            assert origin.first_download_chunk_sent.wait(fixture.SOCKET_TIMEOUT), \
                "owned origin did not begin the in-flight replay response"
            cancel_ack = proxy.command("REPLAY CANCEL " + cancel_command, "replay")
            assert cancel_ack["state"] in ("sending", "incomplete", "cancelled", "known"), cancel_ack
            cancelled = terminal(proxy, cancel_command)
            assert cancelled["state"] in ("incomplete", "cancelled", "known"), cancelled
            deadline = time.monotonic() + fixture.SOCKET_TIMEOUT * 3
            while time.monotonic() < deadline:
                cancel_rows = proxy.command("HISTORY", "history")["rows"]
                if len(cancel_rows) == 7 and cancel_rows[-1]["outcome"] != "in-flight":
                    break
                time.sleep(0.02)
            else:
                raise AssertionError("cancelled replay row did not become terminal")
            assert cancel_rows[-1]["replay_of"] == source["id"] and \
                   cancel_rows[-1]["outcome"] == "incomplete", cancel_rows[-1]
            assert origin.accepted_connections("http") == cancel_before + 1
            assert len(origin.transcript.snapshot()) == 7
            origin.release_download.set()
            proxy.command("STOP", "stopped")
            frozen = proxy.command("FREEZE", "frozen")
            assert frozen["revision"] > 0
        restart_before_http = origin.accepted_connections("http")
        restart_before_https = origin.accepted_connections("https")
        with product.ProductProxy(project, token, origin,
                root / "inspection-ca", root / "inspection-public.crt",
                origin_ca) as restarted:
            prior_receipt = restarted.command("REPLAY STATUS " + command_id, "replay")
            assert prior_receipt["state"] == "known" and \
                   prior_receipt["exchange_id"] == receipt["exchange_id"] and \
                   prior_receipt["original_status"] == 200 and \
                   prior_receipt["replay_status"] == 200, prior_receipt
            unknown_receipt = restarted.command("REPLAY STATUS " + "9" * 32, "error")
            assert unknown_receipt == {"event": "error", "reason": "replay-not-found"}
            prior = send(restarted, source["id"], command_id, "GET",
                         f"http://{authority}/ok?changed-after-restart=fictional", event="error")
            assert prior == {"event": "error", "reason": "replay-command-already-used"}, prior
            exact_after_restart = send(restarted, source["id"], command_id, "GET",
                                       final_target, "Cookie: chosen=fictional\nX-Repeat: final",
                                       event="error")
            assert exact_after_restart == prior
            assert origin.accepted_connections("http") == restart_before_http
            assert origin.accepted_connections("https") == restart_before_https
            assert restarted.command("HISTORY", "history")["rows"][1]["replay_of"] == source["id"]
            restarted.command("STOP", "stopped")
        reopened = product.subprocess.run(
            [product.MAPP, "proxy", "reopen", "--project", str(project),
             "--revision", str(frozen["revision"])], text=True, capture_output=True, check=True)
        saved = product.json.loads(reopened.stdout)
        assert len(saved["rows"]) == 7 and saved["rows"][0] == source
        assert saved["rows"][1]["replay_of"] == source["id"]
        assert saved["rows"][3]["replay_of"] == https_source["id"]
        assert saved["rows"][4]["replay_of"] == https_source["id"]
        assert saved["rows"][5]["replay_of"] == source["id"]
        assert saved["rows"][6]["replay_of"] == source["id"] and \
               saved["rows"][6]["outcome"] == "incomplete"
        assert product.TOKEN not in reopened.stdout and "chosen=fictional" not in reopened.stdout
    print("MAP193 owned H1/H2 replay, one-use linked history, privacy and freeze PASS")


if __name__ == "__main__":
    main()
