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

typedef struct
{
    bb_runtime_t *runtime;
    int ran;
    int cleaned;
    bb_task_result_t last_result;
    int destroy_in_cleanup; /* cleanup destroys the runtime */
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

int main(void)
{
    printf("Starting runtime destroy tests...\n");
    test_destroy_from_task_in_tick();
    test_destroy_from_task_in_run();
    test_destroy_from_interval_task();
    test_destroy_from_cleanup_of_finished_task();
    test_destroy_from_cleanup_during_teardown();
    test_destroy_outside_dispatch_is_immediate();
    printf("All runtime destroy tests passed.\n");
    return 0;
}
