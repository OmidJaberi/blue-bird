/*
 * Benchmark for the runtime's descriptor bookkeeping.
 *
 * Builds N connected socket pairs, watches one end of each, and times the
 * operations a busy server leans on, at several values of N:
 *
 *   register   watch N descriptors
 *   dispatch   make all N readable at once and run the loop until every
 *              callback ran (reported, not gated -- see below)
 *   sparse     a few descriptors ready per tick out of N registered: the
 *              steady state of a server with many mostly-idle connections
 *   re-arm     cancel a watcher and watch the same descriptor again (what a
 *              keep-alive connection does after every response)
 *   cancel     cancel all N watchers
 *
 * If descriptor lookup is O(1) the per-operation cost stays flat as N grows;
 * if it is a scan, it grows in proportion to N.
 *
 * Usage (from a Release build; sanitizers distort the numbers):
 *
 *     cmake -B build-rel -DCMAKE_BUILD_TYPE=Release -DBB_BUILD_BENCHMARKS=ON
 *     cmake --build build-rel --target bb_runtime_fd_bench
 *     build-rel/bench/bb_runtime_fd_bench                 table at several sizes
 *     build-rel/bench/bb_runtime_fd_bench 2000 8000       table at those sizes
 *     build-rel/bench/bb_runtime_fd_bench --check         CI gate, see below
 *
 * --check [--max-ratio R]
 *
 * Absolute times depend on the machine (and shared CI runners are noisy), so
 * the check never looks at them. It measures each gated operation at a small
 * and a large descriptor count (500 and 8000, or proportionally fewer if the
 * system will not allow that many descriptors) and fails if the per-operation
 * cost at the large count is more than R times (default 5) the cost at the
 * small one. The sizes are 16 apart: an operation that scans every watcher
 * measures roughly 8-11x worse at the large size, a constant-time one about
 * 1.5-2.5x, and R sits between. If there are too few descriptors for that to
 * be meaningful the check says SKIP and succeeds. Each size is measured several times and the best run
 * kept, since noise only ever makes a run slower.
 *
 * "dispatch" with every descriptor ready at once is deliberately not gated: on
 * Linux the epoll backend collects the whole ready set on every tick so that
 * low-numbered descriptors cannot starve the rest, so that cost legitimately
 * grows with the number of ready descriptors. "sparse" isolates the lookup.
 *
 * POSIX only.
 */
#include "blue-bird/runtime/runtime.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* --check compares CHECK_LARGE descriptors with CHECK_LARGE / CHECK_SIZE_RATIO.
 * A lower descriptor limit shrinks both, but never below CHECK_MIN_LARGE: with
 * fewer descriptors a scan is too cheap next to the fixed per-operation cost to
 * tell it from constant time, so the check would pass for the wrong reason. */
#define CHECK_LARGE 8000
#define CHECK_SIZE_RATIO 16
#define CHECK_MIN_LARGE 5000
#define DEFAULT_MAX_RATIO 5.0

#define SPARSE_ROUNDS 2000
#define SPARSE_PER_ROUND 8
#define REARM_OPS 20000

typedef struct
{
    int fd;
    int peer;
    bb_task_t *task;
} conn_t;

typedef struct
{
    size_t n;
    double register_us;  /* per descriptor */
    double dispatch_us;  /* per event, everything ready at once */
    double sparse_us;    /* per event, few ready per tick */
    double rearm_us;     /* per cancel + watch */
    double cancel_us;    /* per descriptor */
    int dispatch_ticks;
} result_t;

static size_t g_fired;

static void on_readable(bb_task_t *task, void *userdata)
{
    (void)task;
    conn_t *c = userdata;
    char byte;
    if (read(c->fd, &byte, 1) == 1)
    {
        g_fired++;
    }
}

static double now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
}

/* Raises the descriptor limit as far as the system allows; returns the limit. */
static size_t raise_fd_limit(void)
{
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0)
    {
        return 256;
    }

    /* The hard limit can be "unlimited", which some systems refuse to accept
     * as a soft limit, so step down through plausible values. */
    static const rlim_t wanted[] = { 65536, 32768, 20480, 16384, 10240, 4096 };
    for (size_t i = 0; i < sizeof(wanted) / sizeof(wanted[0]); i++)
    {
        if (wanted[i] <= rl.rlim_cur)
        {
            break;
        }
        if (rl.rlim_max != RLIM_INFINITY && wanted[i] > rl.rlim_max)
        {
            continue;
        }

        struct rlimit next = rl;
        next.rlim_cur = wanted[i];
        if (setrlimit(RLIMIT_NOFILE, &next) == 0)
        {
            break;
        }
    }

    if (getrlimit(RLIMIT_NOFILE, &rl) != 0)
    {
        return 256;
    }
    return (size_t)rl.rlim_cur;
}

/* One measurement at size n. Returns 0 on success. */
static int run_once(size_t n, result_t *out)
{
    memset(out, 0, sizeof(*out));

    bb_runtime_t *rt = bb_runtime_create();
    if (!rt)
    {
        fprintf(stderr, "runtime create failed\n");
        return 1;
    }
    bb_runtime_set_running(rt);

    conn_t *conns = calloc(n, sizeof(*conns));
    if (!conns)
    {
        bb_runtime_destroy(rt);
        return 1;
    }

    size_t made = 0;
    for (; made < n; made++)
    {
        int sv[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
        {
            break;
        }
        conns[made].fd = sv[0];
        conns[made].peer = sv[1];
    }
    if (made < n)
    {
        fprintf(stderr, "only %zu of %zu socket pairs (raise ulimit -n)\n", made, n);
        n = made;
    }
    if (n < 2)
    {
        free(conns);
        bb_runtime_destroy(rt);
        return 1;
    }
    out->n = n;

    int rc = 1;
    double t0;
    int ticks = 0;
    unsigned int rng = 2463534242u;
    double sparse_total = 0;
    size_t sparse_events = 0;

    /* register */
    t0 = now_us();
    for (size_t i = 0; i < n; i++)
    {
        conns[i].task = bb_runtime_watch_fd(rt, conns[i].fd, BB_EVENT_READ, BB_WATCH_PERSISTENT, on_readable, &conns[i]);
        if (!conns[i].task)
        {
            fprintf(stderr, "watch failed at %zu\n", i);
            goto done;
        }
    }
    out->register_us = (now_us() - t0) / (double)n;

    /* dispatch: every descriptor becomes readable at once */
    for (size_t i = 0; i < n; i++)
    {
        if (write(conns[i].peer, "x", 1) != 1)
        {
            goto done;
        }
    }
    g_fired = 0;
    t0 = now_us();
    while (g_fired < n && ticks < 100000)
    {
        bb_runtime_tick(rt);
        ticks++;
    }
    out->dispatch_us = (now_us() - t0) / (double)n;
    out->dispatch_ticks = ticks;
    if (g_fired != n)
    {
        fprintf(stderr, "dispatch: %zu of %zu fired\n", g_fired, n);
        goto done;
    }

    /* sparse: a few ready per tick, out of everything registered */
    for (int round = 0; round < SPARSE_ROUNDS; round++)
    {
        size_t before = g_fired;
        int distinct_writes = 0;

        for (int k = 0; k < SPARSE_PER_ROUND; k++)
        {
            rng = rng * 1664525u + 1013904223u;
            conn_t *c = &conns[(rng >> 8) % n];
            if (write(c->peer, "x", 1) != 1)
            {
                goto done;
            }
            distinct_writes++;
        }

        /* Only the dispatch is timed, not the writes that made it ready. Each
         * write is one byte and each callback consumes one, so this ends when
         * all of this round's bytes have been consumed. */
        size_t want = before + (size_t)distinct_writes;
        t0 = now_us();
        int spins = 0;
        while (g_fired < want && spins++ < 1000)
        {
            bb_runtime_tick(rt);
        }
        sparse_total += now_us() - t0;
        sparse_events += (size_t)distinct_writes;

        if (g_fired < want)
        {
            fprintf(stderr, "sparse: events were lost\n");
            goto done;
        }
    }
    out->sparse_us = sparse_total / (double)sparse_events;

    /* re-arm: cancel + watch the same descriptor again, spread over the table */
    t0 = now_us();
    for (size_t k = 0; k < REARM_OPS; k++)
    {
        conn_t *c = &conns[(k * 2654435761u) % n];
        bb_runtime_cancel_task(rt, c->task);
        c->task = bb_runtime_watch_fd(rt, c->fd, BB_EVENT_READ, BB_WATCH_PERSISTENT, on_readable, c);
        if (!c->task)
        {
            goto done;
        }
        if ((k & 255) == 255)
        {
            bb_runtime_tick(rt); /* lets the cancelled tasks be reclaimed */
        }
    }
    out->rearm_us = (now_us() - t0) / (double)REARM_OPS;

    /* cancel everything */
    t0 = now_us();
    for (size_t i = 0; i < n; i++)
    {
        bb_runtime_cancel_task(rt, conns[i].task);
    }
    out->cancel_us = (now_us() - t0) / (double)n;

    rc = 0;

done:
    bb_runtime_destroy(rt);
    for (size_t i = 0; i < n; i++)
    {
        close(conns[i].fd);
        close(conns[i].peer);
    }
    free(conns);
    return rc;
}

/* Best (lowest) of `repeats` runs, metric by metric: noise only slows a run. */
static int run_best(size_t n, int repeats, result_t *best)
{
    for (int r = 0; r < repeats; r++)
    {
        result_t cur;
        if (run_once(n, &cur) != 0)
        {
            return 1;
        }

        if (r == 0)
        {
            *best = cur;
            continue;
        }

        if (cur.register_us < best->register_us) best->register_us = cur.register_us;
        if (cur.dispatch_us < best->dispatch_us) { best->dispatch_us = cur.dispatch_us; best->dispatch_ticks = cur.dispatch_ticks; }
        if (cur.sparse_us < best->sparse_us) best->sparse_us = cur.sparse_us;
        if (cur.rearm_us < best->rearm_us) best->rearm_us = cur.rearm_us;
        if (cur.cancel_us < best->cancel_us) best->cancel_us = cur.cancel_us;
    }
    return 0;
}

static void print_row(const result_t *r)
{
    printf("%7zu | register %6.2f us/op | dispatch-all %7.2f us/ev (%d ticks) | sparse %6.2f us/ev | re-arm %6.2f us/op | cancel %6.2f us/op\n",
           r->n, r->register_us, r->dispatch_us, r->dispatch_ticks, r->sparse_us, r->rearm_us, r->cancel_us);
}

/* One gated metric: returns 1 if it scaled worse than allowed. */
static int gate(const char *name, double small, double large, double max_ratio)
{
    /* A floor keeps a vanishingly small baseline from inflating the ratio. */
    double base = small < 0.05 ? 0.05 : small;
    double ratio = large / base;
    int bad = ratio > max_ratio;

    printf("  %-9s %7.2f us -> %7.2f us   x%-6.2f (limit x%.1f)  %s\n", name, small, large, ratio, max_ratio, bad ? "FAIL" : "ok");
    return bad;
}

static int check_scaling(size_t fd_limit, double max_ratio)
{
    /* Two descriptors per socket pair, plus the runtime's own and stdio. */
    size_t large = (fd_limit > 128) ? (fd_limit - 128) / 2 : 0;
    if (large > CHECK_LARGE)
    {
        large = CHECK_LARGE;
    }
    size_t small = large / CHECK_SIZE_RATIO;

    printf("descriptor limit %zu -> checking %zu vs %zu descriptors\n", fd_limit, small, large);

    if (large < CHECK_MIN_LARGE)
    {
        printf("SKIP: the descriptor limit (%zu) is too low for a meaningful check; %d are needed\n",
               fd_limit, 2 * CHECK_MIN_LARGE + 128);
        return 0;
    }

    result_t small_r, large_r;
    if (run_best(small, 5, &small_r) != 0 || run_best(large, 3, &large_r) != 0)
    {
        fprintf(stderr, "benchmark run failed\n");
        return 2;
    }

    print_row(&small_r);
    print_row(&large_r);
    printf("\nper-operation cost, small -> large (must not grow by more than the limit):\n");

    int failed = 0;
    failed += gate("register", small_r.register_us, large_r.register_us, max_ratio);
    failed += gate("sparse", small_r.sparse_us, large_r.sparse_us, max_ratio);
    failed += gate("re-arm", small_r.rearm_us, large_r.rearm_us, max_ratio);
    failed += gate("cancel", small_r.cancel_us, large_r.cancel_us, max_ratio);

    printf("\n(dispatch-all is reported above but not gated; see the comment at the top of the benchmark source.)\n");

    if (failed)
    {
        printf("FAIL: %d operation(s) no longer scale in constant time with the number of descriptors\n", failed);
        return 1;
    }

    printf("OK: descriptor bookkeeping scales in constant time\n");
    return 0;
}

int main(int argc, char **argv)
{
    size_t fd_limit = raise_fd_limit();

    bool check = false;
    double max_ratio = DEFAULT_MAX_RATIO;
    size_t sizes[16];
    int size_count = 0;

    for (int i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "--check") == 0)
        {
            check = true;
        }
        else if (strcmp(argv[i], "--max-ratio") == 0 && i + 1 < argc)
        {
            max_ratio = strtod(argv[++i], NULL);
        }
        else if (size_count < 16 && argv[i][0] >= '0' && argv[i][0] <= '9')
        {
            sizes[size_count++] = (size_t)strtoul(argv[i], NULL, 10);
        }
        else
        {
            fprintf(stderr, "usage: %s [--check [--max-ratio R]] [N ...]\n", argv[0]);
            return 2;
        }
    }

    if (check)
    {
        return check_scaling(fd_limit, max_ratio);
    }

    static const size_t default_sizes[] = { 500, 1000, 2000, 4000, 8000 };
    if (size_count == 0)
    {
        for (size_t i = 0; i < sizeof(default_sizes) / sizeof(default_sizes[0]); i++)
        {
            sizes[size_count++] = default_sizes[i];
        }
    }

    printf("runtime descriptor bookkeeping (lower is better; flat across rows = O(1))\n");
    for (int i = 0; i < size_count; i++)
    {
        result_t r;
        if (run_once(sizes[i], &r) != 0)
        {
            return 1;
        }
        print_row(&r);
    }
    return 0;
}
