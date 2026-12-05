# Performance & Load Testing

Blue-Bird has several complementary checks for runtime scaling, HTTP server
behaviour under load, resource cleanup, and WebSocket protocol conformance.
They serve different purposes: none of the throughput-oriented runs is treated
as an absolute performance score in CI.

## Test suites at a glance

| Suite | What it exercises | Main purpose | CI |
|---|---|---|---|
| Runtime descriptor benchmark | Watcher registration, sparse event dispatch, re-arming, cancellation | Detect scaling regressions as the number of watched descriptors grows | On pushes and pull requests, Linux/epoll and macOS/kqueue |
| HTTP load test (`wrk`) | Repeated HTTP requests and connection open/close | Check response correctness, server health, metrics consistency, and resource cleanup | Release and ASan/UBSan on pushes and pull requests |
| WebSocket Autobahn suite | WebSocket protocol behaviour against the Autobahn Testsuite | Prevent regressions relative to the project's accepted conformance baseline | CI |
| Valgrind under load | HTTP load while the server runs under Valgrind | Additional memory and resource diagnostics | Nightly and on demand |

The CI checks deliberately focus on correctness, scaling, and resource safety.
They do **not** enforce a fixed requests-per-second target: shared CI runners
are too variable for a meaningful absolute throughput threshold.

## Runtime descriptor benchmark

The runtime microbenchmark is `bb_runtime_fd_bench`, implemented in
`modules/runtime/bench/fd_lookup_bench.c`. It creates connected socket pairs
and measures descriptor registration, sparse readiness dispatch, re-arming,
and cancellation at increasing descriptor counts. It also reports the
all-descriptors-ready dispatch case, which is informational rather than gated.

Build and run it locally (POSIX systems only):

```bash
cmake -B build-rel -S . \\
  -DCMAKE_BUILD_TYPE=Release \\
  -DBB_BUILD_BENCHMARKS=ON
cmake --build build-rel --target bb_runtime_fd_bench

# Print the measurements at the default descriptor counts.
build-rel/bench/bb_runtime_fd_bench

# Run the CI scaling check.
build-rel/bench/bb_runtime_fd_bench --check
```

The scaling check compares per-operation costs at small and large descriptor
counts on the same machine. It fails if a gated operation grows beyond the
configured ratio (default `5x`); it does not compare absolute timings. The
benchmark may report `SKIP` when the process cannot obtain enough file
descriptors for a meaningful comparison.

For the measured operations, scaling rationale, CTest integration, CI
artifacts, and troubleshooting, see
[Runtime Benchmarks](runtime/benchmarks.md).

## HTTP load test

The HTTP load harness uses `tests/load/bb-loadtest-server` and `wrk`. The
server exposes a fixed `GET /` endpoint and `/metrics`; the harness sends
requests, then cross-checks `wrk` results against the server's Prometheus
metrics. It also checks for socket errors, non-success responses, crashes,
connections that fail to drain, and file descriptors that remain open after
the run (where `/proc` is available).

Build and run it locally:

```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build --target bb-loadtest-server
tests/load/run_wrk.sh
```

The script requires `wrk` and `curl`. Its defaults are a 10-second run with
two worker threads and 64 connections. Configure a longer or larger run with
environment variables, for example:

```bash
BB_WRK_DURATION=30s BB_WRK_THREADS=4 BB_WRK_CONNECTIONS=128 \\
  tests/load/run_wrk.sh
```

Results are written to `build/load-results/` (`wrk.txt`, metrics snapshots,
the server log, and `summary.md`). The harness does not fail on a requests/sec
threshold.

CI runs the load test in both a Release build and a Debug build with
AddressSanitizer and UndefinedBehaviorSanitizer enabled. To reproduce the
sanitizer run locally:

```bash
cmake -B build-asan -S . \\
  -DCMAKE_BUILD_TYPE=Debug \\
  -DBB_ENABLE_SANITIZERS=ON
cmake --build build-asan --target bb-loadtest-server
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \\
UBSAN_OPTIONS=halt_on_error=1 \\
  tests/load/run_wrk.sh build-asan/tests/load/bb-loadtest-server
```

The load script also supports running the server through Valgrind using
`BB_SERVER_WRAPPER`; this must use a build without ASan. See
[Load-test harness documentation](../tests/load/README.md#valgrind-under-load)
for the full command and timeout guidance.

## WebSocket conformance

The same load-test server exposes `WS /ws`. The Autobahn Testsuite exercises
the WebSocket implementation against protocol cases and compares the results
with the committed baseline at `tests/load/autobahn/expected-results.json`.
A regression against that baseline fails the CI job; known baseline failures
are reported without being treated as new regressions.

See [Load-test harness documentation](../tests/load/README.md#autobahn-conformance-websocket)
for running the suite, selecting cases, refreshing the baseline, and
understanding the current known conformance gaps.

## CI results

For the runtime benchmark, inspect the `Benchmarks` job's summary and its
`bench-results-*` artifact in the GitHub Actions run. The summary contains the
measurement table and scaling ratios. The load-test job uploads its
`load-test-results-*` artifact; its `summary.md` includes request counts,
throughput, latency percentiles, socket errors, and resource-check results.
Autobahn publishes its test report and summary as workflow artifacts.

These results are diagnostic measurements for a particular runner and commit,
not portable performance guarantees. Compare runs using the same suite and
configuration, and investigate regressions in the operation or resource check
that failed.

## Related documentation

- [Runtime Benchmarks](runtime/benchmarks.md)
- [Runtime Overview](runtime/overview.md)
- [Load-test harness, Valgrind, and Autobahn details](../tests/load/README.md)
- [Web Metrics](web/metrics.md)
