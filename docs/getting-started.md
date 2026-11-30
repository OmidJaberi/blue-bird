# Getting Started

This guide walks through building and running your first Blue-Bird application.

---

# Requirements

- C11 compatible compiler
- CMake 3.20+
- SQLite3 (optional: configure with `-DBB_WITH_SQLITE=OFF` to build without it)
- OpenSSL (optional, for HTTPS/WSS support)

---

# Building Blue-Bird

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

To also enable HTTPS/WSS support (requires OpenSSL):

```bash
cmake .. -DBB_WITH_TLS=ON
make
```

To also build the runtime benchmark (off by default; use a Release build for
meaningful numbers):

```bash
cmake .. -DCMAKE_BUILD_TYPE=Release -DBB_BUILD_BENCHMARKS=ON
make bb_runtime_fd_bench
```

See [Runtime Benchmarks](runtime/benchmarks.md).

---

# Minimal HTTP Server

```c
#include <blue-bird/runtime/runtime.h>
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

# Running Examples

Example applications are located in:

```txt
examples/
```

After building, run binaries from the build directory.

---

# Next Steps

- Read the [Architecture Guide](architecture.md)
- Learn about [Routing](web/routing.md)
- Learn about [Middleware](web/middleware.md)
- Learn about [TLS, HTTPS & WSS](web/tls.md)
- Explore the [Persistence System](persist/overview.md)