"""Run with Python 3.9+ in a MAPP checkout with the Qt/Ninja toolchain.

The default run covers both the default and relative runtime directories.
Use --layout shared or --layout multi-relative for additional configurations.
Only a temporary copy of the tracked sources is edited.
"""

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def exercise(source, build, prefix, layout):
    # A relative runtime directory is resolved independently at each target's
    # binary directory. An absolute one below aliases the canonical executable.
    runtime = Path(".")
    generator = "Ninja"
    options = ["-UCMAKE_RUNTIME_OUTPUT_DIRECTORY*", "-DCMAKE_BUILD_TYPE=Debug"]
    if layout == "relative":
        runtime = Path("bin")
        options.append("-DCMAKE_RUNTIME_OUTPUT_DIRECTORY:STRING=bin")
    elif layout == "shared":
        runtime = build / "shared bin"
        options.append(f"-DCMAKE_RUNTIME_OUTPUT_DIRECTORY:PATH={runtime}")
    elif layout == "multi-relative":
        generator = "Ninja Multi-Config"
        runtime = Path("debug bin")
        options = ["-DCMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG:STRING=debug bin"]
    print(f"Testing {layout} ({generator})", flush=True)
    suffix = ".exe" if os.name == "nt" else ""
    cli = build / runtime / ("mapp" + suffix)
    desktop = build / "apps" / "desktop" / runtime / ("mapp_desktop" + suffix)
    sibling = desktop.with_name(cli.name)

    def rebuild():
        subprocess.run(["cmake", "--build", build, "--config", "Debug", "--target", "mapp_desktop"], check=True)

    def describe(path):
        return subprocess.check_output([path, "profile", "describe", "lines-v1"])

    def digest(path):
        with path.open("rb") as stream:
            h = hashlib.sha256()
            for chunk in iter(lambda: stream.read(1024 * 1024), b""):
                h.update(chunk)
            return h.hexdigest()

    def compare(label, expected):
        current, staged = digest(cli), digest(sibling)
        print(f"{label}: CLI {current}, sibling {staged}", flush=True)
        require(describe(cli) == expected, "Unexpected CLI output")
        require(describe(sibling) == expected, "Desktop sibling has stale CLI output")
        require(current == staged, "Desktop sibling has stale CLI bytes")
        return current

    subprocess.run(["cmake", "-S", source, "-B", build, "-G", generator, *options,
                    "-DMAPP_DESKTOP=ON", "-DBUILD_TESTING=OFF"],
                   check=True)
    rebuild()
    original = describe(cli)
    initial = compare("initial", original)
    require(cli.samefile(sibling) == (layout == "shared"), "Unexpected staging layout")
    desktop_time = desktop.stat().st_mtime_ns

    main = source / "apps" / "cli" / "main.cpp"
    saved = main.read_bytes()
    needle = b"std::cout << lines_profile"
    require(saved.count(needle) == 1, "Expected a single profile description")
    main.write_bytes(saved.replace(needle, b'std::cout << "[incremental] " << lines_profile'))
    rebuild()
    changed = compare("CLI-only edit", b"[incremental] " + original)
    require(changed != initial, "Probe did not change the CLI")
    require(desktop.stat().st_mtime_ns == desktop_time, "Desktop relinked on a CLI-only edit")

    paths = (desktop, cli, sibling)
    times = [p.stat().st_mtime_ns for p in paths]
    rebuild()
    require(times == [p.stat().st_mtime_ns for p in paths], "Unchanged rebuild wrote a binary")
    if not cli.samefile(sibling):
        sibling.unlink()
        rebuild()
        compare("missing sibling", b"[incremental] " + original)
        require(cli.stat().st_mtime_ns == times[1], "Staging relinked the CLI")

    main.write_bytes(saved)
    rebuild()
    compare("restored", original)
    require(desktop.stat().st_mtime_ns == desktop_time, "Desktop relinked during staging")
    subprocess.run(["cmake", "--install", build, "--config", "Debug", "--component", "Desktop", "--prefix", prefix],
                   check=True)
    require((prefix / "bin" / desktop.name).is_file(), "Missing installed desktop")
    require(describe(prefix / "bin" / cli.name) == original, "Wrong installed CLI")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--layout", action="append",
                        choices=("default", "relative", "shared", "multi-relative"))
    layouts = parser.parse_args().layout or ["default", "relative"]
    root = Path(__file__).resolve().parents[1]
    paths = subprocess.check_output(["git", "ls-files", "-z"], cwd=root)
    with tempfile.TemporaryDirectory(prefix="mapp-cli-") as folder:
        scratch = Path(folder)
        source = scratch / "source"
        for name in paths.rstrip(b"\0").split(b"\0"):
            path = Path(os.fsdecode(name))
            (source / path).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(root / path, source / path)
        # Reuse a preloaded archive for offline builds. CMake verifies its pinned digest.
        cache = Path("build/_vendor/openssl-downloads")
        if (root / cache).is_dir():
            shutil.copytree(root / cache, source / cache)
        for layout in layouts:
            # Reconfigure the single-config tree to reuse the real dependency
            # builds. Keep each layout's install prefix clean and independent.
            build = scratch / ("multi" if layout == "multi-relative" else "build")
            exercise(source, build, scratch / ("install-" + layout), layout)


if __name__ == "__main__":
    main()
