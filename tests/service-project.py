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


def main(binary, seed):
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
            files = list(state.glob("projects/*/project.mapp"))
            assert len(files) == 1 and stat.S_IMODE(files[0].stat().st_mode) == 0o600
            assert stat.S_IMODE(files[0].parent.stat().st_mode) == 0o700
            assert stat.S_IMODE((state / "projects").stat().st_mode) == 0o700
            assert stat.S_IMODE((state / "trust").stat().st_mode) == 0o700
            assert stat.S_IMODE((runtime / "projects").stat().st_mode) == 0o700
            assert stat.S_IMODE((state / "project-acl.v1").stat().st_mode) == 0o600
        finally:
            stop(daemon)
        seeded = subprocess.run([seed, str(files[0])], capture_output=True, text=True,
                                timeout=10)
        assert seeded.returncode == 0, seeded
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
                denied = project_result(exchange(client, request(10, "ReadRetention", other)))
                assert denied["code"] == "E_ACCESS_DENIED", denied
                policy = project_result(exchange(client, request(11, "ReadRetention", project)))
                assert policy["code"] == "OK" and policy["value"] == "1:720:24:168:720"
                changed = project_result(exchange(client, request(12, "SetRetention", project,
                                                          argument="1:24:1:24:72")))
                assert changed["code"] == "OK" and changed["value"] == "2", changed
                stale = project_result(exchange(client, request(13, "SetRetention", project,
                                                        argument="1:24:1:24:72")))
                assert stale["code"] == "E_STALE_POLICY", stale
                denied = project_result(exchange(client, request(18, "ResourceStatus", other)))
                assert denied["code"] == "E_ACCESS_DENIED", denied
                resources = project_result(exchange(client, request(19, "ResourceStatus", project)))
                assert resources["code"] == "OK", resources
                counts = dict(pair.split("=") for pair in resources["value"].split(","))
                assert all(value.isdecimal() for value in counts.values())
                assert list(map(int, list(counts.values())[:10])) == [
                    2, 128, 1024, 64, 65536, 1048576, 268435456, 60000, 120000, 10000]
                assert len(counts) == 27 and not any(map(int, list(counts.values())[10:]))
                diagnostic = project_result(exchange(client, request(20, "CreateDiagnostic", project)))
                backup = project_result(exchange(client, request(21, "CreateBackup", project)))
                assert diagnostic["code"] == "OK" and diagnostic["value"].startswith("diag-")
                assert backup["code"] == "OK" and backup["value"].startswith("backup-")
                project_dir = state / "projects" / project
                diagnostic_file = project_dir / "diagnostics" / diagnostic["value"]
                backup_file = project_dir / "backups" / backup["value"]
                assert diagnostic_file.read_text().splitlines() == [
                    "MAPP-DIAG/2", "project=" + project, "policy_revision=2", resources["value"]]
                assert diagnostic_file.stat().st_mode & 0o777 == 0o600
                assert backup_file.stat().st_mode & 0o777 == 0o600
                for artifact in (diagnostic_file, backup_file):
                    assert b"PROXY_FAKE_PRIVATE" not in artifact.read_bytes()
                    assert b"APP_FAKE_PRIVATE" not in artifact.read_bytes()
                    assert b"SESSION_FAKE_PRIVATE" not in artifact.read_bytes()
                    os.utime(artifact, (1577836800, 1577836800))
                user_export = root / "approved-user-export.txt"
                user_export.write_text("fictional-user-source")
                preview_packet = request(14, "PreviewExpiry", project)
                preview = project_result(exchange(client, preview_packet))
                parts = preview["value"].split(":")
                assert preview["code"] == "OK" and parts[:8] == [
                    f"{14:032x}", "1", "1", "1", "0", "0", "0", "2"] and int(parts[8]) > 0, preview
                assert project_result(exchange(client, preview_packet)) == preview
                purged_packet = request(15, "PurgeExpired", project, argument=f"{14:032x}")
                purged = project_result(exchange(client, purged_packet))
                assert purged["code"] == "OK" and purged["value"] == "1:1:2", purged
                assert project_result(exchange(client, purged_packet)) == purged
                assert not diagnostic_file.exists() and not backup_file.exists()
                assert user_export.read_text() == "fictional-user-source"
                assert project_result(exchange(client, request(16, "ReadHistory", project,
                                                             argument="0")))["code"] == "E_HISTORY_GAP"
                surviving = project_result(exchange(client, request(17, "ReadHistory", project,
                                                              argument="1")))
                assert surviving["code"] == "OK" and surviving["value"].startswith("2:"), surviving
                after = project_result(exchange(client, request(18, "PreviewExpiry", project)))
                assert after["code"] == "OK" and after["value"].endswith(":0:0:0:0:0:1:0:0"), after
                for number in range(30, 100):
                    repeated = project_result(exchange(client, request(number, "PreviewExpiry", project)))
                    assert repeated["code"] == "OK", repeated
                second = project_result(exchange(client, request(100, "CreateProject")))
                assert second["code"] == "OK"
                other_project = second["value"]
                isolated = project_result(exchange(client, request(101, "PreviewExpiry", other_project)))
                assert isolated["code"] == "OK" and isolated["project"] == other_project
        finally:
            stop(daemon)
        staged_backup = project_dir / "backups" / (".backup-" + "b" * 32 + ".next")
        staged_diagnostic = project_dir / "diagnostics" / (".diag-" + "c" * 32 + ".next")
        for staged in (staged_backup, staged_diagnostic):
            staged.write_bytes(b"fictional-interrupted-artifact")
            staged.chmod(0o600)
        daemon = host(binary, runtime, state, group)
        try:
            assert not staged_backup.exists() and not staged_diagnostic.exists(), (
                "startup removes only owned unpublished artifact staging files")
        finally:
            stop(daemon)
        runtime_project = runtime / "projects" / project
        assert stat.S_IMODE(runtime_project.stat().st_mode) == 0o700
        spool = runtime_project / ("spool-" + "a" * 32)
        spool.write_bytes(b"fictional-transient-body")
        spool.chmod(0o600)
        daemon = host(binary, runtime, state, group)
        try:
            assert not spool.exists(), "restart recovers prior transient body spool"
            spool.write_bytes(b"fictional-transient-body")
            spool.chmod(0o600)
        finally:
            stop(daemon)
        assert not spool.exists(), "normal stop removes transient body spool"
        daemon = host(binary, runtime, state, group)
        spool.write_bytes(b"fictional-crash-body")
        spool.chmod(0o600)
        daemon.kill()
        daemon.communicate(timeout=5)
        daemon = host(binary, runtime, state, group)
        try:
            assert not spool.exists(), "forced process crash recovers transient body spool"
        finally:
            stop(daemon)
        daemon = host(binary, runtime, state, group)
        spool.symlink_to(user_export)
        daemon.send_signal(signal.SIGTERM)
        output, error = daemon.communicate(timeout=5)
        assert daemon.returncode == 1 and "E_SPOOL_CLEANUP" in error
        assert "ADMIN_HOST_STOPPED" not in output and spool.is_symlink()
        assert user_export.read_text() == "fictional-user-source"
        spool.unlink()
        daemon = host(binary, runtime, state, group)
        stop(daemon)
        raw = files[0].read_bytes()
        assert b"expired-fixture-marker" not in raw and b"fresh-fixture-marker" in raw
        assert b"PROXY_FAKE_PRIVATE" not in raw and b"APP_FAKE_PRIVATE" not in raw
        assert b"SESSION_FAKE_PRIVATE" not in raw
        daemon = host(binary, runtime, state, group)
        try:
            with connect(runtime) as client:
                policy = project_result(exchange(client, request(19, "ReadRetention", project)))
                assert policy["code"] == "OK" and policy["value"] == "2:24:1:24:72"
                kept_diag = project_result(exchange(client, request(110, "CreateDiagnostic", project)))
                kept_backup = project_result(exchange(client, request(111, "CreateBackup", project)))
                assert kept_diag["code"] == "OK" and kept_backup["code"] == "OK"
        finally:
            stop(daemon)
        daemon = host(binary, runtime, state, group)
        try:
            assert (state / "projects" / project / "diagnostics" / kept_diag["value"]).exists()
            assert (state / "projects" / project / "backups" / kept_backup["value"]).exists()
            with connect(runtime) as client:
                assert project_result(exchange(client, request(112, "ReadRetention", project)))[
                    "value"] == "2:24:1:24:72"
        finally:
            stop(daemon)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
