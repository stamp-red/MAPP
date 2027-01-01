"""Reproduce the public fixture using only the standalone reader and a temporary copy."""

import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


SOURCE = Path(__file__).resolve().parents[1] / "fixtures/bundle-v1/DIFF-01.mappbundle"
DIFFERENT = (
    "completion exact\nconclusion different\nleft 3\nright 2\nretained 2\n"
    "deletions 1\ninsertions 0\nThe ordered line values differ.\n"
)


def exercise(reader, bundle):
    def check(code, output="", error=""):
        result = subprocess.run(
            [reader, bundle], capture_output=True, encoding="utf-8", timeout=15
        )
        actual = result.returncode, result.stdout, result.stderr
        if actual != (code, output, error):
            raise AssertionError(f"Expected {(code, output, error)!r}, got {actual!r}")

    check(0, DIFFERENT)
    for member in ("manifest", "left", "right", "result", "commentary"):
        path = bundle / f"{member}.txt"
        path.unlink()
        check(3, error=f"Incomplete bundle, missing {path.name}\n")
        shutil.copyfile(SOURCE / path.name, path)

    # Write bytes on every platform. Manifest and result must be LF-only, while
    # observations distinguish literal CR, CRLF and LF even on Windows.
    manifest = bundle / "manifest.txt"
    bare = manifest.read_bytes().replace(b"reviewed commentary.txt", b"none")
    manifest.write_bytes(bare)
    check(2, error="Unexpected bundle entry\n")
    (bundle / "commentary.txt").unlink()
    check(0, DIFFERENT)
    for invalid in (bare.replace(b"lines-v1", b"lines-v2"), bare.replace(b"\n", b"\r\n")):
        manifest.write_bytes(invalid)
        check(2, error="Unsupported manifest or profile\n")
    manifest.write_bytes(bare)

    result = bundle / "result.txt"
    left, right = bundle / "left.txt", bundle / "right.txt"
    mismatch = "Stored result does not match the approved inputs\n"
    result.write_bytes(DIFFERENT.replace("retained 2", "retained 1").encode())
    check(1, error=mismatch)
    result.write_bytes(DIFFERENT.encode())
    right.write_bytes(b"express\nstandard\n")
    check(1, error=mismatch)

    for count, a, b in (
        (0, b"", b""),
        (3, "café\r\n\nx\r".encode(), "café\n\nx\r\r\n".encode()),
        (1, b"x" * 4096, b"x" * 4096),
        (256, b"\n" * 256, b"\n" * 256),
    ):
        same = (
            f"completion exact\nconclusion agree\nleft {count}\nright {count}\n"
            f"retained {count}\ndeletions 0\ninsertions 0\nThe ordered line values agree.\n"
        )
        left.write_bytes(a)
        right.write_bytes(b)
        result.write_bytes(same.encode())
        check(0, same)

    left.write_bytes(b"\xed\xa0\x80")
    check(2, error="Invalid UTF-8\n")
    left.write_bytes(b"x" * 4097)
    check(3, error="Bundle file exceeds 4096 bytes\n")
    left.write_bytes(b"\n" * 257)
    check(3, error="Observation exceeds 256 lines\n")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as root:
        exercise(sys.argv[1], shutil.copytree(SOURCE, Path(root) / SOURCE.name))
