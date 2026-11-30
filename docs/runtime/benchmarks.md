# Runtime Benchmarks

The runtime keeps track of every file descriptor a server is watching: which
tasks are waiting on it, and what the OS poller has been told about it. A busy
server holds thousands of connections and touches that bookkeeping constantly
(every response cancels and re-arms a watcher), so its cost must not depend on
how many descriptors there are. The benchmark in `modules/runtime/bench`
measures exactly that, and a CI job fails if it regresses.

It is a *scaling* check, not a speed test. See [Why it checks scaling, not
speed](#why-it-checks-scaling-not-speed).

---

# What it measures

`bb_runtime_fd_bench` creates N connected socket pairs, watches one end of each
in the runtime, and times these operations as N grows:

| Column         | Operation                                                                                              | Gated |
|----------------|--------------------------------------------------------------------------------------------------------|-------|
| `register`     | watch a descriptor                                                                                     | yes   |
| `sparse`       | dispatch one event when only a few of the N descriptors are ready per tick (a server with mostly idle connections) | yes   |
| `re-arm`       | cancel a watcher and watch the same descriptor again (what a keep-alive connection does after each response)      | yes   |
| `cancel`       | cancel a watcher                                                                                       | yes   |
| `dispatch-all` | dispatch one event when all N descriptors become ready at once                                         | no    |

All times are per operation (microseconds). If lookup is constant-time, a
column stays flat as N grows. If something scans every watcher, it grows in
proportion to N.

`dispatch-all` is reported but not gated. On Linux the epoll backend collects
the *whole* ready set on every tick and resumes after the last descriptor it
reported, so that low-numbered descriptors can never starve the rest. That is a
deliberate fairness choice whose cost genuinely grows with the number of
simultaneously ready descriptors; it is not lookup cost, and `sparse` is the
column that isolates the lookup.

Example (Linux, epoll; absolute numbers vary by machine):

```
    500 | register   0.50 us/op | dispatch-all    0.92 us/ev (8 ticks)   | sparse   0.47 us/ev | re-arm   0.99 us/op | cancel   0.37 us/op
   8000 | register   0.76 us/op | dispatch-all   11.80 us/ev (125 ticks) | sparse   1.08 us/ev | re-arm   1.86 us/op | cancel   0.63 us/op
```

For comparison, the same run before descriptors were indexed (register 1.5 →
12, re-arm 2.9 → 40 and cancel 0.7 → 8.7 µs/op from 500 to 8,000 descriptors)
grew by 8–14× instead of staying flat.

---

# Running it

The benchmark is off by default and POSIX-only. Use a Release build, because
unoptimised or sanitizer builds distort the numbers:

```bash
cmake -B build-rel -DCMAKE_BUILD_TYPE=Release -DBB_BUILD_BENCHMARKS=ON
cmake --build build-rel --target bb_runtime_fd_bench

build-rel/bench/bb_runtime_fd_bench              # table at 500 ... 8000 descriptors
build-rel/bench/bb_runtime_fd_bench 2000 8000    # table at the sizes you give
build-rel/bench/bb_runtime_fd_bench --check      # the CI scaling check
```

It needs two file descriptors per socket pair, so it raises its own descriptor
limit as far as the system allows (up to 65,536). With the default sizes you
need a limit of about 16,500.

With benchmarks enabled the check is also registered with CTest, so
`ctest -R bench` (or `ctest -L bench`) runs it from the build directory.

---

# The scaling check

```
bb_runtime_fd_bench --check [--max-ratio R]
```

It measures each gated operation at a small and a large descriptor count,
500 and 8,000, which are 16× apart. It fails if any gated operation costs more
than **R times** (default **5**) as much per operation at the large size as at
the small one. It prints the table, then one line per operation:

```
  register     0.50 us ->    0.76 us   x1.52   (limit x5.0)  ok
  sparse       0.47 us ->    1.08 us   x2.28   (limit x5.0)  ok
  re-arm       0.99 us ->    1.86 us   x1.88   (limit x5.0)  ok
  cancel       0.37 us ->    0.63 us   x1.71   (limit x5.0)  ok
```

and exits non-zero if any line says `FAIL`.

## Why the limit is 5

With the sizes 16 apart, an operation that scans every watcher measured
**×6.8 to ×10.8** worse at the large size across the runs I made (it varies with
the machine's load). A constant-time one measured **×1.3 to ×2.7** (it is not
exactly flat: a bigger table means more cache misses). The limit of 5 sits in the gap with room on both sides. Both ends were
measured, not assumed: the check passes on the current runtime and fails on the
previous, scan-based one.

## Why it checks scaling, not speed

Shared CI runners are noisy and differ from run to run and from your laptop, so
any absolute threshold ("under 2 µs") would either fail at random or be loose
enough to catch nothing. A ratio between two measurements taken on the same
machine in the same run is unaffected by how fast that machine is: if it is
twice as slow, both numbers double. What it still catches is the thing worth
catching, a lookup that has become O(n).

To keep noise from tipping a ratio:

- each size is measured several times (5 for the small size, 3 for the large)
  and the **best** run is kept, since noise only ever makes a run slower;
- a baseline below 0.05 µs is treated as 0.05 µs so a near-zero denominator
  cannot inflate a ratio.

## When there are too few descriptors

If the system will not allow enough descriptors for a meaningful comparison
(fewer than about 10,100), the benchmark prints `SKIP` and succeeds. A comparison
at small sizes cannot tell a scan from constant time, so running it would pass
for the wrong reason. With a lower limit the sizes shrink in proportion (the
16× ratio is kept) down to that floor.

---

# In CI

The `Benchmarks` job in `.github/workflows/cmake-multi-platform.yml` runs on
every push and pull request:

| Matrix entry           | Backend exercised |
|------------------------|-------------------|
| Linux / GCC            | epoll             |
| macOS / Clang          | kqueue            |

It builds only the runtime library and the benchmark (Release, no tests, no
examples, no SQLite), prints the full table for the log, then runs
`--check`. The job:

- **retries once** if the check fails, so a single noisy-neighbour spike does
  not turn the run red; a real regression fails both attempts;
- turns a `SKIP` into a **warning annotation** on the run, so a runner that
  cannot raise its descriptor limit does not pass unnoticed;
- writes the output to the run's **job summary** and uploads it as the
  `bench-results-<os>` artifact, so numbers can be compared between runs.

The Windows runtime uses the `poll()` backend and the benchmark is POSIX-only,
so there is no Windows entry.

## If the job fails

1. Look at the ratios in the job summary. Which operation is it, and how far
   over the limit? One column at ×5.2 with the others near ×2 is probably noise
   on the margin; re-run the job. All four well over (×8 or more) is a real
   regression.
2. Reproduce locally with a Release build:
   `build-rel/bench/bb_runtime_fd_bench --check`, and look at the full table
   with `bb_runtime_fd_bench`.
3. Find the operation that grows with N. The code paths are:
   - `register`, `re-arm`, `cancel`: `bb_runtime_watch_fd_ex`,
     `bb_runtime_cancel_task` and the helpers around the watcher table in
     `modules/runtime/src/runtime.c`, and `bb_poller_register` /
     `bb_poller_unregister` in `modules/runtime/src/poller.c`;
   - `sparse`: the dispatch loop in `_bb_runtime_wait` and the backend's
     `_bb_poller_backend_wait` in `modules/runtime/src/poller_backend/`.
   Anything that loops over all watchers or all registered descriptors on one of
   those paths is the culprit.

If you change the limit (`--max-ratio`) do so deliberately: the point of the
check is the gap described above, and raising the limit towards ×8 would let a
genuine scan through.

---

# Adding to it

The benchmark is a single file, `modules/runtime/bench/fd_lookup_bench.c`. To
gate a new operation, measure it in `run_once()`, store it in `result_t`, keep
its best value in `run_best()`, and add a `gate(...)` line in
`check_scaling()`. Before relying on it, confirm that it passes on the current
code and **fails** on an implementation that scans; a gate that has never been
seen to fail is not evidence of anything.

See also: [Runtime Overview](overview.md#how-watchers-are-found).
