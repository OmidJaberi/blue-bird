#include <stdlib.h>

#include "scheduler.h"
#include "task_internal.h"

/*
 * FIFO run queue, linked through the tasks themselves (task->sched_next).
 *
 * A task is queued at most once -- BB_TASK_SCHEDULED is set while it is in the
 * queue -- so one link per task is enough. That makes scheduling allocation-free
 * and therefore infallible: callers such as bb_runtime_cancel_task(), which must
 * hand a cancelled task over for deferred destruction, have no failure path to
 * leak through.
 *
 * The queue does not own its tasks. A task must not be freed while it is queued
 * (the runtime's deferred destruction guarantees this); bb_scheduler_destroy()
 * never dereferences the tasks that are left.
 */
typedef struct bb_scheduler {
    bb_task_t *head;
    bb_task_t *tail;
} bb_scheduler_t;

bb_scheduler_t *bb_scheduler_create(void)
{
    bb_scheduler_t *scheduler = malloc(sizeof(bb_scheduler_t));

    if (!scheduler)
    {
        return NULL;
    }

    scheduler->head = NULL;
    scheduler->tail = NULL;

    return scheduler;
}

void bb_scheduler_destroy(bb_scheduler_t *scheduler)
{
    /* Queued tasks belong to their owners; nothing to release but the queue. */
    free(scheduler);
}

int bb_scheduler_schedule(bb_scheduler_t *scheduler, bb_task_t *task)
{
    if (!scheduler || !task)
    {
        return -1;
    }

    if (task->state & BB_TASK_SCHEDULED)
    {
        return 0;
    }

    task->sched_next = NULL;
    task->state |= BB_TASK_SCHEDULED;

    if (!scheduler->head)
    {
        scheduler->head = task;
        scheduler->tail = task;

        return 0;
    }

    scheduler->tail->sched_next = task;
    scheduler->tail = task;

    return 0;
}

bb_task_t *bb_scheduler_next(bb_scheduler_t *scheduler)
{
    if (!scheduler || !scheduler->head)
    {
        return NULL;
    }

    bb_task_t *task = scheduler->head;

    scheduler->head = task->sched_next;

    if (!scheduler->head)
    {
        scheduler->tail = NULL;
    }

    /* Leave no stale link behind: the task may be queued again right away. */
    task->sched_next = NULL;

    return task;
}

bool bb_scheduler_is_empty(bb_scheduler_t *scheduler)
{
    return !scheduler || scheduler->head == NULL;
}
