# Installed workspace smoke test

Check the installed executable on a host with Qt 6.5 or later, Widgets and Qt Test. Use the [native toolchain](../toolchain.md), a writable build directory and a temporary, empty install prefix. The Desktop component installs just the executable. Install the Qt development runtime and its platform plugin on the test host. If CMake cannot find Qt, set CMAKE_PREFIX_PATH to the matching Qt kit. The optional smoke build links Qt Test. Normal builds omit the harness.

## Build and install

Run these commands from the repository root in a developer shell. Use a fresh build directory per compiler and keep matching Qt libraries on the runtime search path.

```sh
cmake -S . -B build/ui -G Ninja -DMAPP_DESKTOP=ON -DMAPP_DESKTOP_SMOKE=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/ui --target mapp_desktop
cmake --install build/ui --component Desktop --prefix build/installed
```

Run from the same directory. Check for exit code 0 and a JSON line with `passed` set to true and the expected platform. A missing Qt library, missing plugin, timeout, nonzero exit or missing report fails the check. Keep the report with the commit ID. Record the display type separately, including any virtual display or emulation.

| Host | Launch | Expected platform |
| --- | --- | --- |
| macOS with an active desktop | `QT_QPA_PLATFORM=cocoa build/installed/bin/mapp_desktop --smoke` | cocoa |
| Linux with X11 or Xvfb | `xvfb-run -a env QT_QPA_PLATFORM=xcb build/installed/bin/mapp_desktop --smoke` | xcb |
| Windows x64, MSVC developer PowerShell with the matching Qt bin directory on PATH | `$env:QT_QPA_PLATFORM='windows'` followed by `build\installed\bin\mapp_desktop.exe --smoke` | windows |

On Windows, run from a signed-in graphical session and check `$LASTEXITCODE`. If Qt is deployed beside the executable, include Qt Test and the windows platform plugin. For a separate headless check use the offscreen plugin and record that run separately.

The command opens two successive workspaces using temporary settings and a temporary database. It opens the built-in delivery example, commits those two synthetic rows through the project library, selects A and B, verifies the ordered-lines deletion and switches to the distinct-values agreement. It closes the project, recreates the window and preferences, and checks the restored project identity, revision, row count, selected row and agreement. It accepts no project path. The temporary directory is discarded on exit.

## Evidence

| Host and display | Compiler | CMake | Qt | Installed smoke |
| --- | --- | --- | --- | --- |
| macOS 27.3.1 arm64, Cocoa | AppleClang 21.0.0.21000401 | 4.5.1 | 6.12.0 | Passed |
| Ubuntu 26.04.1 LTS x86_64, OrbStack on arm64 with Xvfb and xcb | GCC 15.2.0 | 4.2.3 | 6.10.2 | Passed on the smoke changes over `aec5052` before integration |
| Windows x64 | MSVC target | Unmeasured | Unmeasured | Missing a Windows desktop runner |

The integrated workspace was rerun on macOS with Cocoa and offscreen. The Linux result covers the same smoke harness on the earlier workspace. The hosted Windows core job has no Qt dependency and supplies no Windows GUI evidence. Packaging, clean-machine dependency deployment and native display scaling need their own checks.

## Keyboard and assistive technology

- **Automated keyboard** — Build `test_desktop` and run `build/ui/apps/desktop/test_desktop keyboard`. The macOS Qt offscreen test passed at scale factors 1 and 2. This covers command search, A/B selection, filtering, comparison and returning to History.
- **Physical keyboard** — Pending on all three systems. Follow the [delivery walkthrough](../desktop.md#walk-through-a-delivery-change) with the pointer idle. Record the OS, keyboard layout, tab order, visible focus, selected row and focus after returning to History.
- **Assistive technology** — Pending on all three systems. Repeat with VoiceOver, Orca or Narrator. Record the reader version and announced source, selected row, comparison profile, changed result and restored position. Keep a separate outcome for each reader.
