"""Exercise real project control on the nonroot service host with fictional IDs."""

import grp
import os
import pathlib
import pwd
import re
import shutil
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import time


ZERO = "0" * 32


def request(number, operation, project=ZERO, generation=0, argument="-", version=2):
    return (f"MAPP/{version}\n{number:032x}\n{operation}\n{project}\n"
            f"{generation}\n{argument}\n").encode("ascii")


def exchange(client, packet):
    client.sendall(packet)
    result = client.recv(4096)
    assert result, "service closed without a result"
    return result


def project_result(raw):
    fields = raw.decode("ascii").splitlines()
    assert len(fields) == 8 and fields[:2] in (["MAPP/2", "RESULT"],
                                                ["MAPP/2", "EVENT"]), fields
    assert re.fullmatch(r"[0-9a-f]{32}", fields[7]), fields
    return {"kind": fields[1], "command": fields[2], "code": fields[3],
            "project": fields[4], "cursor": int(fields[5]), "value": fields[6],
            "epoch": fields[7]}


def connect(runtime):
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    sock.settimeout(3)
    sock.connect(str(runtime / "admin.sock"))
    return sock


def host(binary, runtime, state, group):
    process = subprocess.Popen([binary, str(runtime), str(group.gr_gid), group.gr_name,
                                str(state)], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               text=True, bufsize=1)
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline and not (runtime / "admin.sock").exists():
        assert process.poll() is None, process.stderr.read()
        time.sleep(0.02)
    assert (runtime / "admin.sock").exists()
    assert process.stdout.readline().strip() == "ADMIN_HOST_READY"
    return process


def stop(process):
    process.send_signal(signal.SIGTERM)
    out, err = process.communicate(timeout=5)
    assert process.returncode == 0 and "ADMIN_HOST_STOPPED" in out and not err, (out, err)


def main(binary):
    assert os.geteuid() != 0
    account = pwd.getpwuid(os.getuid())
    group = next(g for g in grp.getgrall() if g.gr_gid > 0 and account.pw_name in g.gr_mem)
    with tempfile.TemporaryDirectory(prefix="mapp-project-") as temp:
        root = pathlib.Path(temp)
        runtime = root / "run"
        state = root / "state"
        runtime.mkdir(mode=0o750)
        state.mkdir(mode=0o700)
        daemon = host(binary, runtime, state, group)
        try:
            with connect(runtime) as client:
                created_raw = exchange(client, request(1, "CreateProject"))
                created = project_result(created_raw)
                project = created["value"]
                assert created["code"] == "OK" and re.fullmatch(r"[0-9a-f]{32}", project)
                assert project != ZERO and created["project"] == ZERO
                assert exchange(client, request(1, "CreateProject")) == created_raw
                status = project_result(exchange(client, request(2, "ProjectStatus", project)))
                assert status["code"] == "OK" and status["value"] == "stopped", status
                history = project_result(exchange(client, request(3, "ReadHistory", project,
                                                           argument="0")))
                assert history["code"] == "OK" and history["value"] == "END", history
                raw = project_result(exchange(client, request(4, "ReadQueuedRaw", project, 1,
                                                       "1:1:original:0:65536")))
                assert raw["code"] == "E_NOT_PAUSED", raw
                other = "f" * 32 if project != "f" * 32 else "e" * 32
                denied = project_result(exchange(client, request(5, "ProjectStatus", other)))
                assert denied["code"] == "E_ACCESS_DENIED", denied
                v1 = exchange(client, request(6, "Start", project, 1, version=1))
                assert v1.decode("ascii").splitlines()[3] == "E_POLICY_UNAVAILABLE"
                v1_denied = exchange(client, request(7, "Start", other, 1, version=1))
                assert v1_denied.decode("ascii").splitlines()[3] == "E_ACCESS_DENIED"
                subscribed = request(8, "SubscribeProject", project,
                                     argument=f"{status['epoch']}:0")
                client.sendall(subscribed)
                timeout = project_result(client.recv(4096))
                assert timeout["code"] == "E_TIMEOUT", timeout
            files = list(state.glob("project-*.mapp"))
            assert len(files) == 1 and stat.S_IMODE(files[0].stat().st_mode) == 0o600
            assert stat.S_IMODE((state / "project-acl.v1").stat().st_mode) == 0o600
        finally:
            stop(daemon)
        duplicate = state / "project-duplicate.mapp"
        shutil.copyfile(files[0], duplicate)
        duplicate.chmod(0o600)
        assert stat.S_IMODE(duplicate.stat().st_mode) == 0o600
        rejected = subprocess.run([binary, str(runtime), str(group.gr_gid), group.gr_name,
                                   str(state)], text=True, capture_output=True, timeout=5)
        assert rejected.returncode == 1 and "E_ADMIN_STATE" in rejected.stderr, rejected
        duplicate.unlink()
        daemon = host(binary, runtime, state, group)
        try:
            with connect(runtime) as client:
                restored = project_result(exchange(client, request(9, "ProjectStatus", project)))
                assert restored["code"] == "OK" and restored["value"] == "stopped"
                assert restored["epoch"] != status["epoch"]
        finally:
            stop(daemon)


if __name__ == "__main__":
    main(sys.argv[1])
