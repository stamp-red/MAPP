# Proxy listener dependency: Boost.Asio 1.93 headers

**Status — used by the MAP-177 listener.** MAP-038 still owns the installed-artifact inventory
and distribution review.

`mapp_proxy` consumes this dependency privately through the
`mapp_boost_asio` CMake INTERFACE target. Its public listener API should not
expose Boost types. The dependency supplies the asynchronous TCP event loop for
listener ownership and cancellation. HTTP parsing, TLS termination and HTTP/2
are outside this subset and have separate implementation gates.

## Pin and provenance

- Version: `boost-1.93.0` tag for each of the 12 modules in
  [`MANIFEST.txt`](../../third_party/boost-1.93/MANIFEST.txt). That file records
  each tag commit ID and the SHA-256 of its checked-in source archive.
- Upstream: `https://github.com/boostorg/<module>/archive/refs/tags/boost-1.93.0.tar.gz`
  for each module named in the manifest. The exact archive bytes, not a moving
  tag lookup during configuration, are the build input.
- Modules: Asio, Align, Assert, Compat, Config, Core, Mp11, Predef, System,
  ThrowException, Variant2 and WinAPI. The archives total 4,279,091 bytes;
  extraction currently uses about 38 MiB in the build tree.
- License: Boost Software License 1.0 (`BSL-1.0`). The repository carries the
  [license text](../../third_party/boost-1.93/LICENSE_1_0.txt) alongside the
  archives. Preserve the upstream copyright notices and license text in source
  distributions. Review actual binary and source package contents under
  MAP-038 before release.
- Update owner: @Denoax for the proxy implementation, until a maintainer
  explicitly reassigns the dependency. An update must replace all module pins,
  recheck licenses and transitive headers, run a clean offline build on the
  supported toolchains, and repeat the listener lifecycle tests.

The root CMake file can include `cmake/BoostAsio.cmake`, call
`mapp_add_boost_asio_headers()`, and link `mapp_boost_asio` privately to
`mapp_proxy`. The module verifies every archive hash and the exact module set
before extracting source to the build directory. It downloads nothing and
does not execute an archive script. A mismatched or missing archive fails
configuration. A hash stamp permits reuse of an unchanged extraction.

## Verification and limits

The local CMake probe under the private dependency preparation area configured
from a clean build directory, compiled a C++20 `boost::asio::io_context` TCP
loopback bind/listen program with GCC 16.2, and ran it successfully. This host
has no `/usr/include/boost/asio.hpp`; the probe used the 12 vendored include
directories. All 12 archive SHA-256 values matched the manifest, and archive
entries stayed under their expected module root without links or parent-path
components. The integrated MAP-177 Linux headless build and Clang sanitizer
workflow each passed 26 CTests locally. PR #257 also passed the native Windows
MSVC checks. The local macOS 27.3.1 arm64 build with AppleClang 21 passed all
26 CTests, including listener lifecycle and emergency cancellation. Refer to
[PR #257](https://github.com/stamp-red/MAPP/pull/257) for final commit-specific
platform results.

Vendoring only Asio while defining `BOOST_ASIO_STANDALONE` did not compile:
Asio 1.93 still includes `boost/system/error_code.hpp` in this path. The 12
module header closure compiled the listener probe. This record does not select
a package manager or change the open dependency decision in
[ADR 003](../decisions/README.md#003--dependencies).
