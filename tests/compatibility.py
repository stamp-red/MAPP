"""Replay the frozen project and bundle specimens in isolated temporary folders."""
from contextlib import closing
from hashlib import sha256
from pathlib import Path
from shutil import copyfile
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def run(*args, code=0):
    result = subprocess.run(args, capture_output=True, text=True, timeout=45)
    require(result.returncode == code,
            f"{Path(args[0]).name} {args[1]}: expected {code}, got {result.returncode}: "
            f"{result.stderr.strip()}")
    return result.stdout


def inventory(root):
    expected = {f"projects/v{i}.sqlite" for i in range(1, 11)} | {"bundles/v1.frame", "bundles/v2.frame"}
    observed = set()
    for line in (root / "SHA256SUMS").read_text(encoding="ascii").splitlines():
        sha, path = line.split("  ")
        require(path in expected - observed and digest(root / path) == sha, f"specimen digest: {path}")
        observed.add(path)
    require(observed == expected, "incomplete specimen inventory")
    require({p.relative_to(root).as_posix() for sub in ("projects", "bundles")
             for p in (root / sub).iterdir()} == expected, "unexpected specimen or sidecar")


def database_state(path):
    # A read-write (not immutable) handle lets SQLite roll back an interrupted
    # writer's hot journal. This helper is called ONLY on disposable copies.
    with closing(sqlite3.connect(path.as_uri() + "?mode=rw", uri=True)) as db:
        version = db.execute("PRAGMA user_version").fetchone()[0]
        require(db.execute("PRAGMA application_id").fetchone() == (0x4D415050,), "application ID")
        require(db.execute("PRAGMA integrity_check").fetchall() == [("ok",)], "project integrity")
        require(not db.execute("PRAGMA foreign_key_check").fetchall(), "broken reference")
        return version, list(db.iterdump())


def header_version(path):
    return int.from_bytes(path.read_bytes()[60:64], "big")


def replay(root, binary, probe):
    inventory(root)
    expected = (root / "compare-saved.txt").read_text(encoding="utf-8")

    def compare(file):
        out = run(binary, "compare-saved", file, "1", "1", "1", "3", code=1)
        require(out == expected, "comparison output differs from the reviewed result")

    with TemporaryDirectory() as tmp:
        out = Path(tmp).resolve()
        for v in range(1, 11):
            source = root / "projects" / f"v{v}.sqlite"
            file = out / source.name
            copyfile(source, file)
            require(database_state(file)[0] == v, "wrong source schema")
            before = digest(file)
            if v != 11:
                run(probe, "refuse-read", file, str(v))
                require(digest(file) == before, "read-only refusal changed the input")
            if v == 10:
                run(probe, "refuse-write", file, str(v))
                run(binary, "compare-saved", file, "1", "1", "1", "3", code=4)
                require(digest(file) == before, "newer project changed on refusal")
                continue
            compare(file)  # The actual CLI opens and upgrades older project files.
            require(database_state(file)[0] == 11, "upgrade did not reach the current format")
            with closing(sqlite3.connect(file.as_uri() + "?mode=ro", uri=True)) as db:
                counters = db.execute("SELECT evicted, generation FROM live_meta").fetchall()
                require(counters == ([(3, 4)] if v >= 6 else [(0, 0)]), "live counters changed")
            before_read = digest(file)
            run(probe, "read", file, str(v))
            require(digest(file) == before_read, "read-only access changed the current format")
            compare(file)  # Fresh process, no second upgrade.
        # The SQLite VFS exits after the main DB sync, before journal finalization.
        # Capture the on-disk evidence before any SQL opens the file for recovery.
        for v in (1, 8):
            crash = out / f"interrupted-{v}.sqlite"
            copyfile(root / "projects" / f"v{v}.sqlite", crash)
            previous = database_state(crash)
            run(probe, "interrupt", crash, str(v), code=86)
            journal = Path(str(crash) + "-journal")
            require(journal.is_file() and journal.stat().st_size > 0 and header_version(crash) == 11,
                    "migration did not leave upgraded pages and a rollback journal")
            # A separate recovered copy checks the pre-upgrade logical state.
            # Leave the original hot pair and its writer-lock directory alone:
            # the first SQLite connection to it must be MAPP's normal reopen.
            oracle_dir = out / f"rollback-oracle-{v}"
            oracle_dir.mkdir()
            oracle = oracle_dir / crash.name
            copyfile(crash, oracle)
            copyfile(journal, oracle_dir / journal.name)
            require(database_state(oracle) == previous, "rollback lost the prior schema or data")
            compare(crash)
            require(database_state(crash)[0] == 11, "recovery retry did not finish migration")
            run(probe, "read", crash, str(v))
        for v in (1, 2):
            path = out / f"v{v}.frame"
            copyfile(root / "bundles" / path.name, path)
            original = digest(path)
            run(probe, "bundle", path, str(v))
            require(digest(path) == original, "inspection altered the original frame")
    inventory(root)
    print("Project v1-v9 migrated to v11, reserved future v10 refused; v1/v8 crash, rollback and retry passed.")
    print("Bundle v1 canonical bytes and reproduction, future manifest v2 read-only fallback passed.")


if __name__ == "__main__":
    # CTest supplies absolute executable paths, also accept paths relative to cwd.
    replay(*(Path(arg).resolve() for arg in sys.argv[1:]))
