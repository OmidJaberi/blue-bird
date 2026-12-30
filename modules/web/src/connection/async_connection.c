#include "blue-bird/log/log.h"

#include "connection/async_connection.h"
#include "blue-bird/web/error.h"

bb_async_connection_t *bb_async_connection_create(bb_runtime_t *runtime)
{
    if (runtime == NULL)
        return NULL;

    bb_async_connection_t *async_conn = calloc(1, sizeof(*async_conn));
    if (async_conn == NULL)
        return NULL;

    async_conn->runtime = runtime;
    async_conn->disconnected = false;
    async_conn->read_watch_events = BB_EVENT_READ;
    async_conn->write_watch_events = BB_EVENT_WRITE;
    async_conn->write_rewatching = false;
    return async_conn;
}

/*
 * Callback re-entrancy guard.
 *
 * The disconnect callback (and the read/write completion callbacks) are
 * allowed to destroy the connection that is invoking them -- a WebSocket
 * close callback does exactly that to tear its session down. The code that
 * dispatched the callback usually keeps using the connection afterwards, so
 * freeing it from inside the callback leaves that code holding a dangling
 * pointer (and an outer bb_async_connection_destroy() would free it twice).
 *
 * Every entry point that can run such a callback brackets the dispatch with
 * _bb_async_guard_enter()/_bb_async_guard_leave(). While a guard is held,
 * destroy only marks the connection; the last guard to leave frees it.
 */
static void _bb_async_guard_enter(bb_async_connection_t *async_conn)
{
    async_conn->guard_depth++;
}

/* Returns true if the connection was freed: the caller must not touch it. */
static bool _bb_async_guard_leave(bb_async_connection_t *async_conn)
{
    if (--async_conn->guard_depth == 0 && async_conn->destroy_pending)
    {
        free(async_conn);
        return true;
    }
    return false;
}

void bb_async_connection_destroy(bb_async_connection_t *async_conn)
{
    if (!async_conn || async_conn->destroy_pending)
    {
        return;
    }

    async_conn->destroy_pending = true;

    _bb_async_guard_enter(async_conn);
    bb_async_connection_close(async_conn);
    _bb_async_guard_leave(async_conn);
}

void bb_async_connection_set_disconnect_callback(bb_async_connection_t *async_conn, bb_async_close_fn callback, void *userdata)
{
    if (!async_conn)
    {
        return;
    }
    async_conn->disconnect = callback;
    async_conn->disconnect_userdata = userdata;
}

/*
 * Stops watching the descriptor. Must run while the fd is still open: the poller
 * deregisters by fd number, and once the number has been closed the kernel-side
 * registration may survive (epoll keeps an entry as long as another descriptor
 * -- a dup(), a forked child -- still refers to the same open file), and the
 * number may be handed out again, so stale readiness would then be delivered to
 * whichever connection reuses it.
 */
static void _bb_async_connection_cancel_tasks(bb_async_connection_t *async_conn)
{
    if (async_conn->read_task)
    {
        bb_runtime_cancel_task(async_conn->runtime, async_conn->read_task);
    }

    if (async_conn->write_task)
    {
        bb_runtime_cancel_task(async_conn->runtime, async_conn->write_task);
    }
}

static void _bb_async_connection_handle_disconnect(bb_async_connection_t *async_conn)
{
    if (!async_conn || async_conn->disconnected)
    {
        return;
    }

    async_conn->disconnected = true;

    _bb_async_connection_cancel_tasks(async_conn);

    if (async_conn->disconnect)
    {
        async_conn->disconnect(async_conn->disconnect_userdata);
    }
}

bb_async_connection_t *bb_async_connection_serve(bb_runtime_t *runtime, int port)
{
    bb_async_connection_t *async_conn = bb_async_connection_create(runtime);
    if (!async_conn)
    {
        return NULL;
    }
    async_conn->connection = bb_connection_serve(port);
    if (!async_conn->connection)
    {
        bb_async_connection_destroy(async_conn);
        return NULL;
    }
    return async_conn;
}

bb_async_connection_t *bb_async_connection_accept(bb_runtime_t *runtime, bb_socket_t server_fd)
{
    bb_async_connection_t *async_conn = bb_async_connection_create(runtime);
    if (!async_conn)
    {
        return NULL;
    }
    async_conn->connection = bb_connection_accept(server_fd);
    if (!async_conn->connection)
    {
        bb_async_connection_destroy(async_conn);
        return NULL;
    }
    return async_conn;
}

bb_async_connection_t *bb_async_connection_accept_tls(bb_runtime_t *runtime, bb_socket_t server_fd, bb_tls_context_t *tls_ctx)
{
    bb_async_connection_t *async_conn = bb_async_connection_create(runtime);
    if (!async_conn)
    {
        return NULL;
    }
    async_conn->connection = bb_connection_accept(server_fd);
    if (!async_conn->connection)
    {
        bb_async_connection_destroy(async_conn);
        return NULL;
    }
    if (bb_connection_upgrade_to_tls(async_conn->connection, tls_ctx) != 0)
    {
        bb_async_connection_destroy(async_conn);
        return NULL;
    }
    return async_conn;
}

bb_async_connection_t *bb_async_connection_connect(bb_runtime_t *runtime, const char *host, const char *port_str)
{
    bb_async_connection_t *async_conn = bb_async_connection_create(runtime);
    if (!async_conn)
    {
        return NULL;
    }
    async_conn->connection = bb_connection_connect_nonblocking(host, port_str);
    if (!async_conn->connection)
    {
        bb_async_connection_destroy(async_conn);
        return NULL;
    }
    return async_conn;
}


/* --------------------------------------------------------------------- */
/* Graceful shutdown                                                     */
/* --------------------------------------------------------------------- */

/*
 * The shutdown waits on up to two runtime tasks: a one-shot watcher for the
 * readiness the transport asked for, and a deadline timer. Their cleanup
 * callbacks must be able to run in any order and after the connection object
 * is gone (runtime teardown, a destroy mid-shutdown), so they only ever touch
 * this small reference-counted record, never the connection itself. The record
 * is shared by the connection (one reference) and each live task.
 */
struct bb_async_shutdown {
    bb_async_connection_t *async_conn;   /* NULL once detached from the connection */
    bb_task_t *watcher;
    bb_task_t *timer;
    bool release;                        /* the owner gave the connection up */
    int refs;
};

static void _bb_shutdown_unref(bb_async_shutdown_t *s)
{
    if (--s->refs == 0)
    {
        free(s);
    }
}

/* Aborts a shutdown in progress (if any); cleanups clear the task pointers. */
static void _bb_async_shutdown_cancel(bb_async_connection_t *async_conn)
{
    bb_async_shutdown_t *s = async_conn->shutdown;

    if (!s)
    {
        return;
    }

    async_conn->shutdown = NULL;
    s->async_conn = NULL;

    if (s->watcher)
    {
        bb_runtime_cancel_task(async_conn->runtime, s->watcher);
    }
    if (s->timer)
    {
        bb_runtime_cancel_task(async_conn->runtime, s->timer);
    }

    _bb_shutdown_unref(s);   /* the connection's reference */
}

static void _bb_async_shutdown_finish(bb_async_connection_t *async_conn, bool release)
{
    _bb_async_shutdown_cancel(async_conn);

    if (release)
    {
        bb_async_connection_destroy(async_conn);
    }
    else
    {
        bb_async_connection_close(async_conn);
    }
}

static void _bb_shutdown_watch_cleanup(bb_task_t *task, void *userdata, bb_task_result_t result)
{
    (void) result;
    bb_async_shutdown_t *s = userdata;

    if (s->watcher == task)    /* a newer watcher may already have replaced it */
    {
        s->watcher = NULL;
    }
    _bb_shutdown_unref(s);
}

static void _bb_shutdown_timer_cleanup(bb_task_t *task, void *userdata, bb_task_result_t result)
{
    bb_async_shutdown_t *s = userdata;

    if (s->timer == task)
    {
        s->timer = NULL;
    }

    /* The runtime is going away while a released connection is still waiting:
     * nobody else will ever free it. */
    if (result == BB_TASK_RES_SHUTDOWN && s->async_conn && s->release)
    {
        bb_async_connection_t *async_conn = s->async_conn;

        _bb_async_shutdown_cancel(async_conn);
        bb_async_connection_destroy(async_conn);
    }

    _bb_shutdown_unref(s);
}

static void _bb_shutdown_deadline(bb_task_t *task, void *userdata)
{
    (void) task;
    bb_async_shutdown_t *s = userdata;

    if (s->async_conn)
    {
        _bb_async_shutdown_finish(s->async_conn, s->release);
    }
}

static void _bb_async_shutdown_step(bb_async_shutdown_t *s);

static void _bb_shutdown_ready(bb_task_t *task, void *userdata)
{
    (void) task;
    bb_async_shutdown_t *s = userdata;

    if (s->async_conn)
    {
        _bb_async_shutdown_step(s);
    }
}

/* Runs the transport's shutdown step; waits for the socket if it asks to. */
static void _bb_async_shutdown_step(bb_async_shutdown_t *s)
{
    bb_async_connection_t *async_conn = s->async_conn;
    bool release = s->release;

    bb_transport_status_t status = bb_connection_shutdown_step(async_conn->connection);
    int events = 0;

    if (status == BB_TRANSPORT_WANT_WRITE)
    {
        events = BB_EVENT_WRITE;
    }
    else if (status == BB_TRANSPORT_WANT_READ)
    {
        events = BB_EVENT_READ;
    }

    if (events != 0)
    {
        bb_task_t *watcher = bb_runtime_watch_fd_ex(async_conn->runtime, async_conn->connection->fd, events, BB_WATCH_ONESHOT, &(bb_task_config_t) {
            .run = _bb_shutdown_ready,
            .cleanup = _bb_shutdown_watch_cleanup,
            .userdata = s
        });

        if (watcher)
        {
            s->refs++;
            s->watcher = watcher;
            return;
        }
        /* Cannot wait: close with what has been done so far. */
    }

    _bb_async_shutdown_finish(async_conn, release);
}

static void _bb_async_shutdown_begin(bb_async_connection_t *async_conn, uint32_t timeout_ms, bool release)
{
    if (!async_conn)
    {
        return;
    }

    /* A released connection never talks to its former owner again. */
    if (release)
    {
        async_conn->disconnect = NULL;
        async_conn->disconnect_userdata = NULL;
    }

    if (async_conn->shutdown)
    {
        /* Already under way; a later release just takes over the ownership. */
        if (release)
        {
            async_conn->shutdown->release = true;
            async_conn->released = true;
            async_conn->disconnect = NULL;
            async_conn->disconnect_userdata = NULL;
        }
        return;
    }

    if (async_conn->disconnected || async_conn->destroy_pending || !async_conn->connection)
    {
        if (release)
        {
            bb_async_connection_destroy(async_conn);
        }
        return;
    }

    /* First attempt right away: plain TCP, a handshake that never finished, a
     * peer that is already gone and an idle TLS socket all end here with no
     * event-loop work at all. */
    bb_transport_status_t status = bb_connection_shutdown_step(async_conn->connection);

    if (status != BB_TRANSPORT_WANT_WRITE && status != BB_TRANSPORT_WANT_READ)
    {
        if (release)
        {
            bb_async_connection_destroy(async_conn);
        }
        else
        {
            bb_async_connection_close(async_conn);
        }
        return;
    }

    bb_async_shutdown_t *s = calloc(1, sizeof(*s));

    if (s)
    {
        s->async_conn = async_conn;
        s->release = release;
        s->refs = 1;

        s->timer = bb_runtime_set_timeout_ex(async_conn->runtime, timeout_ms, &(bb_task_config_t) {
            .run = _bb_shutdown_deadline,
            .cleanup = _bb_shutdown_timer_cleanup,
            .userdata = s
        });

        if (s->timer)
        {
            s->refs++;
            async_conn->shutdown = s;
        }
        else
        {
            free(s);
            s = NULL;
        }
    }

    if (!s)
    {
        /* No deadline, no wait: close with what the first step achieved. */
        if (release)
        {
            bb_async_connection_destroy(async_conn);
        }
        else
        {
            bb_async_connection_close(async_conn);
        }
        return;
    }

    /* The owner's tasks are done; only the shutdown touches the socket now. */
    _bb_async_connection_cancel_tasks(async_conn);

    if (release)
    {
        async_conn->released = true;
        async_conn->disconnect = NULL;
        async_conn->disconnect_userdata = NULL;
    }

    /* Re-run the step through the common path, which arms the first wait. The
     * step already ran once above; running it again is harmless (OpenSSL's
     * SSL_shutdown is designed to be called repeatedly). */
    _bb_async_shutdown_step(s);
}

void bb_async_connection_shutdown(bb_async_connection_t *async_conn, uint32_t timeout_ms)
{
    _bb_async_shutdown_begin(async_conn, timeout_ms, false);
}

void bb_async_connection_release(bb_async_connection_t *async_conn, uint32_t timeout_ms)
{
    _bb_async_shutdown_begin(async_conn, timeout_ms, true);
}

void bb_async_connection_close(bb_async_connection_t *async_conn)
{
    if (!async_conn)
    {
        return;
    }

    _bb_async_guard_enter(async_conn);

    /* An immediate close overrides a graceful one in progress. */
    _bb_async_shutdown_cancel(async_conn);

    /* Order matters: deregister from the poller, then close the fd, and only
     * then tell the owner (whose callback may open sockets that reuse the fd). */
    _bb_async_connection_cancel_tasks(async_conn);

    bb_connection_destroy(async_conn->connection);
    async_conn->connection = NULL;

    _bb_async_connection_handle_disconnect(async_conn);

    /* The disconnect callback may have destroyed us; this frees it if so. */
    _bb_async_guard_leave(async_conn);
}

static void _bb_write_task_cleanup(bb_task_t *task, void *userdata, bb_task_result_t result)
{
    (void) task;
    (void) result;
    bb_async_connection_t *async_conn = userdata;
    async_conn->write_task = NULL;

    // While flipping the watched direction (see _bb_async_connection_rewatch_write),
    // the old task is cancelled purely to be replaced by a new one for the
    // *same* logical write operation -- write_pending must stay true, or a
    // caller racing bb_async_connection_create_write_task() in between would
    // think no write is in flight and start a duplicate one.
    if (!async_conn->write_rewatching && async_conn->connection)
    {
        async_conn->connection->write_pending = false;
    }
}

static void _bb_write_task(bb_task_t *task, void *userdata);

static void _bb_async_connection_rewatch_write(bb_async_connection_t *async_conn, int events)
{
    bb_task_t *old_task = async_conn->write_task;

    async_conn->write_rewatching = true;
    bb_runtime_cancel_task(async_conn->runtime, old_task); // synchronously invokes _bb_write_task_cleanup
    async_conn->write_rewatching = false;

    bb_task_t *task = bb_runtime_watch_fd_ex(async_conn->runtime, async_conn->connection->fd, events, BB_WATCH_PERSISTENT, &(bb_task_config_t) {
        .run = _bb_write_task,
        .userdata = async_conn,
        .cleanup = _bb_write_task_cleanup
    });

    if (!task)
    {
        // Couldn't re-arm: give up on the write rather than stalling
        // silently forever.
        async_conn->connection->write_pending = false;
        if (async_conn->write_failure)
        {
            async_conn->write_failure(NULL, async_conn->write_userdata);
        }
        return;
    }

    async_conn->write_task = task;
    async_conn->write_watch_events = events;
}

static void _bb_write_task_step(bb_task_t *task, bb_async_connection_t *async_conn)
{
    if (!async_conn->connection)
    {
        bb_runtime_cancel_task(async_conn->runtime, task);
        return;
    }
    bb_connection_t *conn = async_conn->connection;
    /* The write watch also signals completion of a nonblocking TCP connect. */
    bb_error_t err = bb_connection_complete_connect(conn);
    if (!BB_FAILED(err))
        err = bb_connection_write(conn);
    if (BB_FAILED(err))
    {
        bb_runtime_cancel_task(async_conn->runtime, task);

        if (err.code == BB_ERR_CONNECTION_CLOSED)
        {
            _bb_async_connection_handle_disconnect(async_conn);
        }

        /* The disconnect callback may have destroyed the connection and the
         * owner behind write_userdata along with it; there is nobody left to
         * report the failure to. */
        if (!async_conn->destroy_pending && !async_conn->released && async_conn->write_failure)
        {
            async_conn->write_failure(task, async_conn->write_userdata);
        }
        return;
    }

    // TLS may need the opposite readiness direction to make write
    // progress (e.g. a renegotiation needs to read while we're mid-write).
    // Flip the poller interest instead of busy-looping on the wrong event.
    int desired_events = (conn->write_io_hint == BB_CONN_IO_NEED_READ) ? BB_EVENT_READ : BB_EVENT_WRITE;
    if (desired_events != async_conn->write_watch_events)
    {
        _bb_async_connection_rewatch_write(async_conn, desired_events);
        return;
    }

    if (conn->write_data)
    {
        return;
    }

    bb_runtime_cancel_task(async_conn->runtime, task);
    if (async_conn->write_success)
    {
        async_conn->write_success(task, async_conn->write_userdata);
    }
}

static void _bb_write_task(bb_task_t *task, void *userdata)
{
    bb_async_connection_t *async_conn = userdata;
    if (!async_conn)
    {
        return;
    }

    _bb_async_guard_enter(async_conn);
    _bb_write_task_step(task, async_conn);
    _bb_async_guard_leave(async_conn);
}

bb_error_t bb_async_connection_create_write_task(bb_async_connection_t *async_conn, bb_async_callback_t success, bb_async_callback_t failure, void *userdata)
{
    if (!async_conn || !async_conn->connection)
        return BB_ERROR(BB_ERR_NULL, "No connection.");

    if (async_conn->connection->write_pending)
        return BB_SUCCESS();

    async_conn->write_success = success;
    async_conn->write_failure = failure;
    async_conn->write_userdata = userdata;

    bb_task_t *task = bb_runtime_watch_fd_ex(async_conn->runtime, async_conn->connection->fd, BB_EVENT_WRITE, BB_WATCH_PERSISTENT, &(bb_task_config_t) {
        .run = _bb_write_task,
        .userdata = async_conn,
        .cleanup = _bb_write_task_cleanup
    });

    if (!task)
    {
        return BB_ERROR(BB_ERR_ALLOC, "Failed to create task.");
    }

    // Handle existing task...
    async_conn->write_task = task;
    async_conn->write_watch_events = BB_EVENT_WRITE;
    async_conn->connection->write_pending = true;

    return BB_SUCCESS();
}

static void _bb_read_task(bb_task_t *task, void *userdata);

static void _bb_read_task_cleanup(bb_task_t *task, void *userdata, bb_task_result_t result)
{
    (void) task;
    (void) result;
    bb_async_connection_t *async_conn = userdata;
    async_conn->read_task = NULL;
}

static void _bb_async_connection_rewatch_read(bb_async_connection_t *async_conn, int events)
{
    bb_task_t *old_task = async_conn->read_task;

    bb_runtime_cancel_task(async_conn->runtime, old_task); // synchronously invokes _bb_read_task_cleanup

    bb_task_t *task = bb_runtime_watch_fd_ex(async_conn->runtime, async_conn->connection->fd, events, BB_WATCH_PERSISTENT, &(bb_task_config_t) {
        .run = _bb_read_task,
        .userdata = async_conn,
        .cleanup = _bb_read_task_cleanup
    });

    if (!task)
    {
        // Couldn't re-arm: nothing will ever drive this connection's
        // read side again, so surface it as a read error rather than
        // silently stalling.
        if (async_conn->read_error)
        {
            async_conn->read_error(BB_ERROR(BB_ERR_ALLOC, "Failed to re-arm read task."), async_conn->read_userdata);
        }
        return;
    }

    async_conn->read_task = task;
    async_conn->read_watch_events = events;
}

static void _bb_read_task_step(bb_task_t *task, bb_async_connection_t *async_conn)
{
    if (!async_conn->connection)
    {
        bb_runtime_cancel_task(async_conn->runtime, task);
        return;
    }

    bb_connection_t *conn = async_conn->connection;

    bb_error_t err = bb_connection_complete_connect(conn);
    if (!BB_FAILED(err))
    {
        err = bb_connection_read(conn);
    }
    if (BB_FAILED(err))
    {
        switch (err.code)
        {
            case BB_ERR_CONNECTION_CLOSED:
            {
                _bb_async_connection_handle_disconnect(async_conn);
                break;
            }
            default:
            {
                bb_runtime_cancel_task(async_conn->runtime, task);
                if (!async_conn->destroy_pending && !async_conn->released && async_conn->read_error)
                {
                    async_conn->read_error(err, async_conn->read_userdata);
                }
                break;
            }
        }
        return;
    }

    // TLS (handshake or in-band renegotiation) may need the opposite
    // readiness direction to make read progress. Flip the poller
    // interest instead of busy-looping on the wrong event.
    int desired_events = (conn->read_io_hint == BB_CONN_IO_NEED_WRITE) ? BB_EVENT_WRITE : BB_EVENT_READ;
    if (desired_events != async_conn->read_watch_events)
    {
        _bb_async_connection_rewatch_read(async_conn, desired_events);
        return;
    }

    // Handshake still in progress: no application data to hand to the
    // higher layer yet.
    if (conn->state == BB_CONNECTION_HANDSHAKE)
    {
        return;
    }

    bb_read_status_t status = async_conn->read_step(async_conn->read_userdata);

    /* read_step may have destroyed the connection (and its owner). */
    if (status.result == BB_READ_ERROR && !async_conn->destroy_pending && !async_conn->released && async_conn->read_error)
    {
        async_conn->read_error(status.err, async_conn->read_userdata);
    }
}

static void _bb_read_task(bb_task_t *task, void *userdata)
{
    bb_async_connection_t *async_conn = userdata;

    if (!async_conn)
    {
        return;
    }

    _bb_async_guard_enter(async_conn);
    _bb_read_task_step(task, async_conn);
    _bb_async_guard_leave(async_conn);
}

void bb_async_connection_pause_read(bb_async_connection_t *async_conn)
{
    if (!async_conn || !async_conn->read_task)
    {
        return;
    }

    bb_runtime_cancel_task(async_conn->runtime, async_conn->read_task);
    async_conn->read_task = NULL;
}

bb_error_t bb_async_connection_create_read_task(bb_async_connection_t *async_conn, bb_read_step_fn read_step, bb_read_error_fn read_error, void *userdata)
{
    if (!async_conn || !async_conn->connection)
    {
        return BB_ERROR(BB_ERR_NULL, "No connection.");
    }

    async_conn->read_step = read_step;
    async_conn->read_error = read_error;
    async_conn->read_userdata = userdata;

    if (async_conn->read_task != NULL)
    {
        return BB_SUCCESS();
    }

    int initial_events = (async_conn->connection->state == BB_CONNECTION_HANDSHAKE &&
                          async_conn->connection->read_io_hint == BB_CONN_IO_NEED_WRITE)
                             ? BB_EVENT_WRITE
                             : BB_EVENT_READ;
    bb_task_t *task = bb_runtime_watch_fd_ex(async_conn->runtime, async_conn->connection->fd, initial_events, BB_WATCH_PERSISTENT, &(bb_task_config_t) {
        .run = _bb_read_task,
        .userdata = async_conn,
        .cleanup = _bb_read_task_cleanup
    });

    if (!task)
    {
        return BB_ERROR(BB_ERR_ALLOC, "Failed to allocate task.");
    }

    async_conn->read_task = task;
    async_conn->read_watch_events = initial_events;

    return BB_SUCCESS();
}
