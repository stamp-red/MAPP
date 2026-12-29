# Headless build

The reference toolchain pins for local reproduction are CMake and CTest 4.0.1, Ninja 1.12.1, clang-format 19.1.5, and either Visual Studio 2022 MSVC 19.44 or GCC 14.2.0. CMake accepts compatible installations from 3.25 onward. The Linux PR runner also exercises the system GCC and tools in its runner image. There are no downloaded library dependencies.

From a shell configured for the chosen compiler, run `cmake --workflow --preset check-core`. This configures, builds and tests the static library and command-line client with C++20 and no Qt. Use a fresh build directory when changing compilers. Run `clang-format --dry-run --Werror` on the C++ files you change.

The project library uses SQLite from the Windows 10 or later SDK with MSVC. Other compilers require system SQLite headers and libraries (for example `libsqlite3-dev` on Ubuntu). CMake downloads nothing.

Run `build/core-debug/mapp profile describe lines-v1` to see the profile. [Compare the two delivery files](lines-v1.md#compare-files) and check the [fixture answers](../fixtures/lines-v1/README.md).
