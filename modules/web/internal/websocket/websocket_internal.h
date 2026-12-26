#ifndef BB_INTERNAL_WEBSOCKET_H
#define BB_INTERNAL_WEBSOCKET_H

#include "blue-bird/web/websocket/websocket.h"
#include "websocket/frame.h"
#include "blue-bird/web/http/handler.h"
#include "connection/async_connection.h"
#include "transport/transport.h"
#include "blue-bird/error/error.h"
#include "blue-bird/runtime/runtime.h"

#include <stdbool.h>

#define BB_WS_MAX_MESSAGE_SIZE (64u * 1024u * 1024u)

typedef enum {
    BB_WEBSOCKET_SERVER,
    BB_WEBSOCKET_CLIENT
} bb_websocket_mode_t;

typedef struct bb_websocket {
    bb_runtime_t *runtime;
    bb_async_connection_t *async_conn;
    /* Non-NULL only while an outbound client handshake is pending.
     * Stored as void * because the task-data type is private to websocket.c. */
    void *pending_connect_data;
    bb_tls_context_t *tls_ctx;
    bb_websocket_mode_t mode;

    /* Lifecycle (see bb_ws_state_t). Zero-initialised to OPEN; a session with
     * no live connection is reported as CLOSED by bb_websocket_get_state(). */
    bb_ws_state_t state;
    bool close_sent;   /* our Close frame has been queued: send at most one */

    /* Closing handshake (see websocket.c). The connection is closed once our
     * Close frame has left the process AND the peer's Close has arrived (or the
     * session is failing the connection and need not wait for it), or when the
     * close timeout expires, whichever comes first. */
    bool close_received;      /* the peer's Close frame has been read */
    bool close_flushed;       /* our Close frame has been fully written */
    bool close_fail;          /* failing the connection: do not wait for the peer */
    uint32_t close_timeout_ms; /* 0 = BB_WS_DEFAULT_CLOSE_TIMEOUT_MS */
    bb_task_t *close_timer;   /* deadline for the handshake; cleared by its own cleanup */

    bb_ws_handler_cb handler; // message_cb
    void *message_userdata;
    bb_ws_pong_cb pong_cb;
    void *pong_userdata;
    bb_ws_close_cb close_cb;
    void *close_userdata;

    bb_task_t *heartbeat_task;
    uint32_t heartbeat_interval_ms;
    uint32_t max_missed_pongs;
    uint32_t missed_pongs;
    bool waiting_for_pong;

    /* RFC 6455 fragmented-message assembly state. Control frames may be
     * interleaved while this buffer is active. */
    uint8_t fragment_opcode;
    uint8_t *fragment_data;
    size_t fragment_length;
    size_t fragment_capacity;

    /* The message/pong/close callbacks may destroy the session that is
     * invoking them (bb_websocket_close() from a handler ends up in the
     * server's close callback, which destroys the websocket). guard_depth
     * counts the dispatchers still on the stack that will touch the websocket
     * after the callback returns; while it is non-zero bb_websocket_destroy()
     * tears the session down but only sets destroy_pending, and the outermost
     * dispatcher frees the memory when it unwinds. */
    unsigned guard_depth;
    bool destroy_pending;
} bb_websocket_t;

// Accept
char *bb_websocket_accept_key(const char *client_key);
bb_websocket_t *bb_websocket_accept(bb_async_connection_t *async_conn, bb_request_t *req, bb_response_t *res, bb_ws_handler_cb handler);

// Lifecycle
bb_websocket_t *bb_websocket_create_with_type(bb_async_connection_t *async_conn, bb_websocket_mode_t mode);

// Frame operations
bb_error_t bb_websocket_read_frames(bb_websocket_t *ws, bb_ws_frame_t *frame);
/* Internal message-fragment state machine, exposed for protocol unit tests. */
bb_error_t bb_websocket_process_data_frame(bb_websocket_t *ws, const bb_ws_frame_t *frame);

bb_error_t bb_websocket_queue_frame(bb_websocket_t *ws, const bb_ws_frame_t *frame);

void bb_ws_frame_destroy(bb_ws_frame_t *frame);

// Convenience helpers
bb_error_t bb_websocket_queue_text(bb_websocket_t *ws, const char *text);

bb_error_t bb_websocket_queue_binary(bb_websocket_t *ws, const void *data, size_t length);

bb_error_t bb_websocket_queue_ping(bb_websocket_t *ws, const void *payload, size_t length);

bb_error_t bb_websocket_queue_pong(bb_websocket_t *ws, const void *payload, size_t length);

bb_error_t bb_websocket_queue_close(bb_websocket_t *ws, uint16_t code, const char *reason);

// Async Task
bb_error_t bb_websocket_create_read_task(bb_websocket_t *ws);


#endif
