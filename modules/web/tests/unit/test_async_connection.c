#include "connection/async_connection.h"
#include "blue-bird/runtime/runtime.h"

#include <blue-bird/error/assert.h>
#include <blue-bird/utils/platform.h>
#include <stdio.h>

#if !defined(_WIN32)
#include <unistd.h>
#endif

static bb_read_status_t dummy_read_step(void *userdata)
{
    (void)userdata;

    bb_read_status_t status;
    status.result = BB_READ_DONE;
    return status;
}

static void dummy_error(bb_error_t err, void *userdata)
{
    (void)err;
    (void)userdata;
}

static void dummy_callback(bb_task_t *task, void *userdata)
{
    (void)task;
    (void)userdata;
}

static volatile int disconnect_called;

static void disconnect_callback(void *userdata)
{
    (void)userdata;
    disconnect_called++;
}

/* A disconnect callback that destroys the connection it fires on, the way a
 * WebSocket close callback tears its session down. */
static void destroying_disconnect_callback(void *userdata)
{
    bb_async_connection_t *conn = userdata;
    disconnect_called++;
    bb_async_connection_destroy(conn);
    bb_async_connection_destroy(conn);   /* a second destroy must be a no-op */
}

static void async_connection_create_test(void)
{
    printf("\tTesting async connection creation...\n");

    bb_runtime_t *runtime = bb_runtime_create();

    bb_async_connection_t *conn =
        bb_async_connection_create(runtime);

    BB_ASSERT(conn != NULL);
    BB_ASSERT(conn->runtime == runtime);
    BB_ASSERT(conn->connection == NULL);
    BB_ASSERT(conn->read_task == NULL);
    BB_ASSERT(conn->write_task == NULL);

    bb_async_connection_destroy(conn);
    bb_runtime_destroy(runtime);
}

static void async_connection_null_runtime_test(void)
{
    printf("\tTesting NULL runtime...\n");

    BB_ASSERT(bb_async_connection_create(NULL) == NULL);
}

static void async_connection_close_empty_test(void)
{
    printf("\tTesting close without connection...\n");

    bb_runtime_t *runtime = bb_runtime_create();

    bb_async_connection_t *conn =
        bb_async_connection_create(runtime);

    bb_async_connection_close(conn);

    bb_async_connection_destroy(conn);
    bb_runtime_destroy(runtime);
}

static void async_connection_write_task_invalid_test(void)
{
    printf("\tTesting invalid write task creation...\n");

    bb_runtime_t *runtime = bb_runtime_create();

    bb_async_connection_t *conn =
        bb_async_connection_create(runtime);

    BB_ASSERT(BB_FAILED(
        bb_async_connection_create_write_task(
            conn,
            dummy_callback,
            dummy_callback,
            NULL)));

    bb_async_connection_destroy(conn);
    bb_runtime_destroy(runtime);
}

static void async_connection_read_task_invalid_test(void)
{
    printf("\tTesting invalid read task creation...\n");

    bb_runtime_t *runtime = bb_runtime_create();

    bb_async_connection_t *conn =
        bb_async_connection_create(runtime);

    BB_ASSERT(BB_FAILED(
        bb_async_connection_create_read_task(
            conn,
            dummy_read_step,
            dummy_error,
            NULL)));

    bb_async_connection_destroy(conn);
    bb_runtime_destroy(runtime);
}

static void async_connection_close_test(void)
{
    printf("\tTesting async connection close...\n");

    bb_socket_t fds[2];
    BB_ASSERT(socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);

    bb_runtime_t *runtime = bb_runtime_create();

    bb_async_connection_t *conn =
        bb_async_connection_create(runtime);

    conn->connection = bb_connection_create(fds[0]);

    bb_async_connection_close(conn);

    BB_ASSERT(conn->connection == NULL);
    BB_ASSERT(conn->read_task == NULL);
    BB_ASSERT(conn->write_task == NULL);

    bb_socket_close(fds[1]);

    bb_async_connection_destroy(conn);
    bb_runtime_destroy(runtime);
}

static void async_disconnect_callback_test(void)
{
    printf("\tTesting disconnect callback...\n");

    disconnect_called = 0;

    bb_runtime_t *runtime =
        bb_runtime_create();

    bb_async_connection_t *conn =
        bb_async_connection_create(runtime);

    bb_async_connection_set_disconnect_callback(
        conn,
        disconnect_callback,
        NULL);

    bb_async_connection_close(conn);

    BB_ASSERT(disconnect_called == 1);

    bb_async_connection_destroy(conn);
    bb_runtime_destroy(runtime);
}

static void async_disconnect_only_once_test(void)
{
    printf("\tTesting disconnect callback fires once...\n");

    disconnect_called = 0;

    bb_runtime_t *runtime = bb_runtime_create();

    bb_async_connection_t *conn = bb_async_connection_create(runtime);

    bb_async_connection_set_disconnect_callback(conn, disconnect_callback, NULL);

    bb_async_connection_close(conn);
    bb_async_connection_close(conn);

    BB_ASSERT(disconnect_called == 1);

    bb_async_connection_destroy(conn);
    bb_runtime_destroy(runtime);
}

/* close() runs the disconnect callback, which destroys the connection: the
 * connection must be freed exactly once (no use-after-free, no leak). */
static void async_close_with_destroying_callback_test(void)
{
    printf("\tTesting disconnect callback that destroys the connection (close)...\n");

    disconnect_called = 0;

    bb_runtime_t *runtime = bb_runtime_create();
    bb_async_connection_t *conn = bb_async_connection_create(runtime);

    bb_async_connection_set_disconnect_callback(conn, destroying_disconnect_callback, conn);

    bb_async_connection_close(conn);

    BB_ASSERT(disconnect_called == 1);

    bb_runtime_destroy(runtime);
}

/* destroy() runs the disconnect callback, which destroys the connection again:
 * the connection must not be freed twice. */
static void async_destroy_with_destroying_callback_test(void)
{
    printf("\tTesting disconnect callback that destroys the connection (destroy)...\n");

    disconnect_called = 0;

    bb_runtime_t *runtime = bb_runtime_create();
    bb_async_connection_t *conn = bb_async_connection_create(runtime);

    bb_async_connection_set_disconnect_callback(conn, destroying_disconnect_callback, conn);

    bb_async_connection_destroy(conn);

    BB_ASSERT(disconnect_called == 1);

    bb_runtime_destroy(runtime);
}


#if !defined(_WIN32)

typedef struct
{
    int fired;
    int timer_fired;
} reuse_probe_t;

static void reuse_probe_fd_event(bb_task_t *task, void *userdata)
{
    (void)task;
    ((reuse_probe_t *)userdata)->fired++;
}

static void reuse_probe_timer(bb_task_t *task, void *userdata)
{
    (void)task;
    ((reuse_probe_t *)userdata)->timer_fired++;
}

/*
 * The watchers must be deregistered while the descriptor is still open. epoll
 * keys its kernel-side registration to the open file, so if the fd number is
 * closed first the deregistration fails and the entry survives whenever another
 * descriptor (a dup(), a forked child) still refers to the file. Its events are
 * then reported under the old number, which the next connection reuses.
 *
 * Emulate that: keep a dup() of the fd alive, close the connection, give the
 * freed number to an unrelated socket that is being watched, and make the old
 * peer send data. The unrelated socket must see nothing.
 */
static void async_close_deregisters_before_fd_close_test(void)
{
    printf("\tTesting close deregisters the fd before closing it (no stale readiness)...\n");

    bb_socket_t pair[2];
    BB_ASSERT(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);

    bb_runtime_t *runtime = bb_runtime_create();
    bb_runtime_set_running(runtime);

    bb_async_connection_t *conn = bb_async_connection_create(runtime);
    conn->connection = bb_connection_create(pair[0]);
    BB_ASSERT(!BB_FAILED(bb_async_connection_create_read_task(conn, dummy_read_step, dummy_error, NULL)));

    int keep = dup(pair[0]);   /* keeps the open file (and any epoll entry) alive */
    BB_ASSERT(keep >= 0);

    int old_number = pair[0];
    bb_async_connection_close(conn);

    /* An unrelated socket takes over the freed descriptor number. */
    bb_socket_t other[2];
    BB_ASSERT(socketpair(AF_UNIX, SOCK_STREAM, 0, other) == 0);
    if (other[0] != old_number)   /* normally the lowest free number is the one just freed */
    {
        BB_ASSERT(dup2(other[0], old_number) == old_number);
        bb_socket_close(other[0]);
    }

    reuse_probe_t probe = {0};
    BB_ASSERT(bb_runtime_watch_fd_ex(runtime, old_number, BB_EVENT_READ, BB_WATCH_PERSISTENT,
                                     &(bb_task_config_t){ .run = reuse_probe_fd_event, .userdata = &probe }) != NULL);
    BB_ASSERT(bb_runtime_set_timeout(runtime, 50, reuse_probe_timer, &probe) != NULL);

    /* Data from the old peer: with a stale registration it wakes epoll up. */
    BB_ASSERT(write(pair[1], "x", 1) == 1);

    /* A stale registration makes every tick return at once, so bound the loop
     * by the timer rather than by a small tick count. */
    for (int i = 0; i < 1000000 && probe.timer_fired == 0; i++)
    {
        bb_runtime_tick(runtime);
    }

    BB_ASSERT(probe.fired == 0);
    BB_ASSERT(probe.timer_fired == 1);

    close(keep);
    bb_socket_close(pair[1]);
    bb_socket_close(other[1]);
    bb_socket_close(old_number);
    bb_async_connection_destroy(conn);
    bb_runtime_destroy(runtime);
}

#endif /* !_WIN32 */

int main(void)
{
    printf("Running async connection unit tests...\n");

    async_connection_create_test();
    async_connection_null_runtime_test();
    async_connection_close_empty_test();
    async_connection_write_task_invalid_test();
    async_connection_read_task_invalid_test();
    async_connection_close_test();
    async_disconnect_callback_test();
    async_disconnect_only_once_test();
    async_close_with_destroying_callback_test();
    async_destroy_with_destroying_callback_test();
#if !defined(_WIN32)
    async_close_deregisters_before_fd_close_test();
#endif

    printf("All async connection tests passed.\n");

    return 0;
}
