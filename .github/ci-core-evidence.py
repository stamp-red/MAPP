"""Fail unless a built headless CTest tree uses the promised native toolchain."""

import json
import pathlib
import platform
import re
import subprocess
import sys


def setting(path, name, required=True):
    match = re.search(r"^set\(" + re.escape(name) + r'\s+"([^\"]*)"\)', path.read_text(), re.MULTILINE)
    if not match:
        if required:
            raise RuntimeError(f"CMake did not record {name}")
        return ""
    return match.group(1)


def first_line(command):
    result = subprocess.run(command, check=True, capture_output=True, text=True)
    return result.stdout.splitlines()[0].strip()


def main():
    preset, expected_system, expected_host, expected_compiler, expected_target = sys.argv[1:]
    binary = pathlib.Path("build") / preset
    compiler_files = list(binary.glob("CMakeFiles/*/CMakeCXXCompiler.cmake"))
    system_files = list(binary.glob("CMakeFiles/*/CMakeSystem.cmake"))
    if len(compiler_files) != 1 or len(system_files) != 1:
        raise RuntimeError("expected one configured C++ toolchain and system")

    compiler_file, system_file = compiler_files[0], system_files[0]
    compiler = setting(compiler_file, "CMAKE_CXX_COMPILER")
    compiler_id = setting(compiler_file, "CMAKE_CXX_COMPILER_ID")
    compiler_version = setting(compiler_file, "CMAKE_CXX_COMPILER_VERSION")
    # GCC and Clang releases can omit this field; their selected compiler reports its target.
    arch_id = setting(compiler_file, "CMAKE_CXX_COMPILER_ARCHITECTURE_ID", required=False)
    pointer_bytes = setting(compiler_file, "CMAKE_CXX_SIZEOF_DATA_PTR")
    system = setting(system_file, "CMAKE_SYSTEM_NAME")
    processor = setting(system_file, "CMAKE_SYSTEM_PROCESSOR")
    host = platform.machine()

    if system != expected_system or host.lower() != expected_host.lower():
        raise RuntimeError("host or configured system differs from the job target")
    if compiler_id != expected_compiler or not compiler_version:
        raise RuntimeError("CMake selected the wrong compiler family or no version")
    if pointer_bytes != "8":
        raise RuntimeError("CMake selected a non-64-bit compiler target")

    if compiler_id == "MSVC":
        target = arch_id
        if target.lower() != expected_target.lower():
            raise RuntimeError("CMake selected the wrong MSVC architecture")
    else:
        target = first_line([compiler, "-dumpmachine"])
        accepted = {expected_target.lower()}
        if expected_target.lower() == "arm64":
            accepted.add("aarch64")
        if not any(target.lower().startswith(prefix + "-") for prefix in accepted):
            raise RuntimeError("selected compiler targets a different architecture")

    ctest = subprocess.run(
        ["ctest", "--test-dir", str(binary), "--show-only=json-v1"],
        check=True,
        capture_output=True,
        text=True,
    )
    names = sorted(test["name"] for test in json.loads(ctest.stdout)["tests"])
    if not names or len(names) != len(set(names)):
        raise RuntimeError("CTest inventory is empty or has duplicate names")

    print("MAPP_TOOLCHAIN " + json.dumps({
        "runner": platform.platform(),
        "host": host,
        "system": system,
        "processor": processor,
        "compiler_id": compiler_id,
        "compiler_version": compiler_version,
        "compiler_executable": pathlib.Path(compiler).name,
        "target": target,
        "pointer_bytes": pointer_bytes,
        "cmake": first_line(["cmake", "--version"]),
        "ninja": first_line(["ninja", "--version"]),
    }, sort_keys=True))
    print("MAPP_TESTS " + json.dumps({"count": len(names), "names": names}, sort_keys=True))


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, KeyError, ValueError, IndexError, OSError, subprocess.CalledProcessError) as error:
        print(f"MAPP evidence check failed: {error}", file=sys.stderr)
        sys.exit(1)
