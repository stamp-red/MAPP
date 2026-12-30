# Build the command-line tools

The headless build needs a C++20 compiler, CMake 3.25 or newer (including CTest), Ninja, Git and Python 3.9 or newer for the standard-library proxy fixture test. It uses no Qt or downloaded packages. For exact reference versions, see [the toolchain](../toolchain.md).

## Prepare a terminal

| Platform | Setup | Check the compiler |
| --- | --- | --- |
| Windows x64 | Install Visual Studio 2022 with Desktop development with C++, the Windows SDK and C++ CMake tools. Open **Developer PowerShell for VS 2022** targeting x64. Ensure Ninja, CMake and Python 3.9+ are on PATH. | `cl` |
| Linux x64 | Use a recent GCC with its C++ standard library. On Ubuntu install `build-essential cmake ninja-build git libsqlite3-dev python3` and verify the CMake version. | `g++ --version` |
| macOS 26 arm64 | Install Xcode 26.3 or a newer compatible Xcode, CMake, Ninja and Python 3.9+. Select that Xcode with `DEVELOPER_DIR` before configuring; use its SDK SQLite headers and library. The [cross-platform CI](../toolchain.md#cross-platform-core-ci) exercises AppleClang on a native arm64 runner with a macOS 26 deployment target. | `xcrun --find clang++` |

Check `cmake --version`, `ninja --version` and `python3 --version` in that same shell (use `python --version` on Windows). Ensure CMake can find that Python interpreter. If CMake finds a different compiler than expected, select the desired compiler in a fresh checkout before configuring. On Linux use `export CXX=g++`. On Windows use `$env:CXX = 'cl'` in Developer PowerShell.

## Build and test

Start with a clean copy. If you already have one, skip the first two commands.

```sh
git clone https://github.com/stamp-red/MAPP.git
cd MAPP
cmake --workflow --preset check-core
```

The last command configures the build, compiles the library and executables, and runs CTest. Look for `100% tests passed`. All build products stay in `build/core-debug/`. To repeat one test, run `ctest --test-dir build/core-debug -R describe --output-on-failure`. The `proxy_fixture` test uses only loopback addresses and synthetic data; see the [fixture contract](../../fixtures/proxy-v1/README.md).

Run `./build/core-debug/mapp profile describe lines-v1` (or `.\build\core-debug\mapp.exe profile describe lines-v1` on Windows). The output should identify Lines v1 and explain LF and CRLF. This command describes a profile. It does not read your files.

## Add a tiny example

Use [the line fixtures](../../fixtures/lines-v1/README.md) as a template. For example, DUPLICATE reuses `express.txt` on the right, so only one new file is needed on the left.

1. Choose a unique case name and write invented UTF-8 data under `fixtures/lines-v1/`. For DUPLICATE, `duplicate.txt` contains two lines reading `express`. Save each with LF and omit the BOM.
2. Count the occurrences from 1. The single right line can match either left line. Retaining both would reuse the right line. Record both optimal lists, retained count and expected result in the fixture table.
3. Check the original bytes with `Format-Hex fixtures/lines-v1/duplicate.txt` on Windows or `od -An -tx1 fixtures/lines-v1/duplicate.txt` on Linux and macOS. Expect two copies of `65 78 70 72 65 73 73 0a`.
4. Run the core workflow and `git diff --check`. A new text file alone does not register a CTest test. Include the hand calculation in review and register it with the relevant test program when available.
