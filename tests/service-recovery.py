"""Recover a real interrupted SQLite upgrade before exposing local control."""

import grp
from hashlib import sha256
import os
from pathlib import Path
import pwd
import shutil
import signal
import socket
import sqlite3
import stat
import subprocess
import sys
import tempfile
import time


def launch(binary, runtime, state, group):
    process = subprocess.Popen(
        [binary, str(runtime), str(group.gr_gid), group.gr_name, str(state)],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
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


def denied(binary, runtime, state, group):
    result = subprocess.run(
        [binary, str(runtime), str(group.gr_gid), group.gr_name, str(state)],
        capture_output=True, text=True, timeout=5)
    assert result.returncode == 1 and "E_ADMIN_STATE" in result.stderr, result
    assert not (runtime / "admin.sock").exists()


def main(binary, probe, specimen):
    assert os.geteuid() != 0
    account = pwd.getpwuid(os.getuid())
    group = next(g for g in grp.getgrall() if g.gr_gid > 0 and account.pw_name in g.gr_mem)
    with tempfile.TemporaryDirectory(prefix="mapp-hot-journal-") as temporary:
        root = Path(temporary)
        state, runtime = root / "state", root / "run"
        state.mkdir(mode=0o700)
        runtime.mkdir(mode=0o750)
        with sqlite3.connect(f"file:{specimen}?mode=ro", uri=True) as db:
            project = db.execute("SELECT id FROM project").fetchone()[0]
        (state / "projects").mkdir(mode=0o700)
        nested = state / "projects" / project
        nested.mkdir(mode=0o700)
        file = nested / "project.mapp"
        shutil.copyfile(specimen, file)
        file.chmod(0o600)
        identity = file.stat()
        (state / "project-acl.v1").write_text(
            f"MAPP-ACL/2\nP {project} project.mapp {account.pw_uid} "
            f"{identity.st_dev} {identity.st_ino} {account.pw_name}\n", encoding="ascii")
        (state / "project-acl.v1").chmod(0o600)
        prior_umask = os.umask(0o077)
        try:
            interrupted = subprocess.run([probe, "interrupt", str(file), "9"],
                                         capture_output=True, text=True, timeout=10)
        finally:
            os.umask(prior_umask)
        journal = Path(str(file) + "-journal")
        assert interrupted.returncode == 86 and journal.is_file(), interrupted
        assert stat.S_IMODE(journal.stat().st_mode) == 0o600
        assert int.from_bytes(file.read_bytes()[60:64], "big") == 13
        assert file.stat().st_ino == identity.st_ino
        before = (sha256(file.read_bytes()).digest(), sha256(journal.read_bytes()).digest())
        duplicate = state / "project-duplicate.mapp"
        shutil.copyfile(specimen, duplicate)
        duplicate.chmod(0o600)
        denied(binary, runtime, state, group)
        assert (sha256(file.read_bytes()).digest(), sha256(journal.read_bytes()).digest()) == before, (
            "unsafe state must be rejected before SQLite recovery mutates the registered DB")
        duplicate.unlink()
        service = launch(binary, runtime, state, group)
        try:
            assert not journal.exists(), "SQLite rolled back the hot journal"
            assert file.stat().st_ino == identity.st_ino
            with sqlite3.connect(f"file:{file}?mode=ro", uri=True) as db:
                assert db.execute("PRAGMA user_version").fetchone() == (13,)
                assert db.execute("PRAGMA integrity_check").fetchone() == ("ok",)
                assert db.execute("SELECT id FROM project").fetchone() == (project,)
            with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
                client.settimeout(3)
                client.connect(str(runtime / "admin.sock"))
                client.sendall(f"MAPP/2\n{'1':0>32}\nProjectStatus\n{project}\n0\n-\n".encode("ascii"))
                fields = client.recv(4096).decode("ascii").splitlines()
                assert fields[1:5] == ["RESULT", "1".zfill(32), "OK", project], fields
        finally:
            stop(service)
        service = launch(binary, runtime, state, group)
        stop(service)
        unrelated = root / "fictional-user-source"
        unrelated.write_text("fictional-owned-data", encoding="ascii")
        journal.symlink_to(unrelated)
        denied(binary, runtime, state, group)
        assert unrelated.read_text(encoding="ascii") == "fictional-owned-data"
        journal.unlink()
        wal = Path(str(file) + "-wal")
        wal.write_bytes(b"fictional-unsupported-sidecar")
        wal.chmod(0o600)
        denied(binary, runtime, state, group)
        wal.unlink()
    print("Registered v9 hot-journal rollback, v13 upgrade, restart and unsafe-sidecar denial passed.")


if __name__ == "__main__":
    main(*sys.argv[1:])
