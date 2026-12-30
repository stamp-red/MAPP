# Early design decisions

These records distinguish what the current build enforces from what the team still needs to decide. Link a superseding record if a decision changes. The [roadmap](../../ROADMAP.md#architecture) describes the proposed product layout.

## 001 · C++20 and the headless build

**Implemented** in [MAP-004](https://github.com/stamp-red/MAPP/pull/191).

The command-line tools and libraries use standard C++20 without compiler extensions. CMake configures targets and CTest runs the checks. The [core preset](../../CMakePresets.json) uses Ninja and builds without a GUI toolkit. A developer can reproduce a comparison issue from a public input on a machine without Qt.

Keep the supported compiler versions and formatting baseline in the [toolchain guide](../toolchain.md). Revisit the language level when an identified feature warrants it and each supported compiler passes the same public tests. A desktop-only dependency must never become necessary to build the CLI.

## 002 · Values and library ownership

**Implemented** for `mapp_model`, `mapp_compare` and `mapp`. **Proposed** for the remaining targets.

| Boundary | Owns | Evidence for review |
| --- | --- | --- |
| [Comparison](../../libs/compare/include/mapp/lines.hpp) | Equality of input line values and, later, exact alignment | The same input bytes and profile yield the same result without a filesystem or event loop. |
| [CLI](../../apps/cli/main.cpp) | Command parsing, terminal rendering and process exit | Check output and error status independently of presentation in the desktop app. |
| [Model](../../libs/model/include/mapp/result.hpp) | Input identity, source spans and versioned results in standard C++ values | Round-trip a repeated line and an empty input without losing their meaning. |
| Project storage | Durable data, migrations and the lifetime of project work | Closing a project leaves no pending update that can change another project. |
| Desktop | Widgets, view state and conversion from source positions to display coordinates | Compare canonical outputs with the CLI and check keyboard access on every platform. |

Pass borrowed views only across synchronous calls. Work that can outlive a call owns its data or holds a shared immutable snapshot. The interface should return data, completion state and any limitations separately so each client can explain the same result.

**Open** · Qt 6 Widgets and SQLite are candidates. Check keyboard navigation, assistive technology, memory use, migration recovery and package terms before choosing them. Keep Qt types inside the desktop client and database handles inside storage.

## 003 · Dependencies

**Current baseline** · A C++ standard library is sufficient for the headless targets. The configure step does not fetch packages.

For a proposed library, record the consuming target, exact version or revision, upstream location, license, redistribution requirements, update owner and the test that demonstrates its value. Keep the dependency private to that target where possible. Verify a clean build using the declared inputs, and review artifact contents and license notices before shipping. The public build must never require private manuscripts or proprietary examples.

**Open** · The package manager, lockfile format and distributed GUI components need a maintainer decision. Evaluate an update and rollback on each supported toolchain before selecting a package manager. Track distribution review in [MAP-038](https://github.com/stamp-red/MAPP/issues/40).

## 004 · Public evidence for comparison claims

**Adopted for Lines v1** · Use the [profile definition](../lines-v1.md) and [hand-checked examples](../../fixtures/lines-v1/README.md) as the shared contract. For each new case publish the exact bytes or a reproducible generator, expected observations, assumptions and a hand calculation. Keep private data out of the evidence.

An independent C++ reference program should enumerate tiny examples using only the standard library. It can share the input files and the written specification with the production code. It must not link the production comparison library or call its matching or parsing functions. Compare complete sets of optimal pairings before relying on one tie choice. When results differ, preserve a minimal example and investigate both implementations.

The [independent enumerator](../../fixtures/lines-v1/README.md#run-the-reference) checks the hand calculations and supplies the [binary corpus](../lines-v1.md#checking-the-exact-engine) for the engine tests. Report only the examples actually examined. Record the build, platform and corpus for each published measurement.

## 005 · Proxy network and service boundary

**Design contract in MAP-175** · The [proxy architecture](../proxy-architecture.md) defines listener and exchange lifecycles, project ownership, capture events, client authorization, the Linux service boundary and a protocol support matrix. It selects maintained transport libraries and names the local fixture checks required before any live support claim. The current build has no proxy listener or service.
