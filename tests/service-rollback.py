"""Check the current-source candidate's declared schema read ceiling.

Historical installed rollback evidence uses the frozen candidate package,
not this newly compiled source variant.
"""

import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile


def main(binary):
    version = subprocess.run([binary, "--version"], capture_output=True,
                             text=True, check=True)
    assert "schema=1" in version.stdout, version.stdout
    with tempfile.TemporaryDirectory(prefix="mapp-schema-rollback-") as temporary:
        state, runtime = Path(temporary) / "state", Path(temporary) / "run"
        state.mkdir(mode=0o700)
        runtime.mkdir(mode=0o750)
        schema = state / "schema.version"
        schema.write_text("2\n", encoding="ascii")
        schema.chmod(0o600)
        env = os.environ.copy()
        env.update(STATE_DIRECTORY=str(state), RUNTIME_DIRECTORY=str(runtime))
        process = subprocess.Popen([binary, "--lifecycle-only"], env=env,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        ready = process.stdout.readline().strip()
        assert ready == "MAPP_SERVICE_READY schema=2 listener=stopped", ready
        process.send_signal(signal.SIGTERM)
        out, err = process.communicate(timeout=5)
        assert process.returncode == 0 and not err and "MAPP_SERVICE_STOP" in out, (out, err)
        assert schema.read_text(encoding="ascii") == "2\n"
        schema.write_text("3\n", encoding="ascii")
        refused = subprocess.run([binary, "--lifecycle-only"], env=env,
                                 capture_output=True, text=True, timeout=5)
        assert refused.returncode == 1 and "E_SCHEMA_UNSUPPORTED" in refused.stderr, refused
        assert schema.read_text(encoding="ascii") == "3\n"
    print("Current-source candidate accepts schema 2 without rewrite and refuses schema 3.")


if __name__ == "__main__":
    main(sys.argv[1])
