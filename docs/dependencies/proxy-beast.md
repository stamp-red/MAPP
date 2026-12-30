# Proxy HTTP dependency: Boost.Beast 1.93 headers

MAP-178 uses Boost.Beast's maintained HTTP/1.1 parser and serializer through
the private `mapp_boost_beast` CMake INTERFACE target. The public `mapp_proxy`
API must not expose Boost types. This dependency does not itself implement
client authorization, destination policy, forwarding, TLS, or live history.

## Pin and offline build

- The 17 additional modules in
  [`BEAST_MANIFEST.txt`](../../third_party/boost-1.93/BEAST_MANIFEST.txt) are
  tagged `boost-1.93.0`. Each line pins the module tag commit and checked-in
  archive SHA-256. The archives total 6,299,967 bytes.
- The archives are the source input; CMake downloads nothing. The helper
  verifies their exact set and digests, extracts into the build directory, and
  reuses an extraction only while its digest stamp matches.
- Upstream source for a module is
  `https://github.com/boostorg/<module>/archive/refs/tags/boost-1.93.0.tar.gz`.
  The upstream [Beast library page](https://www.boost.org/library/latest/beast/)
  describes its HTTP and WebSocket role. The pinned Beast archive is
  `8fb9ff792815be3f4ea58d50169729e9a83abc9e44797918b3ff6d577e0a870f`.
- License: Boost Software License 1.0. The repository carries the license in
  [`LICENSE_1_0.txt`](../../third_party/boost-1.93/LICENSE_1_0.txt). Preserve
  upstream copyright notices and this license in source distributions;
  installed-artifact review remains a separate release gate.

`include(cmake/BoostBeast.cmake)` followed by
`mapp_add_boost_beast_headers()` creates `mapp_boost_beast`, which inherits the
existing pinned `mapp_boost_asio` target. Link it privately to the HTTP
implementation. The helper verifies each archive before extracting it.

## Verification scope

A clean local CMake/Ninja probe compiled with GCC 16.2 using only the vendored
Boost include paths, parsed an HTTP/1.1 request, constructed a response
serializer, and ran successfully. The source archives were checked for expected
module roots, regular files/directories only, and no parent-path components.
Native Windows MSVC compilation and the actual MAPP HTTP tests require the
PR's Windows CI; this local probe is not Windows evidence or forwarding proof.
