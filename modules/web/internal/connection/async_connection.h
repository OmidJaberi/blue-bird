#ifndef BB_CONNECTION_ASYNC_TASKS_H
#define BB_CONNECTION_ASYNC_TASKS_H

#include "blue-bird/runtime/runtime.h"
#include "blue-bird/error/error.h"
#include "connection.h"

//Disconnect
typedef void (*bb_async_close_fn)(void *userdata);

//Write
typedef void (*bb_async_callback_t)(bb_task_t *, void *);

//Read
typedef enum {
    BB_READ_MORE,
    BB_READ_DONE,
    BB_READ_ERROR,
} bb_read_result_t;

typedef struct {
    bb_read_result_t result;
    bb_error_t err;
} bb_read_status_t;

typedef bb_read_status_t (*bb_read_step_fn)(void *userdata);
typedef void (*bb_read_error_fn)(bb_error_t err, void *userdata);

typedef struct bb_async_shutdown bb_async_shutdown_t;

typedef struct bb_async_connection {
    bb_runtime_t *runtime;
    bb_connection_t *connection;

    bool disconnected;

    /* A callback dispatched by this connection (disconnect, read/write
     * completion) may destroy it. guard_depth counts the dispatchers that are
     * still on the stack and will touch the connection after the callback
     * returns; while it is non-zero bb_async_connection_destroy() tears the
     * connection down but only sets destroy_pending, and the outermost
     * dispatcher frees the memory when it unwinds. */
    unsigned guard_depth;
    bool destroy_pending;

    bb_task_t *write_task;
    int write_watch_events;    // which BB_EVENT_* the write task is currently registered for
    bool write_rewatching;     // true while cancelling+recreating write_task for a direction flip

    bb_async_callback_t write_success;
    bb_async_callback_t write_failure;

    void *write_userdata;


    bb_task_t *read_task;
    int read_watch_events;     // which BB_EVENT_* the read task is currently registered for

    bb_read_step_fn read_step;
    bb_read_error_fn read_error;

    void *read_userdata;

    bb_async_close_fn disconnect;
    void *disconnect_userdata;

    /* Non-NULL while a graceful transport shutdown is waiting on the socket
     * (see bb_async_connection_shutdown). */
    bb_async_shutdown_t *shutdown;
    bool released;   /* the owner gave the connection up (bb_async_connection_release) */

} bb_async_connection_t;

bb_async_connection_t *bb_async_connection_create(bb_runtime_t *runtime);
void bb_async_connection_destroy(bb_async_connection_t *async_conn);

void bb_async_connection_set_disconnect_callback(bb_async_connection_t *async_conn, bb_async_close_fn callback, void *userdata);

bb_async_connection_t *bb_async_connection_serve(bb_runtime_t *runtime, int port);
bb_async_connection_t *bb_async_connection_accept(bb_runtime_t *runtime, bb_socket_t server_fd);

/* Same as bb_async_connection_accept(), but immediately upgrades the
 * accepted connection to server-side TLS (see bb_connection_upgrade_to_tls()).
 * The connection starts life in BB_CONNECTION_HANDSHAKE; the read task
 * created via bb_async_connection_create_read_task() drives the
 * handshake transparently before any HTTP/WebSocket bytes are seen. */
bb_async_connection_t *bb_async_connection_accept_tls(bb_runtime_t *runtime, bb_socket_t server_fd, bb_tls_context_t *tls_ctx);

bb_async_connection_t *bb_async_connection_connect(bb_runtime_t *runtime, const char *host, const char *port_str);
/*
 * For outbound TLS, call bb_connection_upgrade_to_tls_client() on the
 * returned connection before creating its read task. That task starts on
 * WRITE readiness, completes a pending TCP connect, then drives SSL_connect;
 * it switches to READ/WRITE as requested by the TLS transport. Its read_step
 * callback is not invoked with application data until the handshake succeeds.
 */
void bb_async_connection_close(bb_async_connection_t *async_conn);

/*
 * Graceful close. Stops the owner's read/write tasks, then finishes the
 * transport-level shutdown before closing: for TLS that is the close_notify
 * exchange, driven by socket readiness so a full send buffer or a slow peer
 * neither loses the alert nor blocks the loop. The connection is closed -- and
 * the disconnect callback runs, exactly as for bb_async_connection_close() --
 * when the exchange completes, the peer turns out to be gone, or `timeout_ms`
 * passes, whichever comes first. Plain TCP closes at once.
 *
 * Unsent data in the write buffer is dropped: flush before calling. Calling
 * bb_async_connection_close() or _destroy() meanwhile aborts the shutdown and
 * closes immediately.
 */
void bb_async_connection_shutdown(bb_async_connection_t *async_conn, uint32_t timeout_ms);

/*
 * Like bb_async_connection_shutdown(), for an owner that is done with the
 * connection: ownership passes to the runtime, the disconnect callback is
 * dropped, and the connection frees itself when the shutdown ends (or the
 * runtime is destroyed). The pointer must not be used afterwards. Plain TCP is
 * simply destroyed.
 */
void bb_async_connection_release(bb_async_connection_t *async_conn, uint32_t timeout_ms);

bb_error_t bb_async_connection_create_write_task(bb_async_connection_t *async_conn, bb_async_callback_t success, bb_async_callback_t failure, void *userdata);
bb_error_t bb_async_connection_create_read_task(bb_async_connection_t *async_conn, bb_read_step_fn read_step, bb_read_error_fn read_error, void *userdata);

void bb_async_connection_pause_read(bb_async_connection_t *async_conn);

#endif // BB_CONNECTION_ASYNC_TASKS_H
