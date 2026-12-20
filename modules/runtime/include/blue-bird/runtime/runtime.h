#ifndef BB_RUNTIME_H
#define BB_RUNTIME_H

#ifdef __cplusplus
extern "C" {
#endif


#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>

#include "blue-bird/utils/platform.h"

#include "blue-bird/runtime/task.h"
#include "blue-bird/runtime/event.h"

typedef struct bb_runtime bb_runtime_t;

bb_runtime_t *bb_runtime_default(void);

bb_runtime_t *bb_runtime_create(void);

/*
 * Destroys the runtime and finalises every task still owned by it.
 *
 * May be called from a task callback (run or cleanup) while the runtime is
 * dispatching: the teardown is then deferred until the outermost
 * bb_runtime_tick()/bb_runtime_run() returns, and tasks that had not run yet
 * are not run. Calling it again meanwhile, or from a cleanup callback during
 * the teardown, is a no-op. Not thread-safe.
 *
 * Tasks still pending are finalised with BB_TASK_RES_SHUTDOWN. Their cleanup
 * callbacks may call back into the runtime, with limits: creating tasks
 * (schedule/watch/interval/timeout) returns NULL, and bb_runtime_cancel_task()
 * / bb_runtime_unwatch_fd() only fire the cleanup of tasks that have not been
 * torn down yet; the order between tasks is unspecified, so an owner must drop
 * its pointer to a task in that task's own cleanup.
 */
void bb_runtime_destroy(bb_runtime_t *runtime);

void bb_runtime_run(bb_runtime_t *runtime);

void bb_runtime_set_running(bb_runtime_t *runtime); // For direct tick control

/* May be called from another thread to request that bb_runtime_run() exits. */
void bb_runtime_stop(bb_runtime_t *runtime);

/* Thread-safe snapshot of the runtime's run state. */
bool bb_runtime_is_running(bb_runtime_t *runtime);

void bb_runtime_tick(bb_runtime_t *runtime);

bb_task_t *bb_runtime_schedule_ex(bb_runtime_t *runtime, const bb_task_config_t *config);

int bb_runtime_cancel_task(bb_runtime_t *runtime, bb_task_t *task);

bb_task_t *bb_runtime_watch_fd_ex(bb_runtime_t *runtime, bb_socket_t fd, int events, bb_watch_mode_t mode, const bb_task_config_t *config);

int bb_runtime_unwatch_fd(bb_runtime_t *runtime, bb_socket_t fd);

bb_task_t *bb_runtime_set_interval_ex(bb_runtime_t *runtime, uint64_t interval_ms, const bb_task_config_t *config);

bb_task_t *bb_runtime_set_timeout_ex(bb_runtime_t *runtime, uint64_t timeout_ms, const bb_task_config_t *config);

bool bb_runtime_is_empty(bb_runtime_t *runtime);


static inline bb_task_t *bb_runtime_schedule(bb_runtime_t *runtime, bb_task_cb callback, void *userdata)
{
    return bb_runtime_schedule_ex(runtime, &(bb_task_config_t) {
        .run = callback,
        .userdata = userdata
    });
}

static inline bb_task_t *bb_runtime_watch_fd(bb_runtime_t *runtime, bb_socket_t fd, int events, bb_watch_mode_t mode, bb_task_cb callback, void *userdata)
{
    return bb_runtime_watch_fd_ex(runtime, fd, events, mode, &(bb_task_config_t) {
        .run = callback,
        .userdata = userdata
    });
}

static inline bb_task_t *bb_runtime_set_interval(bb_runtime_t *runtime, uint64_t interval_ms, bb_task_cb callback, void *userdata)
{
    return bb_runtime_set_interval_ex(runtime, interval_ms, &(bb_task_config_t) {
        .run = callback,
        .userdata = userdata
    });
}

static inline bb_task_t *bb_runtime_set_timeout(bb_runtime_t *runtime, uint64_t timeout_ms, bb_task_cb callback, void *userdata)
{
    return bb_runtime_set_timeout_ex(runtime, timeout_ms, &(bb_task_config_t) {
        .run = callback,
        .userdata = userdata
    });
}

static inline void bb_runtime_run_default(void)
{
    bb_runtime_run(bb_runtime_default());
}


#ifdef __cplusplus
}
#endif

#endif
