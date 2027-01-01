"""Check the exact frame independently, including byte lengths and SHA-256 values."""

import hashlib
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


SOURCE = Path(__file__).resolve().parents[1] / "fixtures/bundle-v1/DIFF-01.mappbundle"
NAMES = ("manifest.txt", "left.txt", "right.txt", "result.txt", "commentary.txt")


def exercise(folder):
    expected = bytearray(b"mapp-frame 1\nentries 5\n")
    payload = bytearray()
    for name in NAMES:
        body = (folder / name).read_bytes()
        digest = hashlib.sha256(body).hexdigest()
        expected.extend(f"entry {name} {len(body)} {digest}\n".encode("ascii"))
        payload.extend(body)
    subprocess.run([sys.argv[1]], cwd=folder, check=True, timeout=30)
    actual = (folder / "frame.bin").read_bytes()
    if actual != expected + b"\n" + payload:
        raise AssertionError("Unexpected frame bytes, order, lengths or digests")
    return actual


with tempfile.TemporaryDirectory() as root:
    first = shutil.copytree(SOURCE, Path(root) / "one")
    second = shutil.copytree(SOURCE, Path(root) / "different" / "directory")
    original = exercise(first)
    if exercise(second) != original:
        raise AssertionError("Serialization depends on the working directory")

    # Change one retained value and pin the new answer independently.
    (second / "right.txt").write_bytes(b"standard\npickup\n")
    (second / "result.txt").write_bytes(
        b"completion exact\nconclusion different\nleft 3\nright 2\nretained 1\n"
        b"deletions 2\ninsertions 1\nThe ordered line values differ.\n"
    )
    changed = exercise(second)
    old_digest = hashlib.sha256((first / "right.txt").read_bytes()).hexdigest().encode()
    if old_digest in changed:
        raise AssertionError("The changed observation retained its old digest")
