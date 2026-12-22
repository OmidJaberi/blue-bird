#ifndef BB_RUNTIME_TASK_INTERNAL_H
#define BB_RUNTIME_TASK_INTERNAL_H

#include "blue-bird/runtime/task.h"

struct _bb_runtime_watcher;

typedef enum {
    BB_TASK_IDLE       = 0,
    BB_TASK_SCHEDULED  = 1 << 0,
    BB_TASK_RUNNING    = 1 << 1,
    BB_TASK_CANCELLED  = 1 << 2,
    BB_TASK_PERSISTENT = 1 << 3,
    BB_TASK_FINALIZED  = 1 << 4
} bb_task_state_t;

struct bb_task
{
    bb_task_config_t config;

    unsigned state;

    /* The fd watcher this task is registered as, or NULL. Lets the runtime
     * drop a cancelled task's watcher directly instead of searching for it. */
    struct _bb_runtime_watcher *watcher;

    /* Link in the scheduler's run queue (owned by scheduler.c). A task is in the
     * queue exactly when BB_TASK_SCHEDULED is set, so the queue needs no nodes of
     * its own and queueing a task can never fail. */
    struct bb_task *sched_next;
};

bb_task_t *bb_task_create(const bb_task_config_t *config);

void bb_task_destroy(bb_task_t *task);

int bb_task_cancel(bb_task_t *task);

/* Runtime teardown only. Marks the task cancelled and fires its cleanup
 * (BB_TASK_RES_CANCELLED) like bb_task_cancel(), but leaves BB_TASK_PERSISTENT
 * alone: the teardown loops still own the task and free it exactly once. */
int bb_task_cancel_in_place(bb_task_t *task);

/* Runtime teardown only: finalises with BB_TASK_RES_SHUTDOWN (a no-op if the
 * task was already finalised), then frees the task. */
void bb_task_shutdown(bb_task_t *task);

void bb_task_execute(bb_task_t *task);

#endif
