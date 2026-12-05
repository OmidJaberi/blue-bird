# Blue-Bird

[![CI](https://github.com/OmidJaberi/blue-bird/actions/workflows/cmake-multi-platform.yml/badge.svg)](https://github.com/OmidJaberi/blue-bird/actions/workflows/cmake-multi-platform.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
![C11](https://img.shields.io/badge/C-C11-blue)
![CMake](https://img.shields.io/badge/CMake-3.20+-brightgreen)

**A modular backend and web framework in C.**

## Overview

Blue-Bird is a modular framework for building backend applications and web services in C.

![Blue-Bird Architecture](docs/assets/blue-bird_architecture.svg)

The project focuses on:

- explicit architecture
- modular design
- low overhead
- composable infrastructure
- minimal dependencies

---

# Example: Minimal HTTP Server

```c
#include <blue-bird/web/server.h>

bb_error_t root_handler(bb_request_t *req, bb_response_t *res)
{
    bb_response_set_header(res, "Content-Type", "text/plain");
    bb_response_set_body(res, "Hello, Blue-Bird :)");
    return BB_SUCCESS();
}

int main(void)
{
    bb_server_t *server = bb_server_create(8080);

    bb_server_add_route(server, "GET", "/", root_handler);
    
    bb_server_start(server);
    bb_runtime_run_default();
    return 0;
}
```

---

# Example: JSON DSL

```c
bb_json_t *obj = BB_JSON(
    OBJ(
        KEY("name", TEXTV("Bob")),
        KEY("age", INTV(24)),
        KEY("active", BOOLV(true))
    )
);
```

---

# Examples

For examples, checkout [here](examples/README.md). Currently the following examples are available:
| Example | What it adds | Modules used |
|---|---|---|
| [`hello`](examples/hello/README.md) | Routing, request/response basics | `web` |
| [`async_sample`](examples/async_sample/README.md) | The event loop underneath everything else (no HTTP) | `runtime` |
| [`todo`](examples/todo/README.md) | Persistence (repos on SQLite, JSON or PostgreSQL), templating, middleware | `web`, `persist`, `template`, `log` |
| [`schema_api`](examples/schema_api/README.md) | Schemas as data: one set of handlers serves a REST API for any schema (validation, filtering, sorting, paging) | `web`, `persist` |
| [`chat`](examples/chat/README.md) | Auth/sessions, websockets, a real frontend | `web`, `persist`, `security`, `log` |

---

# Features

Rather than being just an HTTP server library, Blue-Bird provides a growing ecosystem of backend infrastructure components including:

## Async Runtime

![Runtime](docs/assets/runtime_architecture.svg)

- cooperative task scheduling
- event loop execution
- file descriptor readiness watching
- timer scheduling
- one-shot timeouts and periodic intervals
- one-shot and persistent event watchers
- nonblocking transport integration

## Web Framework

![Web](docs/assets/web_architecture.svg)

- Server supporting HTTP + Websockets
- Optional TLS support: HTTPS and WSS (build with `-DBB_WITH_TLS=ON`, requires OpenSSL)
- HTTP client
- Websocket client
- Request/response abstractions
- Routing system
- Middleware pipeline
- Built-in server metrics with an opt-in Prometheus endpoint (see [docs/web/metrics.md](docs/web/metrics.md))
- Modular handler architecture
- Async Request handling

## Persistence

![Object Persist](docs/assets/object-persist.svg)

- Key-value persistence
- Schema-driven object persistence
- Repository APIs
- Query/criteria API (SQL pushdown where the backend supports it, in-memory fallback otherwise)
- File backend
- JSON backend
- SQLite backend (on by default; build with `-DBB_WITH_SQLITE=OFF` to drop the SQLite dependency)
- Optional PostgreSQL backend (build with `-DBB_WITH_POSTGRES=ON`, requires libpq; see [docs/persist/postgres.md](docs/persist/postgres.md))

## Templating

- variable interpolation
- nested lookup
- sections (loops)
- conditionals
- comments
- escaped delimiters

## Security

- Password hashing and verification
- Session management
- Authentication helpers
- Configurable session expiration
- Storage-agnostic authentication APIs
- Extensible security architecture

## Utilities

- Full JSON parser and serializer
- UUID utilities
- Time utilities
- Encoding and Hash utilities
- Static Assets utilities
- Platform specific abstractions
- Configuration helpers

## Infrastructure

- Logging system
- Error handling APIs
- Modular architecture
- CMake-based build system
- Unit and integration tests
- Example applications

## Developer Tools

- `bb-codegen`: generates Persist schemas from a JSON manifest (struct + field metadata), instead of hand-written `offsetof()` bookkeeping
- Built around a `kind`-dispatched manifest format so new generators (routes, policies, etc.) can register without touching the core tool
- See [docs/tools/codegen.md](docs/tools/codegen.md)
- `bb-migrate`: versioned SQL schema migrations with a ledger table, safe forward upgrades (`status` / `up`), drift detection (`verify`), and generating migrations from `persist.schema` changes (`generate`); SQLite and (optionally) PostgreSQL, driver-based so other databases can follow
- See [docs/tools/migrate.md](docs/tools/migrate.md)

---

# Repository Structure

```txt
blue-bird/
├── modules/
│   ├── web/        # HTTP server/client, routing, middleware, websockets
│   ├── persist/    # Key-value + object-model persistence
│   ├── template/   # Lightweight templating system
│   ├── runtime/    # Async event-driven execution system
│   ├── security/   # Authentication, passwords, sessions
│   ├── utils/      # JSON, UUID, time, encoding, config
│   ├── log/        # Logging infrastructure
│   └── error/      # Error handling primitives
│
├── tools/
│   ├── codegen/    # bb-codegen: manifest-driven code generation (Persist schemas today)
│   └── migrate/    # bb-migrate: versioned schema migrations (SQLite, PostgreSQL)
│
├── examples/       # Example applications
├── tests/          # Unit and integration testing infrastructure
├── CMakeLists.txt
└── README.md
```

---

# Build

## Requirements

- C11 compatible compiler
- CMake 3.20+
- SQLite3 (for the SQLite persistence backend and `bb-migrate`'s SQLite driver; optional, configure with `-DBB_WITH_SQLITE=OFF` to build without it)
- libpq (optional, for PostgreSQL persistence backend)
- OpenSSL (optional, for HTTPS/WSS support)

## Build Instructions

```bash
mkdir build
cd build
cmake ..
make
```

This builds:

- framework modules
- examples
- tests

## Install and consume with CMake

Installation rules are opt-in and disabled by default. Configure with `-DBLUEBIRD_INSTALL=ON` before building if you intend to install Blue-Bird:

```bash
cmake --install build --prefix "$HOME/.local"
```

A downstream CMake project can use `find_package(BlueBird CONFIG REQUIRED)` and
link `BlueBird::bluebird`. The installation also includes `libbluebird.a` for
direct GCC/linker use (`gcc code.c -lbluebird -o app`). For details, staged installs, module
targets, and release archives, see [Installation & CMake Package](docs/installation.md).

To also enable HTTPS/WSS support:

```bash
cmake .. -DBB_WITH_TLS=ON
make
```

See [docs/web/tls.md](docs/web/tls.md) for details.

---

# Running Tests

```bash
ctest
```

Or run test binaries directly from the generated `build/tests/` directory.

## Benchmarks

The runtime's descriptor bookkeeping has a benchmark that CI runs on Linux and
macOS and fails if per-operation cost starts to grow with the number of
connections. It is off by default and meant for a Release build:

```bash
cmake -B build-rel -DCMAKE_BUILD_TYPE=Release -DBB_BUILD_BENCHMARKS=ON
cmake --build build-rel --target bb_runtime_fd_bench
build-rel/bench/bb_runtime_fd_bench --check
```

See [docs/runtime/benchmarks.md](docs/runtime/benchmarks.md).

For the complete overview of runtime benchmarks, HTTP load tests, WebSocket
conformance checks, and memory diagnostics, see
[Performance & Load Testing](docs/performance.md).

---

# Design Philosophy

Blue-Bird is designed for developers who want lower-level control and transparency without sacrificing structure and maintainability.

Blue-Bird emphasizes:

- explicit over magical
- modular over monolithic
- composable over tightly coupled
- infrastructure-first design
- low-level transparency
- backend-focused architecture

The project aims to provide a clean and understandable backend framework ecosystem in C while remaining lightweight and extensible.

---

## Why C

C forces every abstraction to be explicit — there's no framework magic hiding
allocation, control flow, or lifetime behind the scenes. Blue-Bird is built in
C because that transparency is the point: every module's behavior should be
traceable and predictable, and every dependency should be a deliberate choice,
not a transitive one. Practically, it also means no runtime to bundle, no GC
pauses, and portability to anywhere a C compiler runs — embedded targets,
older systems, constrained environments included.

---

# Current Status

Blue-Bird is currently under active development.

The framework already includes:

- Async Runtime
- working HTTP infrastructure
- working Websockets infrastructure
- optional TLS support (HTTPS, WSS)
- authentication and session management
- persistence systems
- templating
- JSON utilities
- repository abstractions
- examples and tests

However, APIs may still evolve as the architecture matures.

---

# Contributing

Contributions, issue reports, ideas, and discussions are welcome.

---

# License

Blue-Bird is licensed under the MIT License.

See [LICENSE](LICENSE) for details.
