"""The service executable's explicit, loopback-only owned mTLS probe."""
import importlib.util
import os
import pathlib
import re
import signal
import subprocess
import sys
import tempfile

SOURCE = pathlib.Path(__file__).with_name("service-remote.py")
spec = importlib.util.spec_from_file_location("owned_remote", SOURCE)
remote = importlib.util.module_from_spec(spec)
spec.loader.exec_module(remote)
auth = remote.auth


def main(admin_binary, service_binary):
    import grp
    import pwd
    assert os.geteuid() != 0
    user = pwd.getpwuid(os.getuid()).pw_name
    group = next(item for item in grp.getgrall() if item.gr_gid > 0 and user in item.gr_mem)
    with tempfile.TemporaryDirectory(prefix="mapp-owned-probe-") as temp:
        root = pathlib.Path(temp)
        runtime, state = root / "run", root / "state"
        runtime.mkdir(mode=0o750)
        state.mkdir(mode=0o700)
        control = auth.start_host(admin_binary, runtime, state, group)
        with auth.connected(runtime) as client:
            project = auth.exchange(client, 1, "CreateProject")[6]
        auth.stop_host(control)
        ca, (client_cert, _) = auth.make_certificates(root)
        server_key, server_cert = remote.server_certificates(root)
        for name, content in (("client-auth/inbound-ca.pem", ca),
                              ("listener-server/cert.pem", server_cert),
                              ("listener-server/key.pem", server_key)):
            path = state / "trust" / name
            path.write_bytes(content.read_bytes())
            path.chmod(0o600)
        control = auth.start_host(admin_binary, runtime, state, group)
        with auth.connected(runtime) as client:
            auth.enroll(client, project, 10, "a" * 32, client_cert)
        auth.stop_host(control)
        token_file = root / "token"
        token_file.write_text(remote.TOKEN + "\n")
        token_file.chmod(0o600)
        origin = remote.OwnedOrigin()
        thread = remote.threading.Thread(target=origin.serve_forever, daemon=True)
        thread.start()
        env = os.environ.copy()
        env["RUNTIME_DIRECTORY"] = str(runtime)
        env["STATE_DIRECTORY"] = str(state)
        service = subprocess.Popen(
            [service_binary, "--owned-mtls-probe", project, str(origin.server_port),
             str(token_file)], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, bufsize=1)
        try:
            ready = service.stdout.readline().strip()
            match = re.fullmatch(
                r"MAPP_SERVICE_READY schema=4 listener=owned-loopback port=(\d+) admin=disabled",
                ready)
            assert match and service.poll() is None, (ready, service.stderr.read())
            port = int(match.group(1))
            with remote.connect(port, server_cert, client_cert, root / "client1.key") as client:
                head, body = remote.request(client, origin.server_port)
                assert head.startswith(b"HTTP/1.1 200") and body == b"owned:/owned", (head, body)
            assert origin.accepts == 1
            assert all(name.lower() != "proxy-authorization"
                       for name in origin.requests[0][1])
            service.send_signal(signal.SIGTERM)
            out, err = service.communicate(timeout=6)
            assert service.returncode == 0 and "MAPP_SERVICE_STOP listener=stopped" in out
            assert not err, (out, err)
            control = auth.start_host(admin_binary, runtime, state, group)
            with auth.connected(runtime) as client:
                observed = auth.exchange(client, 50, "ReadHistory", project, "0")
                assert observed[3] == "OK" and observed[6].endswith(":1"), observed
            auth.stop_host(control)
            print("SERVICE_OWNED_PROBE real executable TLS forwarding and persisted history passed")
        finally:
            if service.poll() is None:
                service.send_signal(signal.SIGTERM)
                service.communicate(timeout=6)
            origin.shutdown()
            origin.server_close()


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
