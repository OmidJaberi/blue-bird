/*
 * bb_runtime_destroy() called from inside the runtime's own dispatch.
 *
 * Task callbacks (run and cleanup) execute inside bb_runtime_tick() /
 * bb_runtime_run(). Destroying the runtime from one of them must not free it
 * under the loop: the teardown is deferred until the outermost tick/run
 * returns. Run these under ASan.
 */
#include <blue-bird/error/assert.h>
#include <stdio.h>
#include <string.h>

#include "blue-bird/runtime/runtime.h"
#include "blue-bird/utils/platform.h"

typedef struct
{
    bb_runtime_t *runtime;
    int ran;
    int cleaned;
    bb_task_result_t last_result;
    int destroy_in_cleanup; /* cleanup destroys the runtime */
    bb_task_t **slot;       /* the owner's pointer to this task: cleared by cleanup */
} probe_t;

static void probe_run(bb_task_t *task, void *userdata)
{
    (void)task;
    ((probe_t *)userdata)->ran++;
}

static void probe_cleanup(bb_task_t *task, void *userdata, bb_task_result_t result)
{
    (void)task;
    probe_t *p = userdata;
    p->cleaned++;
    p->last_result = result;
    if (p->slot)
    {
        *p->slot = NULL; /* what a well-behaved owner does */
    }
    if (p->destroy_in_cleanup)
    {
        bb_runtime_destroy(p->runtime);
    }
}

static bb_task_config_t probe_config(probe_t *p, bb_task_cb run)
{
    return (bb_task_config_t){ .run = run ? run : probe_run, .cleanup = probe_cleanup, .userdata = p };
}

static void destroyer_run(bb_task_t *task, void *userdata)
{
    (void)task;
    probe_t *p = userdata;
    p->ran++;
    bb_runtime_destroy(p->runtime);
    bb_runtime_destroy(p->runtime); /* a second request is harmless */
}

static void test_destroy_from_task_in_tick(void)
{
    printf("\tTesting destroy from a task inside bb_runtime_tick()...\n");

    bb_runtime_t *rt = bb_runtime_create();
    BB_ASSERT(rt);
    bb_runtime_set_running(rt);

    probe_t killer = { .runtime = rt };
    probe_t later = { .runtime = rt };

    bb_task_config_t kc = probe_config(&killer, destroyer_run);
    bb_task_config_t lc = probe_config(&later, NULL);
    BB_ASSERT(bb_runtime_schedule_ex(rt, &kc));
    BB_ASSERT(bb_runtime_schedule_ex(rt, &lc));

    bb_runtime_tick(rt); /* must return without touching a freed runtime */

    BB_ASSERT(killer.ran == 1);
    BB_ASSERT(killer.cleaned == 1);
    /* Queued behind the destroyer: not run, but cleaned up exactly once. */
    BB_ASSERT(later.ran == 0);
    BB_ASSERT(later.cleaned == 1);
}

static void test_destroy_from_task_in_run(void)
{
    printf("\tTesting destroy from a task inside bb_runtime_run()...\n");

    bb_runtime_t *rt = bb_runtime_create();
    BB_ASSERT(rt);

    probe_t killer = { .runtime = rt };
    bb_task_config_t kc = probe_config(&killer, destroyer_run);
    BB_ASSERT(bb_runtime_schedule_ex(rt, &kc));

    bb_runtime_run(rt); /* returns once the runtime is gone */

    BB_ASSERT(killer.ran == 1);
    BB_ASSERT(killer.cleaned == 1);
}

static void test_destroy_from_interval_task(void)
{
    printf("\tTesting destroy from a repeating timer task...\n");

    bb_runtime_t *rt = bb_runtime_create();
    BB_ASSERT(rt);

    probe_t killer = { .runtime = rt };
    probe_t other = { .runtime = rt };
    bb_task_config_t kc = probe_config(&killer, destroyer_run);
    bb_task_config_t oc = probe_config(&other, NULL);
    BB_ASSERT(bb_runtime_set_interval_ex(rt, 1, &kc));
    BB_ASSERT(bb_runtime_set_timeout_ex(rt, 100000, &oc));

    bb_runtime_run(rt);

    BB_ASSERT(killer.ran == 1);
    BB_ASSERT(killer.cleaned == 1);
    BB_ASSERT(other.ran == 0);
    BB_ASSERT(other.cleaned == 1);
}

static void test_destroy_from_cleanup_of_finished_task(void)
{
    printf("\tTesting destroy from the cleanup of a task that just finished...\n");

    bb_runtime_t *rt = bb_runtime_create();
    BB_ASSERT(rt);
    bb_runtime_set_running(rt);

    /* Its cleanup runs inside the tick loop, right after it ran. */
    probe_t finisher = { .runtime = rt, .destroy_in_cleanup = 1 };
    probe_t queued = { .runtime = rt };
    bb_task_config_t fc = probe_config(&finisher, NULL);
    bb_task_config_t qc = probe_config(&queued, NULL);
    BB_ASSERT(bb_runtime_schedule_ex(rt, &fc));
    BB_ASSERT(bb_runtime_schedule_ex(rt, &qc));

    bb_runtime_tick(rt);

    BB_ASSERT(finisher.ran == 1);
    BB_ASSERT(finisher.cleaned == 1);
    BB_ASSERT(queued.ran == 0);
    BB_ASSERT(queued.cleaned == 1);
}

static void test_destroy_from_cleanup_during_teardown(void)
{
    printf("\tTesting destroy from a cleanup callback during teardown...\n");

    bb_runtime_t *rt = bb_runtime_create();
    BB_ASSERT(rt);

    /* Cleanups run by bb_runtime_destroy() itself ask for another destroy. */
    probe_t a = { .runtime = rt, .destroy_in_cleanup = 1 };
    probe_t b = { .runtime = rt, .destroy_in_cleanup = 1 };
    bb_task_config_t ac = probe_config(&a, NULL);
    bb_task_config_t bc = probe_config(&b, NULL);
    BB_ASSERT(bb_runtime_set_timeout_ex(rt, 100000, &ac));
    BB_ASSERT(bb_runtime_set_timeout_ex(rt, 200000, &bc));

    bb_runtime_destroy(rt); /* must not recurse into a second teardown */

    BB_ASSERT(a.cleaned == 1);
    BB_ASSERT(b.cleaned == 1);
}

static void test_destroy_outside_dispatch_is_immediate(void)
{
    printf("\tTesting destroy outside any dispatch is still immediate...\n");

    bb_runtime_t *rt = bb_runtime_create();
    BB_ASSERT(rt);

    probe_t p = { .runtime = rt };
    bb_task_config_t pc = probe_config(&p, NULL);
    BB_ASSERT(bb_runtime_set_timeout_ex(rt, 100000, &pc));

    bb_runtime_destroy(rt);
    BB_ASSERT(p.cleaned == 1);
}

/* ---- cleanup callbacks that use the runtime while it is torn down ------ */

typedef struct
{
    probe_t probe;
    bb_task_t **cancel_slot;    /* owner pointer to a task cancelled from this cleanup; NULL once it is gone */
    bb_socket_t unwatch_fd;     /* unwatched from this task's cleanup (BB_INVALID_SOCKET = none) */
    int created_something;      /* a creation call returned non-NULL */
    int cancel_rc;
    int unwatch_rc;
} reentrant_t;

static void reentrant_cleanup(bb_task_t *task, void *userdata, bb_task_result_t result)
{
    (void)task;
    reentrant_t *r = userdata;
    r->probe.cleaned++;
    r->probe.last_result = result;
    if (r->probe.slot)
    {
        *r->probe.slot = NULL;
    }

    /* Teardown order between tasks is unspecified, so like any owner this
     * only cancels a task whose own cleanup has not run yet. */
    if (r->cancel_slot && *r->cancel_slot)
    {
        r->cancel_rc = bb_runtime_cancel_task(r->probe.runtime, *r->cancel_slot);
    }
    if (!bb_socket_is_invalid(r->unwatch_fd))
    {
        bb_socket_t fd = r->unwatch_fd;
        r->unwatch_fd = BB_INVALID_SOCKET;
        r->unwatch_rc = bb_runtime_unwatch_fd(r->probe.runtime, fd);
    }

    /* None of these may succeed once the teardown has begun. */
    bb_runtime_t *rt = r->probe.runtime;
    bb_task_config_t cfg = { .run = probe_run };
    if (bb_runtime_schedule_ex(rt, &cfg) ||
        bb_runtime_set_timeout_ex(rt, 1, &cfg) ||
        bb_runtime_set_interval_ex(rt, 1, &cfg))
    {
        r->created_something = 1;
    }
}

static reentrant_t reentrant_make(bb_runtime_t *rt)
{
    reentrant_t r;
    memset(&r, 0, sizeof(r));
    r.probe.runtime = rt;
    r.unwatch_fd = BB_INVALID_SOCKET;
    r.cancel_rc = r.unwatch_rc = -2;
    return r;
}

static bb_task_config_t reentrant_config(reentrant_t *r)
{
    return (bb_task_config_t){ .run = probe_run, .cleanup = reentrant_cleanup, .userdata = r };
}

static void test_cleanup_cancels_timer_during_teardown(void)
{
    printf("\tTesting a cleanup cancelling a timer during teardown (no leak)...\n");

    bb_runtime_t *rt = bb_runtime_create();
    BB_ASSERT(rt);

    bb_socket_t p[2];
    BB_ASSERT(socketpair(AF_UNIX, SOCK_STREAM, 0, p) == 0);

    bb_task_t *victim_task = NULL;
    probe_t victim = { .runtime = rt, .slot = &victim_task };
    bb_task_config_t vc = probe_config(&victim, NULL);
    victim_task = bb_runtime_set_timeout_ex(rt, 100000, &vc);
    BB_ASSERT(victim_task);

    reentrant_t watcher = reentrant_make(rt);
    watcher.cancel_slot = &victim_task;
    bb_task_config_t wc = reentrant_config(&watcher);
    BB_ASSERT(bb_runtime_watch_fd_ex(rt, p[0], BB_EVENT_READ, BB_WATCH_PERSISTENT, &wc));

    /* The watcher is torn down before the timers, so the victim is still live. */
    bb_runtime_destroy(rt);

    BB_ASSERT(watcher.probe.cleaned == 1);
    BB_ASSERT(watcher.cancel_rc == 0);
    BB_ASSERT(victim.cleaned == 1);
    BB_ASSERT(victim.last_result == BB_TASK_RES_CANCELLED);
    BB_ASSERT(!watcher.created_something);

    bb_socket_close(p[0]);
    bb_socket_close(p[1]);
}

static void test_cleanup_cancels_sibling_timer_during_teardown(void)
{
    printf("\tTesting timer cleanups cancelling sibling timers during teardown...\n");

    bb_runtime_t *rt = bb_runtime_create();
    BB_ASSERT(rt);

    /* Every timer's cleanup tries to cancel its neighbour. The heap is torn
     * down in an unspecified order, so whichever goes first cancels a live
     * task and whichever goes later finds it already gone. */
    enum { N = 6 };
    bb_task_t *tasks[N] = { 0 };
    reentrant_t r[N];
    bb_task_config_t cfg[N];

    for (int i = 0; i < N; i++)
    {
        r[i] = reentrant_make(rt);
        r[i].probe.slot = &tasks[i];
        r[i].cancel_slot = &tasks[(i + 1) % N];
        cfg[i] = reentrant_config(&r[i]);
        tasks[i] = (i % 2) ? bb_runtime_set_interval_ex(rt, 1000 * (i + 1), &cfg[i])
                           : bb_runtime_set_timeout_ex(rt, 1000 * (i + 1), &cfg[i]);
        BB_ASSERT(tasks[i]);
    }

    bb_runtime_destroy(rt);

    for (int i = 0; i < N; i++)
    {
        BB_ASSERT(r[i].probe.cleaned == 1);
        BB_ASSERT(!r[i].created_something);
        BB_ASSERT(tasks[i] == NULL);
    }
}

static void test_cleanup_unwatches_fd_during_teardown(void)
{
    printf("\tTesting a cleanup unwatching a fd during teardown...\n");

    bb_runtime_t *rt = bb_runtime_create();
    BB_ASSERT(rt);

    bb_socket_t sv[2];
    BB_ASSERT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

    /* Two watchers on one fd; chains keep registration order, so the actor is
     * torn down first while the victim is still registered. */
    reentrant_t actor = reentrant_make(rt);
    actor.unwatch_fd = sv[0];
    bb_task_config_t ac = reentrant_config(&actor);
    BB_ASSERT(bb_runtime_watch_fd_ex(rt, sv[0], BB_EVENT_WRITE, BB_WATCH_PERSISTENT, &ac));

    probe_t victim = { .runtime = rt };
    bb_task_config_t vc = probe_config(&victim, NULL);
    BB_ASSERT(bb_runtime_watch_fd_ex(rt, sv[0], BB_EVENT_READ, BB_WATCH_PERSISTENT, &vc));

    bb_runtime_destroy(rt);

    BB_ASSERT(actor.probe.cleaned == 1);
    BB_ASSERT(actor.unwatch_rc == 0);
    BB_ASSERT(victim.cleaned == 1);
    BB_ASSERT(victim.last_result == BB_TASK_RES_CANCELLED);

    bb_socket_close(sv[0]);
    bb_socket_close(sv[1]);
}

static void test_cancel_of_queued_persistent_task_during_teardown(void)
{
    printf("\tTesting cancelling a queued repeating task during teardown...\n");

    bb_runtime_t *rt = bb_runtime_create();
    BB_ASSERT(rt);
    bb_runtime_set_running(rt);

    probe_t killer = { .runtime = rt };
    bb_task_config_t kc = probe_config(&killer, destroyer_run);
    BB_ASSERT(bb_runtime_schedule_ex(rt, &kc));

    /* Queued behind the killer, and also still owned by the timer heap. */
    bb_task_t *rep = NULL;
    probe_t repeating = { .runtime = rt, .slot = &rep };
    bb_task_config_t rc = probe_config(&repeating, NULL);
    rep = bb_runtime_set_interval_ex(rt, 0, &rc);
    BB_ASSERT(rep);

    /* Its cleanup runs during the queue drain and cancels the repeating task
     * while that task is still queued AND in the heap. */
    reentrant_t canceller = reentrant_make(rt);
    canceller.cancel_slot = &rep;
    bb_task_config_t cc = reentrant_config(&canceller);
    BB_ASSERT(bb_runtime_schedule_ex(rt, &cc));
    /* The interval is due immediately, so it is queued by the tick below. */

    bb_runtime_tick(rt);

    BB_ASSERT(killer.ran == 1);
    BB_ASSERT(canceller.probe.cleaned == 1);
    BB_ASSERT(canceller.cancel_rc == 0);
    BB_ASSERT(repeating.cleaned == 1);
}

static void test_shutdown_result_for_pending_tasks(void)
{
    printf("\tTesting pending tasks report BB_TASK_RES_SHUTDOWN...\n");

    bb_runtime_t *rt = bb_runtime_create();
    BB_ASSERT(rt);

    bb_socket_t p[2];
    BB_ASSERT(socketpair(AF_UNIX, SOCK_STREAM, 0, p) == 0);

    probe_t queued = { .runtime = rt };
    probe_t timeout = { .runtime = rt };
    probe_t interval = { .runtime = rt };
    probe_t watcher = { .runtime = rt };
    bb_task_config_t qc = probe_config(&queued, NULL);
    bb_task_config_t tc = probe_config(&timeout, NULL);
    bb_task_config_t ic = probe_config(&interval, NULL);
    bb_task_config_t wc = probe_config(&watcher, NULL);
    BB_ASSERT(bb_runtime_schedule_ex(rt, &qc));
    BB_ASSERT(bb_runtime_set_timeout_ex(rt, 100000, &tc));
    BB_ASSERT(bb_runtime_set_interval_ex(rt, 100000, &ic));
    BB_ASSERT(bb_runtime_watch_fd_ex(rt, p[0], BB_EVENT_READ, BB_WATCH_PERSISTENT, &wc));

    bb_runtime_destroy(rt);

    BB_ASSERT(queued.cleaned == 1 && queued.last_result == BB_TASK_RES_SHUTDOWN);
    BB_ASSERT(timeout.cleaned == 1 && timeout.last_result == BB_TASK_RES_SHUTDOWN);
    BB_ASSERT(interval.cleaned == 1 && interval.last_result == BB_TASK_RES_SHUTDOWN);
    BB_ASSERT(watcher.cleaned == 1 && watcher.last_result == BB_TASK_RES_SHUTDOWN);

    bb_socket_close(p[0]);
    bb_socket_close(p[1]);
}

static void test_ran_task_still_reports_completed(void)
{
    printf("\tTesting a task that ran still reports BB_TASK_RES_COMPLETED...\n");

    bb_runtime_t *rt = bb_runtime_create();
    BB_ASSERT(rt);
    bb_runtime_set_running(rt);

    probe_t p = { .runtime = rt };
    bb_task_config_t pc = probe_config(&p, NULL);
    BB_ASSERT(bb_runtime_schedule_ex(rt, &pc));

    bb_runtime_tick(rt);
    BB_ASSERT(p.ran == 1 && p.cleaned == 1 && p.last_result == BB_TASK_RES_COMPLETED);

    bb_runtime_destroy(rt);
    BB_ASSERT(p.cleaned == 1);
}

static void test_default_runtime_is_not_reused_after_destroy(void)
{
    printf("\tTesting bb_runtime_default() after destroying the default runtime...\n");

    bb_runtime_t *first = bb_runtime_default();
    BB_ASSERT(first);
    bb_runtime_destroy(first);

    /* Used to return the freed pointer. */
    bb_runtime_t *second = bb_runtime_default();
    BB_ASSERT(second);

    probe_t p = { .runtime = second };
    bb_task_config_t pc = probe_config(&p, NULL);
    BB_ASSERT(bb_runtime_schedule_ex(second, &pc));
    bb_runtime_set_running(second);
    bb_runtime_tick(second);
    BB_ASSERT(p.ran == 1);

    bb_runtime_destroy(second);
}

int main(void)
{
    printf("Starting runtime destroy tests...\n");
    BB_ASSERT(bb_platform_net_init() == 0);
    test_destroy_from_task_in_tick();
    test_destroy_from_task_in_run();
    test_destroy_from_interval_task();
    test_destroy_from_cleanup_of_finished_task();
    test_destroy_from_cleanup_during_teardown();
    test_destroy_outside_dispatch_is_immediate();
    test_cleanup_cancels_timer_during_teardown();
    test_cleanup_cancels_sibling_timer_during_teardown();
    test_cleanup_unwatches_fd_during_teardown();
    test_cancel_of_queued_persistent_task_during_teardown();
    test_shutdown_result_for_pending_tasks();
    test_ran_task_still_reports_completed();
    test_default_runtime_is_not_reused_after_destroy();
    bb_platform_net_cleanup();
    printf("All runtime destroy tests passed.\n");
    return 0;
}
