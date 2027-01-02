"""Exercise the real headless service host without systemd or root privileges.

Package installation, systemd modes, and upgrade/rollback are tested separately
on a clean Debian VM. This portable test checks the process and state contract.
"""

import os
import pathlib
import selectors
import signal
import socket
import subprocess
import sys
import tempfile
import time


def assert_exit(binary, environment, expected):
    run = subprocess.run([binary, "--lifecycle-only"], env=environment,
                         capture_output=True, text=True,
                         timeout=5, check=False)
    assert run.returncode == 1, (run.returncode, run.stdout, run.stderr)
    assert expected in run.stderr, run.stderr


def start(binary, environment, probe=False):
    # The installed normal mode now opens an authenticated Unix admin socket.
    # Keep this nonroot process/schema test isolated from system account setup;
    # installed normal-mode acceptance runs in a clean Debian VM.
    arguments = [binary, "--lifecycle-probe"] if probe else [binary, "--lifecycle-only"]
    process = subprocess.Popen(arguments, env=environment, stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, text=True, bufsize=1)
    selector = selectors.DefaultSelector()
    selector.register(process.stdout, selectors.EVENT_READ)
    try:
        events = selector.select(timeout=5)
        assert events, f"service did not become ready; exit={process.poll()}"
        line = process.stdout.readline().strip()
        assert line.startswith("MAPP_SERVICE_READY schema="), line
        if probe:
            assert "listener=probe port=" in line, line
            port = int(line.split("port=", 1)[1])
            assert 0 < port <= 65535
        else:
            assert line.endswith("listener=stopped"), line
        assert process.poll() is None
        sockets = socket_fds(process)
        assert bool(sockets) == probe, f"unexpected socket inventory: {sockets}"
        return (process, port) if probe else process
    except BaseException:
        process.kill()
        process.communicate(timeout=5)
        raise
    finally:
        selector.close()


def socket_fds(process):
    return [entry for entry in pathlib.Path(f"/proc/{process.pid}/fd").iterdir()
            if entry.is_symlink() and os.readlink(entry).startswith("socket:")]


def wait_for_accepted_client(process):
    deadline = time.monotonic() + 2
    while time.monotonic() < deadline:
        if len(socket_fds(process)) >= 2:
            return
        time.sleep(0.005)
    raise AssertionError("lifecycle probe never accepted the owned client")


def stop(process, stop_signal):
    before = time.monotonic()
    process.send_signal(stop_signal)
    stdout, stderr = process.communicate(timeout=5)
    assert time.monotonic() - before < 5
    assert process.returncode == 0, (process.returncode, stdout, stderr)
    assert "MAPP_SERVICE_STOP listener=stopped" in stdout, stdout
    assert not stderr, stderr


def main(binary):
    version = subprocess.run([binary, "--version"], capture_output=True,
                             text=True, check=True)
    assert "schema=4" in version.stdout, version.stdout
    with tempfile.TemporaryDirectory(prefix="mapp-service-") as temporary:
        root = pathlib.Path(temporary)
        state = root / "state"
        runtime = root / "run"
        state.mkdir(mode=0o700)
        runtime.mkdir(mode=0o750)
        environment = os.environ.copy()
        environment.update(STATE_DIRECTORY=str(state), RUNTIME_DIRECTORY=str(runtime))

        assert_exit(binary, dict(environment, MAPP_RESOURCE_LIMITS="2,1"), "E_RESOURCE_LIMITS")
        assert not (state / "schema.version").exists()
        running = start(binary, environment)
        assert (state / "schema.version").read_text() == "4\n"
        assert (state / "schema.version").stat().st_mode & 0o777 == 0o600
        assert (state / "service.lock").stat().st_mode & 0o777 == 0o600
        assert_exit(binary, environment, "E_LOCK_BUSY")
        stop(running, signal.SIGTERM)

        stop(start(binary, environment), signal.SIGINT)
        probe, port = start(binary, environment, probe=True)
        with socket.create_connection(("127.0.0.1", port), timeout=2):
            wait_for_accepted_client(probe)
            probe.send_signal(signal.SIGTERM)
        stdout, stderr = probe.communicate(timeout=5)
        assert probe.returncode == 0, (stdout, stderr)
        assert "MAPP_SERVICE_STOP listener=stopped" in stdout
        with socket.socket() as replacement:
            replacement.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            replacement.bind(("127.0.0.1", port))

        reduced = dict(environment, MAPP_RESOURCE_LIMITS="2,1,1,1,512,16,24,5000,500,40")
        probe, port = start(binary, reduced, probe=True)
        with socket.create_connection(("127.0.0.1", port), timeout=2) as held:
            wait_for_accepted_client(probe)
            before = time.monotonic()
            probe.send_signal(signal.SIGTERM)
            stdout, stderr = probe.communicate(timeout=5)
            assert time.monotonic() - before < 1, (stdout, stderr)
            assert probe.returncode == 1, (stdout, stderr)
            assert "E_DRAIN_FORCED" in stderr, stderr
            try:
                assert held.recv(1) == b""
            except ConnectionResetError:
                pass
        with socket.socket() as replacement:
            replacement.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            replacement.bind(("127.0.0.1", port))
        (state / "schema.version").write_text("1\n")
        (state / ".schema.version.next").mkdir()
        assert_exit(binary, environment, "E_SCHEMA_MIGRATION")
        assert (state / "schema.version").read_text() == "1\n"
        (state / ".schema.version.next").rmdir()
        stop(start(binary, environment), signal.SIGTERM)
        assert (state / "schema.version").read_text() == "4\n"

        (state / "schema.version").write_text("9\n")
        assert_exit(binary, environment, "E_SCHEMA_UNSUPPORTED")
        assert (state / "schema.version").read_text() == "9\n"
        state.chmod(0o750)
        assert_exit(binary, environment, "E_STATE_DIR")


if __name__ == "__main__":
    main(sys.argv[1])
