"""Reimport both observation formats independently of the C++ writer."""

import csv
import json
from pathlib import Path
import subprocess
import sys
import tempfile


OMITTED = ["project-metadata", "other-records", "commentary", "result"]
HEADER = "version,profile,scope,omitted,conversion,side,count,ordinal,begin,end,ending,text"
META = ["1", "lines-v1", "selected-pair", "|".join(OMITTED), "numbers-as-text|json-string"]
ENDINGS = {"lf": b"\n", "crlf": b"\r\n", "none": b""}


def require(ok):
    if not ok:
        raise AssertionError("Unexpected observation export")


def unique(pairs):
    result = dict(pairs)
    require(len(result) == len(pairs))
    return result


def import_csv(path, report):
    with path.open(encoding="utf-8", newline="") as stream:
        rows = csv.reader(stream, strict=True)
        require(next(rows) == HEADER.split(","))
        for side in ("left", "right"):
            lines = report[side]
            prefix = META + [side, str(len(lines))]
            if not lines:
                require(next(rows) == prefix + [""] * 5)
            for line in lines:
                cells = next(rows)
                require(cells[:-1] == prefix + [str(line[k]) for k in ("ordinal", "begin", "end", "ending")])
                require(cells[-1].startswith("json:"))
                require(json.loads(cells[-1][5:]) == line["text"])
        require(next(rows, None) is None)


def restore(lines):
    require(type(lines) is list)
    result = bytearray()
    for number, line in enumerate(lines, 1):
        require(set(line) == {"ordinal", "begin", "end", "ending", "text"})
        require(all(type(line[k]) is int for k in ("ordinal", "begin", "end")))
        require(line["ordinal"] == number and line["begin"] == len(result))
        text = line["text"].encode("utf-8")
        require(b"\n" not in text)
        result.extend(text)
        require(line["end"] == len(result))
        ending = ENDINGS[line["ending"]]
        require(ending or (text and number == len(lines)))
        require(ending != b"\n" or not text.endswith(b"\r"))
        result.extend(ending)
    return bytes(result)


def check(folder, left, right):
    (folder / "left.txt").write_bytes(left)
    (folder / "right.txt").write_bytes(right)
    subprocess.run([sys.argv[1]], cwd=folder, check=True, timeout=30)
    report = json.loads((folder / "observations.json").read_bytes(), object_pairs_hook=unique)
    require(set(report) == {"version", "profile", "scope", "omitted", "left", "right"})
    require(type(report["version"]) is int and report["version"] == 1)
    require(report["profile"] == "lines-v1" and report["scope"] == "selected-pair")
    require(report["omitted"] == OMITTED)
    require(restore(report["left"]) == left and restore(report["right"]) == right)
    import_csv(folder / "observations.csv", report)


with tempfile.TemporaryDirectory() as root:
    folder = Path(root)
    repeated = 'café, "express"\\\r\n'.encode("utf-8")
    check(folder, repeated * 2 + b"0012\nnull\n\n", b'=1+2\n+5\n-4\n@name\n\t=1\n\r\x00"')
    check(folder, b"", b"")
    check(folder, b"\n" * 256, b"\x00" * 4096)
