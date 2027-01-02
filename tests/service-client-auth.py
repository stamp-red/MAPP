"""Owned public-certificate enrollment and durable revocation over MAPP/2."""
import base64
import grp
import hashlib
import os
import pathlib
import pwd
import re
import signal
import socket
import stat
import subprocess
import sys
import tempfile
import time

ZERO = "0" * 32


def run_openssl(*arguments):
    subprocess.run(["openssl", *map(str, arguments)], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=10)


def make_certificates(root, count=2):
    ca_key, ca_cert = root / "ca.key", root / "ca.pem"
    run_openssl("req", "-x509", "-newkey", "ec", "-pkeyopt",
                "ec_paramgen_curve:P-256", "-noenc", "-days", "30",
                "-subj", "/CN=owned-inbound-ca", "-addext",
                "basicConstraints=critical,CA:TRUE", "-addext",
                "keyUsage=critical,keyCertSign,cRLSign",
                "-keyout", ca_key, "-out", ca_cert)
    extension = root / "client.ext"
    extension.write_text("basicConstraints=critical,CA:FALSE\n"
                         "keyUsage=critical,digitalSignature\n"
                         "extendedKeyUsage=clientAuth\n")
    result = []
    for index in range(1, count + 1):
        key, csr, cert = (root / f"client{index}.{suffix}"
                          for suffix in ("key", "csr", "pem"))
        run_openssl("req", "-new", "-newkey", "ec", "-pkeyopt",
                    "ec_paramgen_curve:P-256", "-noenc", "-subj",
                    f"/CN=owned-client-{index}", "-keyout", key, "-out", csr)
        run_openssl("x509", "-req", "-in", csr, "-CA", ca_cert, "-CAkey", ca_key,
                    "-set_serial", str(index), "-days", "30",
                    "-extfile", extension, "-out", cert)
        result.append(cert)
    return ca_cert, result


def packet(number, operation, project=ZERO, argument="-"):
    return (f"MAPP/2\n{number:032x}\n{operation}\n{project}\n0\n{argument}\n"
            .encode("ascii"))


def exchange(client, number, operation, project=ZERO, argument="-"):
    client.sendall(packet(number, operation, project, argument))
    answer = client.recv(4096).decode("ascii").splitlines()
    assert len(answer) == 8 and answer[:2] == ["MAPP/2", "RESULT"], answer
    return answer


def start_host(binary, runtime, state, group):
    process = subprocess.Popen([binary, str(runtime), str(group.gr_gid), group.gr_name,
                                str(state)], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               text=True, bufsize=1)
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline and not (runtime / "admin.sock").exists():
        assert process.poll() is None, process.stderr.read()
        time.sleep(0.02)
    assert process.stdout.readline().strip() == "ADMIN_HOST_READY"
    return process


def stop_host(process):
    process.send_signal(signal.SIGTERM)
    out, err = process.communicate(timeout=6)
    assert process.returncode == 0 and "ADMIN_HOST_STOPPED" in out and not err, (out, err)


def connected(runtime):
    client = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    client.settimeout(3)
    client.connect(str(runtime / "admin.sock"))
    return client


def enroll(client, project, number, tx, certificate):
    public_pem = certificate.read_bytes()
    digest = hashlib.sha256(public_pem).hexdigest()
    answer = exchange(client, number, "BeginClientEnroll", project,
                      f"1:{tx}:{len(public_pem)}:{digest}")
    assert answer[3] == "OK", answer
    for offset in range(0, len(public_pem), 1024):
        chunk = base64.b64encode(public_pem[offset:offset + 1024]).decode("ascii")
        answer = exchange(client, number + 1 + offset // 1024, "ChunkClientEnroll",
                          project, f"{tx}:{offset}:{chunk}")
        assert answer[3] == "OK", answer
    answer = exchange(client, number + 10, "CommitClientEnroll", project, tx)
    assert answer[3] == "OK" and re.fullmatch("[0-9a-f]{64}", answer[6]), answer
    return answer[6], digest


def main(binary):
    assert os.geteuid() != 0
    user = pwd.getpwuid(os.getuid()).pw_name
    group = next(item for item in grp.getgrall() if item.gr_gid > 0 and user in item.gr_mem)
    with tempfile.TemporaryDirectory(prefix="mapp-client-auth-") as temp:
        root = pathlib.Path(temp)
        runtime, state = root / "run", root / "state"
        runtime.mkdir(mode=0o750)
        state.mkdir(mode=0o700)
        process = start_host(binary, runtime, state, group)
        with connected(runtime) as client:
            created = exchange(client, 1, "CreateProject")
            project = created[6]
            assert created[3] == "OK" and re.fullmatch("[0-9a-f]{32}", project), created
            other = exchange(client, 2, "CreateProject")[6]
        stop_host(process)
        ca_cert, (cert, rotated) = make_certificates(root)
        ca_path = state / "trust" / "client-auth" / "inbound-ca.pem"
        ca_path.write_bytes(ca_cert.read_bytes())
        ca_path.chmod(0o600)
        process = start_host(binary, runtime, state, group)
        tx = "a" * 32
        with connected(runtime) as client:
            identity, digest = enroll(client, project, 10, tx, cert)
            duplicate = exchange(client, 25, "BeginClientEnroll", other,
                                 f"1:{'b' * 32}:{len(cert.read_bytes())}:{digest}")
            assert duplicate[3] == "OK", duplicate
            copied = base64.b64encode(cert.read_bytes()).decode("ascii")
            assert exchange(client, 26, "ChunkClientEnroll", other,
                            f"{'b' * 32}:0:{copied}")[3] == "OK"
            conflict = exchange(client, 30, "CommitClientEnroll", other, "b" * 32)
            assert conflict[3] == "E_CLIENT_DUPLICATE", conflict
            unknown = "e" * 32 if project != "e" * 32 else "f" * 32
            assert exchange(client, 10, "BeginClientEnroll", unknown,
                            f"1:{tx}:{len(cert.read_bytes())}:{digest}")[3] == "E_ACCESS_DENIED"
            assert exchange(client, 26, "ChunkClientEnroll", unknown,
                            f"{'b' * 32}:0:{copied}")[3] == "E_ACCESS_DENIED"
            assert exchange(client, 20, "CommitClientEnroll", unknown, tx)[3] == "E_ACCESS_DENIED"
            assert exchange(client, 60, "RevokeClient", unknown,
                            "0" * 64)[3] == "E_ACCESS_DENIED"
            bad_tx = "c" * 32
            # A real private key appended to an otherwise valid public leaf
            # must be rejected before any durable enrollment is published.
            bad_chain = cert.read_bytes() + (root / "client1.key").read_bytes()
            bad_digest = hashlib.sha256(bad_chain).hexdigest()
            assert exchange(client, 33, "BeginClientEnroll", project,
                            f"1:{bad_tx}:{len(bad_chain)}:{bad_digest}")[3] == "OK"
            for offset in range(0, len(bad_chain), 1024):
                chunk = base64.b64encode(bad_chain[offset:offset + 1024]).decode()
                assert exchange(client, 34 + offset // 1024, "ChunkClientEnroll", project,
                                f"{bad_tx}:{offset}:{chunk}")[3] == "OK"
            assert exchange(client, 39, "CommitClientEnroll", project,
                            bad_tx)[3] == "E_CERT_INVALID"
            second, _ = enroll(client, project, 40, "d" * 32, rotated)
            assert second != identity
            prepared_tx = "e" * 32
            assert exchange(client, 63, "BeginClientEnroll", project,
                            f"1:{prepared_tx}:{len(cert.read_bytes())}:{digest}")[3] == "OK"
            assert exchange(client, 63, "RevokeClient", project,
                            identity)[3] == "E_COMMAND_CONFLICT"
            revoked = exchange(client, 60, "RevokeClient", project, identity)
            assert revoked[3] == "OK" and revoked[6] == identity, revoked
            replay = exchange(client, 60, "RevokeClient", project, identity)
            assert replay[3] == "OK", replay
            assert exchange(client, 60, "BeginClientEnroll", project,
                            f"1:{'f' * 32}:{len(cert.read_bytes())}:{digest}")[3] == "E_COMMAND_CONFLICT"
            assert exchange(client, 60, "ChunkClientEnroll", project,
                            f"{prepared_tx}:0:{copied}")[3] == "E_COMMAND_CONFLICT"
            assert exchange(client, 60, "CommitClientEnroll", project,
                            prepared_tx)[3] == "E_COMMAND_CONFLICT"
            reused = exchange(client, 60, "RevokeClient", project, second)
            assert reused[3] == "E_COMMAND_CONFLICT", reused
        stop_host(process)
        registry = state / "trust" / "client-auth" / "clients.v1"
        data = registry.read_text()
        assert stat.S_IMODE(registry.stat().st_mode) == 0o600
        assert identity in data and second in data
        assert "PRIVATE KEY" not in data and "BEGIN CERTIFICATE" not in data
        process = start_host(binary, runtime, state, group)
        with connected(runtime) as client:
            committed = exchange(client, 70, "CommitClientEnroll", project, tx)
            assert committed[3] == "OK" and committed[6] == identity, committed
            denied = exchange(client, 71, "RevokeClient", other, identity)
            assert denied[3] == "E_CLIENT_UNKNOWN", denied
            replay = exchange(client, 60, "RevokeClient", project, identity)
            assert replay[3] == "OK", replay
            assert exchange(client, 60, "BeginClientEnroll", project,
                            f"1:{'f' * 32}:{len(cert.read_bytes())}:{digest}")[3] == "E_COMMAND_CONFLICT"
            assert exchange(client, 60, "ChunkClientEnroll", project,
                            f"{'f' * 32}:0:{copied}")[3] == "E_COMMAND_CONFLICT"
        stop_host(process)
        print("SERVICE_CLIENT_AUTH owned enrollment, durable receipt and revoke passed")


if __name__ == "__main__":
    main(sys.argv[1])
