# Installation and CMake Package

Blue-Bird provides a relocatable CMake package for applications that consume it
as a C library. Installation is disabled by default. Enable it explicitly with
`-DBLUEBIRD_INSTALL=ON` when installing or packaging.

The product and release archive are named **Blue-Bird**. CMake-facing package
identifiers use **BlueBird**: `find_package(BlueBird CONFIG REQUIRED)`, the
`BlueBird::` target namespace, and the `lib/cmake/BlueBird/` package directory.

## Build and install

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBLUEBIRD_INSTALL=ON
cmake --build build --config Release
cmake --install build --prefix "$HOME/.local"
```

The installation contains the public headers under `include/`, the framework
libraries under the platform library directory, and the CMake package under
`lib/cmake/BlueBird/` (the library directory follows `GNUInstallDirs`). Project
README, license, and Markdown/SVG documentation are installed under the
platform documentation directory.

For packaging systems that stage files, either choose a staging prefix:

```bash
cmake -S . -B build -DBLUEBIRD_INSTALL=ON
cmake --build build
cmake --install build --prefix "$PWD/stage"
```

or use `DESTDIR`:

```bash
DESTDIR="$PWD/package-root" cmake --install build --prefix /usr
```

The package is relocatable: `BlueBirdConfig.cmake` loads the exported targets
relative to its own location. No build-tree paths are embedded in the public
include directories.

## Consume from another CMake project

```cmake
cmake_minimum_required(VERSION 3.20)
project(MyApplication C)

find_package(BlueBird CONFIG REQUIRED)

add_executable(my_app main.c)
target_link_libraries(my_app PRIVATE BlueBird::bluebird)
```

Configure with the installation prefix discoverable by CMake:

```bash
cmake -S . -B build -DCMAKE_PREFIX_PATH="$HOME/.local"
cmake --build build
```

The umbrella target links all Blue-Bird modules. Consumers can instead link a
subset using `BlueBird::web`, `BlueBird::persist`, `BlueBird::runtime`,
`BlueBird::security`, `BlueBird::template`, `BlueBird::log`,
`BlueBird::utils`, or `BlueBird::error`.

## Consume directly with GCC or another linker driver

The installation also provides a physical aggregate static archive,
`libbluebird.a`, containing the object files from every Blue-Bird module.
This lets non-CMake consumers link the complete framework without listing
individual Blue-Bird modules:

```bash
gcc code.c -lbluebird -o app
```

The command assumes the installation library directory is in the compiler's
standard search path. Add `-L/path/to/lib` when it is not. Add external
libraries when your application uses the corresponding optional backend or
feature: for example, `-lsqlite3` for SQLite persistence, `-lpq` for PostgreSQL,
and `-lssl -lcrypto` for TLS. These system dependencies are not bundled into
the Blue-Bird archive. `-pthread` may also be needed on platforms where the
thread library is not provided by the C runtime.

The modular archives remain available for consumers that want to link only
selected modules; with static libraries, put source/object files before the
libraries that resolve their symbols.

## Optional build features and dependencies

The package records the features selected when Blue-Bird itself was built.
Its config file finds the corresponding dependencies for consumers:

- Threads (or PThreads4W on Windows)
- SQLite3 when `BB_WITH_SQLITE=ON` (the default)
- PostgreSQL/libpq when `BB_WITH_POSTGRES=ON`
- OpenSSL when `BB_WITH_TLS=ON`

Build without SQLite if the SQLite backend is not needed:

```bash
cmake -S . -B build -DBB_WITH_SQLITE=OFF
```

Optional dependencies must be available both when building Blue-Bird and when
configuring a consuming project if the selected exported targets require them.

## Release archives

With installation enabled, CPack generates `.tar.gz` and `.zip` archives from
the install rules:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTS=OFF   -DBUILD_EXAMPLES=OFF -DBUILD_TOOLS=OFF -DBLUEBIRD_INSTALL=ON
cmake --build build --config Release
cpack --config build/CPackConfig.cmake -C Release
```

The archives contain installable libraries, public headers, CMake package
metadata, license, README, and documentation. They do not contain test or
benchmark executables. The archive name includes the project version, OS, and
architecture. Build a separate archive for each target platform and desired
feature configuration; CPack does not make a binary built on one platform
portable to another.

### Automated GitHub releases

The `Release` GitHub Actions workflow builds and tests Linux, macOS, and
Windows packages, verifies each staged installation with the external package
consumer, and publishes the archives with a `SHA256SUMS.txt` manifest.

A pushed version tag starts the workflow automatically. The tag must match the
`VERSION` in the root `CMakeLists.txt`, using `vMAJOR.MINOR.PATCH` format. A
prerelease suffix is also accepted, for example `v0.3.0-rc.1`; it is published
as a GitHub prerelease and included in the package filename. The workflow can
also be started manually for an existing tag through **Actions → Release → Run
workflow**.

The workflow publishes only after all three platform jobs succeed. The
checksum manifest is generated and verified before the release is published.

## Verify a staged package

The repository includes a minimal consumer project in
`tests/package-consumer/`. After staging an install, configure it against that
prefix:

```bash
cmake --install build --prefix "$PWD/stage"
cmake -S tests/package-consumer -B consumer-build   -DCMAKE_PREFIX_PATH="$PWD/stage"
cmake --build consumer-build
```

This checks that `find_package(BlueBird CONFIG REQUIRED)`, the exported umbrella
target, public include paths, and transitive link requirements are usable from
outside the Blue-Bird build tree.
