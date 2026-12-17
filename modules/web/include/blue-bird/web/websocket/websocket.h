#ifndef BB_WEBSOCKET_H
#define BB_WEBSOCKET_H

#ifdef __cplusplus
extern "C" {
#endif


#include "blue-bird/error/error.h"
#include "blue-bird/runtime/runtime.h"
#include "blue-bird/web/tls.h"

#include "message.h"

typedef struct bb_websocket bb_websocket_t;

typedef bb_error_t (*bb_ws_handler_cb)(bb_websocket_t *ws, const bb_ws_message_t *message);
typedef void (*bb_ws_connect_cb)(bb_websocket_t *ws, bb_error_t err, void *userdata);
typedef void (*bb_ws_pong_cb)(bb_websocket_t *ws, const void *payload, size_t length, void *userdata);
typedef void (*bb_ws_close_cb)(bb_websocket_t *ws, void *userdata);

// Lifecycle
bb_websocket_t *bb_websocket_create_on_runtime(bb_runtime_t *runtime);

static inline bb_websocket_t *bb_websocket_create(void)
{
    return bb_websocket_create_on_runtime(bb_runtime_default());
}

void bb_websocket_destroy(bb_websocket_t *ws);

// Connection
/* Configure trust roots for subsequent wss:// connections. Peer and host
 * verification are always enabled. Passing NULL restores system trust roots.
 * The configuration is consumed immediately and may be changed only while
 * the websocket is not connected. */
bb_error_t bb_websocket_set_tls_config(bb_websocket_t *ws, const bb_tls_client_config_t *config);
void bb_websocket_connect(bb_websocket_t *ws, const char *url, bb_ws_connect_cb connect_callback, void *userdata);

// Data
bb_error_t bb_websocket_send_text(bb_websocket_t *ws, const char *text);
/* Length-aware text send; preserves embedded NUL bytes in valid UTF-8 payloads. */
bb_error_t bb_websocket_send_text_n(bb_websocket_t *ws, const void *data, size_t length);
bb_error_t bb_websocket_send_binary(bb_websocket_t *ws, const void *data, size_t length);

// Control
bb_error_t bb_websocket_send_ping(bb_websocket_t *ws, const void *payload, size_t length);
bb_error_t bb_websocket_send_close(bb_websocket_t *ws, uint16_t code, const char *reason);

static inline bb_error_t bb_websocket_close(bb_websocket_t *ws)
{
    return bb_websocket_send_close(ws, 1000, NULL);
}

// Callbacks
void bb_websocket_set_message_callback(bb_websocket_t *ws, bb_ws_handler_cb callback, void *userdata);
void bb_websocket_set_pong_callback(bb_websocket_t *ws, bb_ws_pong_cb callback, void *userdata);

/*
 * Invoked when the underlying connection closes/disconnects (e.g. remote peer
 * dropped the connection, or a read/write error tore it down). Not invoked
 * as a result of an explicit bb_websocket_destroy() call.
 */
void bb_websocket_set_close_callback(bb_websocket_t *ws, bb_ws_close_cb callback, void *userdata);

/*
 * Enables a periodic ping heartbeat on this websocket. Every interval_ms,
 * if no frame (of any kind) has been received since the last ping was
 * sent, a ping is sent; after max_missed_pongs consecutive intervals with
 * no reply, the connection is treated as dead and torn down exactly like
 * a real disconnect (close callback fires).
 */
void bb_websocket_set_heartbeat(bb_websocket_t *ws, uint32_t interval_ms, uint32_t max_missed_pongs);


#ifdef __cplusplus
}
#endif

#endif
