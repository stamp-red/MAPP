# Proxy certificate dependency: OpenSSL 3.5.10

MAP-180 builds the established OpenSSL 3.5.10 release for local CA and leaf
certificate operations. The [official release archive](https://www.openssl-library.org/source/)
is `openssl-3.5.10.tar.gz`; its official
[SHA-256 file](https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz.sha256)
gives `809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03`.
OpenSSL 3.0 and later use Apache License 2.0, included as `LICENSE.txt` in
the source archive.

`cmake/OpenSSL.cmake` uses CMake `ExternalProject` and verifies that SHA-256
before extraction. Configuration never contacts the network. The build
downloads the archive from the official release when it is absent, then builds
static `libcrypto` and `libssl` from those verified sources. The archive is
cached at `build/_vendor/openssl-downloads/openssl-3.5.10.tar.gz`. Supplying
that exact file in advance makes the build independent of network access;
a wrong digest fails before compilation. Build products stay under the preset's
build directory and are not committed.

The source build uses `no-apps no-docs no-shared no-asm no-makedepend`. It needs
Perl and a native Make tool (`make` on Unix, `nmake` from the x64 MSVC developer
shell on Windows). The CMake targets `OpenSSL::Crypto` and `OpenSSL::SSL` carry
the platform link libraries required by static OpenSSL. `mapp_proxy` exposes
the OpenSSL headers publicly because its CA API accepts `SSL_CTX*`.

This build does not use or claim a validated FIPS provider. Installed-artifact
license and dependency packaging are separate release work.
