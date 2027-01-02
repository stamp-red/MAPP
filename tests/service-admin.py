"""Exercise the bounded local MAP-206 contract without system accounts.

The installed systemd account/group and package upgrade are verified in a
separate clean Debian VM. This test drives the same C++ admin server through a
nonroot harness with an injected local group ID.
"""

import grp
import os
import pathlib
import pwd
import re
import selectors
import signal
import socket
import stat
import subprocess
import sys
import tempfile


ZERO = "0" * 32
PROJECT = "1" * 32


def command_id(number):
    return f"{number:032x}"


def packet(number, operation, project=ZERO, generation=0, argument="-"):
    return (f"MAPP/1\n{command_id(number)}\n{operation}\n{project}\n"
            f"{generation}\n{argument}\n").encode("ascii")


def cursor_arg(epoch, cursor):
    return f"{epoch}:{cursor}"


def response(raw):
    fields = raw.decode("ascii").splitlines()
    assert len(fields) == 11, fields
    assert fields[0] == "MAPP/1", fields
    assert fields[1] in ("RESULT", "EVENT"), fields
    result = {
        "kind": fields[1], "command_id": fields[2], "code": fields[3],
        "cursor": int(fields[4]), "oldest": int(fields[5]),
        "state": fields[6], "start_denials": int(fields[7]),
        "stop_denials": int(fields[8]), "clients": int(fields[9]),
        "epoch": fields[10],
    }
    assert result["state"] == "stopped", result
    assert re.fullmatch(r"[0-9a-f]{32}", result["epoch"]), result
    assert PROJECT.encode() not in raw, "project ID leaked into status projection"
    return result


def connect(directory):
    client = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    client.settimeout(3)
    client.connect(str(directory / "admin.sock"))
    return client


def exchange(client, data):
    client.sendall(data)
    raw = client.recv(4096)
    assert raw, "admin socket closed without a result"
    return raw, response(raw)


def start_host(binary, directory, group):
    process = subprocess.Popen([binary, str(directory), str(group.gr_gid), group.gr_name],
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               text=True, bufsize=1)
    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)
    try:
        assert selector.select(5), f"admin host did not start: {process.poll()}"
        line = process.stdout.readline().strip()
        assert line == "ADMIN_HOST_READY", (line, process.stderr.read() if process.poll() else "")
        assert process.poll() is None
        path = directory / "admin.sock"
        info = path.lstat()
        assert stat.S_ISSOCK(info.st_mode)
        assert stat.S_IMODE(info.st_mode) == 0o660, oct(info.st_mode)
        assert info.st_uid == os.geteuid() and info.st_gid == os.getegid()
        return process
    except BaseException:
        process.kill()
        process.communicate(timeout=5)
        raise
    finally:
        selector.close()


def stop_host(process):
    process.send_signal(signal.SIGTERM)
    stdout, stderr = process.communicate(timeout=5)
    assert process.returncode == 0, (stdout, stderr)
    assert "ADMIN_HOST_STOPPED" in stdout, stdout
    assert not stderr, stderr


def admin_group_for_allow():
    account = pwd.getpwuid(os.getuid())
    return next(group for group in grp.getgrall()
                if group.gr_gid > 0 and account.pw_name in group.gr_mem)


def admin_group_for_denial():
    account = pwd.getpwuid(os.getuid())
    memberships = set(os.getgrouplist(account.pw_name, account.pw_gid))
    return next(group for group in grp.getgrall()
                if group.gr_gid > 0 and group.gr_gid not in memberships)


def main(binary):
    assert os.geteuid() != 0, "native admin fixture must run unprivileged"
    with tempfile.TemporaryDirectory(prefix="mapp-admin-") as temporary:
        root = pathlib.Path(temporary)
        allowed = root / "allowed"
        denied = root / "denied"
        allowed.mkdir(mode=0o750)
        denied.mkdir(mode=0o750)

        host = start_host(binary, allowed, admin_group_for_allow())
        try:
            with connect(allowed) as client:
                status_raw, status = exchange(client, packet(1, "Status"))
                assert status["code"] == "OK", status
                assert status["start_denials"] == status["stop_denials"] == 0
                assert status["cursor"] >= 0
                epoch = status["epoch"]

                start_packet = packet(2, "Start", PROJECT, 1)
                first_raw, first = exchange(client, start_packet)
                assert first["code"] == "E_POLICY_UNAVAILABLE", first
                assert first["start_denials"] == 1
                repeated_raw, repeated = exchange(client, start_packet)
                assert repeated_raw == first_raw, "duplicate command changed its receipt"
                assert repeated["start_denials"] == 1
                _, conflict = exchange(client, packet(2, "Stop", PROJECT, 1))
                assert conflict["code"] == "E_COMMAND_CONFLICT", conflict
                assert conflict["start_denials"] == 1 and conflict["stop_denials"] == 0

                # Invalid project-scoped reads close their own connection;
                # the valid control session must remain usable.
                with connect(allowed) as invalid:
                    _, scoped_status = exchange(invalid, packet(3, "Status", PROJECT, 1))
                    assert scoped_status["code"] != "OK", scoped_status
                for number in range(4, 44):
                    _, denied_start = exchange(client, packet(number, "Start", PROJECT, 1))
                    assert denied_start["code"] == "E_POLICY_UNAVAILABLE"
                _, gap = exchange(client, packet(44, "SubscribeStatus",
                                                 argument=cursor_arg(epoch, 0)))
                assert gap["code"] == "E_CURSOR_GAP" and gap["oldest"] > 1, gap
                _, retained = exchange(client, packet(45, "SubscribeStatus",
                                                      argument=cursor_arg(epoch, gap["oldest"] - 1)))
                assert retained["kind"] == "EVENT", retained
                assert retained["cursor"] == gap["oldest"], (retained, gap)
                _, future = exchange(client, packet(46, "SubscribeStatus",
                                                    argument=cursor_arg(epoch, gap["cursor"] + 100)))
                assert future["code"] == "E_CURSOR_FUTURE", future

                with connect(allowed) as subscriber:
                    subscriber.sendall(packet(47, "SubscribeStatus",
                                              argument=cursor_arg(epoch, gap["cursor"])))
                    _, trigger = exchange(client, packet(48, "Start", PROJECT, 1))
                    assert trigger["code"] == "E_POLICY_UNAVAILABLE", trigger
                    delivered = response(subscriber.recv(4096))
                    assert delivered["kind"] == "EVENT", delivered
                    assert delivered["cursor"] == gap["cursor"] + 1, delivered
                    _, timeout = exchange(subscriber, packet(49, "SubscribeStatus",
                                                            argument=cursor_arg(epoch, delivered["cursor"])))
                    assert timeout["code"] == "E_TIMEOUT", timeout

                # Large/malformed packets are bounded and cannot kill the host.
                with connect(allowed) as malformed:
                    malformed.sendall(b"x" * 4097)
                    raw = malformed.recv(4096)
                    if raw:
                        assert response(raw)["code"] != "OK"
                assert host.poll() is None
            assert status_raw.startswith(b"MAPP/1\nRESULT\n")
        finally:
            stop_host(host)
        assert not (allowed / "admin.sock").exists()

        # A numeric cursor from an earlier daemon must never alias a new
        # in-memory event sequence after restart.
        restarted = start_host(binary, allowed, admin_group_for_allow())
        try:
            with connect(allowed) as client:
                _, restarted_status = exchange(client, packet(50, "Status"))
                assert restarted_status["epoch"] != epoch
                exchange(client, packet(51, "Start", PROJECT, 1))
                exchange(client, packet(52, "Start", PROJECT, 1))
                _, stale = exchange(client, packet(53, "SubscribeStatus",
                                                  argument=cursor_arg(epoch, 1)))
                assert stale["code"] == "E_CURSOR_GAP", stale
                assert stale["epoch"] == restarted_status["epoch"], stale
                assert stale["cursor"] == 2, stale
        finally:
            stop_host(restarted)

        # The socket owner can connect despite its group mode; SO_PEERCRED and
        # current membership must still reject before malformed input parses.
        denied_host = start_host(binary, denied, admin_group_for_denial())
        try:
            with connect(denied) as client:
                try:
                    client.sendall(b"not a protocol frame\x00")
                except BrokenPipeError:
                    # Peer rejection may finish before our first write. Still
                    # validate any queued result from the denying server.
                    pass
                try:
                    raw = client.recv(4096)
                except ConnectionResetError:
                    raw = b""
                if raw:
                    denied_result = response(raw)
                    assert denied_result["code"] == "E_ADMIN_DENIED", denied_result
            assert denied_host.poll() is None
        finally:
            stop_host(denied_host)


if __name__ == "__main__":
    main(sys.argv[1])
