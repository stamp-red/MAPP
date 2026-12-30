# Headless build

The reference toolchain pins for local reproduction are CMake and CTest 4.0.1, Ninja 1.12.1, clang-format 19.1.5, and either Visual Studio 2022 MSVC 19.44 or GCC 14.2.0. CMake accepts compatible installations from 3.25 onward. The Linux PR runner also exercises the system GCC and tools in its runner image. The headless test suite requires Python 3.9 or newer for its standard-library proxy fixture. The proxy certificate library builds [SHA-256-pinned OpenSSL 3.5.10](dependencies/proxy-openssl.md) from source.

From a shell configured for the chosen compiler, run `cmake --workflow --preset check-core`. This configures, builds and tests the static library and command-line client with C++20 and no Qt. Use a fresh build directory when changing compilers. Run `clang-format --dry-run --Werror` on the C++ files you change.

The project library uses SQLite from the Windows 10 or later SDK with MSVC. Other compilers require system SQLite headers and libraries (for example `libsqlite3-dev` on Ubuntu). CMake configuration downloads nothing; the build downloads the pinned OpenSSL archive only when its verified local cache is absent. Perl and a native Make tool are required for that source build.

## Cross-platform core CI

The pull request workflow builds the same `check-core` preset from a fresh directory in three named jobs: Linux x64 with GCC on `ubuntu-24.04`, Windows x64 with MSVC on `windows-2025`, and macOS 26 arm64 with AppleClang on `macos-26`. Each job checks its host and CMake-selected compiler family and target, runs the complete headless CTest suite, and prints the actual CMake and Ninja versions and a nonzero test-name inventory. The Windows job discovers the installed Visual Studio and initializes its x64 developer shell before configuring. The current hosted `windows-2025` image has Visual Studio 2026; local VS 2022 is still a supported reference toolchain. The macOS job selects Xcode 26.3 and a macOS 26 deployment target before configuring; the current importer uses floating `std::from_chars`, which that standard library makes available for macOS 26. Linux checks for system SQLite development files; macOS checks the selected SDK's SQLite files; Windows uses the SDK's `winsqlite3`.

The existing roadmap, agent, whitespace and Linux Clang sanitizer checks remain separate. The final required **MAPP checks** job succeeds only if all five preceding jobs succeed. A failed, canceled or skipped platform job therefore fails the gate. The workflow uses read-only repository permissions, a pinned checkout and no persisted checkout credentials. It never builds Qt. For the live platform evidence, compare the `MAPP_TESTS` name lists from each job; a label or a compiler on PATH alone is not proof of the compiler CMake actually selected. [Contributor setup](guides/quickstart.md) reproduces the same local preset.

Run `build/core-debug/mapp profile describe lines-v1` to see the profile. [Compare the two delivery files](lines-v1.md#compare-files) and check the [fixture answers](../fixtures/lines-v1/README.md).

The `proxy_fixture` CTest runs a synthetic loopback HTTP and HTTPS origin and client without an external network service. Use `ctest --preset core-debug -R '^proxy_fixture$' --output-on-failure` to repeat it after building. Its [fixture contract](../fixtures/proxy-v1/README.md) describes the exact received bytes and cleanup checks. This fixture alone does not exercise a MAPP proxy listener. The separate `proxy_e2e_http` CTest links the product listener and checks HTTP forwarding and opaque CONNECT; it does not establish HTTPS interception or saved live history.

## Linux Clang sanitizers

On Linux with Clang, its compiler-rt sanitizer runtimes, CMake and Ninja, run `cmake --workflow --preset check-sanitizers`. The pull request job **Clang ASan and UBSan** uses the same command on Ubuntu 24.04 and logs the architecture and Clang version. The default `check-core` build stays independent.

The debug build in `build/core-sanitizers/` instruments the C++ libraries, CLI, reference and test programs. The Python fixture also runs in this preset but is not sanitizer-instrumented. AddressSanitizer and UndefinedBehaviorSanitizer abort on errors so a finding cannot pass as an expected error exit. To repeat the parser and cancellation cases after building, run `ctest --preset core-sanitizers -R '^(input|limits)$' -V`.

The workflow runs the full headless CTest suite without a name filter. The `input` test reads binary fixtures and the `limits` test cancels a comparison after an earlier success. Project close and migration tests do not exist yet. Register them with `add_test` in the headless build when those features land so both presets run them.
