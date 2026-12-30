# WebSockets

Blue-Bird provides a lightweight WebSocket implementation built on top of the asynchronous connection layer.

The same `bb_websocket_t` API is used for both client and server connections.

---

# Architecture

A WebSocket connection begins as a normal HTTP request.

When the server receives a request matching a registered WebSocket route, it performs the WebSocket handshake and creates a `bb_websocket_t` instance.

```txt
Client
   |
HTTP Upgrade Request
   |
Server
   |
Router
   |
WebSocket Route
   |
bb_websocket_t
   |
Async Connection
```

Internally, the WebSocket implementation is responsible for:

- HTTP upgrade handshake
- frame parsing
- frame generation
- message reassembly
- ping/pong handling
- connection lifecycle

---

# Server WebSocket Routes

WebSocket endpoints are registered separately from normal HTTP routes.

Example:

```c
bb_error_t echo_handler(bb_websocket_t *ws, const bb_ws_message_t *msg)
{
    if (msg->type == BB_WS_MESSAGE_TEXT)
    {
        return bb_websocket_send_text_n(ws, msg->data, msg->length);
    }

    return BB_SUCCESS();
}

bb_server_add_websocket(
    server,
    "/echo",
    echo_handler
);
```

Whenever a client connects to `/echo`, the server automatically:

1. validates the WebSocket upgrade request
2. completes the handshake
3. creates a `bb_websocket_t`
4. dispatches incoming messages to the registered handler

---

# Creating a Client

A WebSocket client is created independently of the HTTP client.

```c
bb_websocket_t *ws = bb_websocket_create();
```

To connect:

```c
bb_websocket_connect(
    ws,
    "ws://127.0.0.1:8080/echo",
    connect_callback,
    NULL // UserData, passed to callback
);
```

Connection establishment is asynchronous.

The supplied callback is invoked exactly once when the handshake succeeds or fails. If the peer closes the connection before completing the HTTP Upgrade handshake, the callback receives a connection-closed error; the close callback is reserved for sessions that were successfully established.

The client also preserves WebSocket frame bytes that arrive in the same network read as the HTTP `101 Switching Protocols` response. Server-to-client frames carrying the masking bit are rejected as protocol errors, as required by RFC 6455.

---

# Receiving Messages

Applications receive incoming messages through a message callback.

Example:

```c
bb_error_t message_handler(bb_websocket_t *ws, const bb_ws_message_t *msg)
{
    if (msg->type == BB_WS_MESSAGE_TEXT)
    {
        printf("%s\n", (const char *) msg->data);
    }

    return BB_SUCCESS();
}

bb_websocket_set_message_callback(
    ws,
    message_handler,
    NULL // UserData
);
```

Message callbacks are invoked whenever a complete WebSocket message has been received.

---

# Sending Messages

Text messages:

```c
bb_websocket_send_text(ws, "Hello");
```

For payloads represented as a pointer plus an explicit byte length (including
valid UTF-8 text containing embedded NUL bytes), use the length-aware variant:

```c
bb_websocket_send_text_n(ws, data, length);
```

Binary messages:

```c
bb_websocket_send_binary(ws, buffer, length);
```

Messages are automatically framed before transmission.

---

# Message Types

Incoming messages are represented by `bb_ws_message_t`.

```c
typedef struct
{
    bb_ws_message_type_t type;

    const void *data;
    size_t length;
} bb_ws_message_t;
```

Supported message types include:

- `BB_WS_MESSAGE_TEXT`
- `BB_WS_MESSAGE_BINARY`
- `BB_WS_MESSAGE_CLOSE`
- `BB_WS_MESSAGE_PING`
- `BB_WS_MESSAGE_PONG`

The payload is exposed through `data` and its size through `length`.

---

# Ping and Pong

Applications may send ping frames to verify connection health.

```c
bb_websocket_send_ping(ws, payload, length);
```

Pong frames can be handled through a dedicated callback.

```c
bb_websocket_set_pong_callback(
    ws,
    pong_callback,
    NULL // UserData
);
```

---

# Closing a Connection

Connections are closed with the WebSocket closing handshake.

```c
bb_websocket_close(ws);
```

or with an explicit status code and reason.

```c
bb_websocket_send_close(ws, 1000, "Normal Closure");
```

`send_close` queues the Close frame and returns; the event loop delivers it, even
when the socket is full and the Close has to wait behind earlier messages. The
connection is closed once the peer has answered with its own Close frame, or when the
close timeout expires, whichever comes first. The close callback runs when the
connection is gone.

When the peer closes first, the library echoes its Close frame and then closes the
connection, again once the echo has been written.

Protocol violations are the exception: the session sends the matching Close (1002,
1007, ...) and drops the connection as soon as it has been written, without waiting
for an answer.

## Session state

```c
bb_ws_state_t state = bb_websocket_get_state(ws);
```

| State | Meaning |
|-------|---------|
| `BB_WS_STATE_OPEN` | Messages flow in both directions. |
| `BB_WS_STATE_CLOSING` | A Close frame has been sent or received; the handshake is in progress. |
| `BB_WS_STATE_CLOSED` | The connection is gone, or was never established (a client that has not finished its handshake reads `CLOSED`). |

State only moves forward. Once a session is no longer `OPEN`:

- `send_text`, `send_binary`, `send_ping` and a second `send_close` fail with `BB_ERR_CONNECTION_CLOSED`. At most one Close frame is ever sent.
- Incoming data messages are discarded instead of being passed to the message callback (as in the browser WebSocket API), and Pings are no longer answered.

## Close timeout

A peer that never answers must not hold the connection open, so the handshake has a
deadline (5 seconds by default) that covers flushing our Close frame and, when we
started the close, waiting for the peer's.

```c
bb_websocket_set_close_timeout(ws, 2000);        // one session
bb_server_set_websocket_close_timeout(server, 2000); // sessions opened by a server afterwards
```

Over WSS the connection is shut down cleanly once the handshake completes: the TLS `close_notify` is delivered even through a full send buffer (see [TLS](tls.md#shutdown--cleanup)).

`bb_server_shutdown()` sends every session a Close (1001) and waits for the answers,
so a shutdown with live WebSocket sessions finishes as soon as the peers have replied,
or when the close timeout or the shutdown grace period runs out, whichever is first.

---

# Runtime Integration

WebSockets are fully integrated with the Blue-Bird runtime.

Each `bb_websocket_t` is associated with a runtime, either by explicitly providing one or by using the default runtime.

Example:

```c
bb_runtime_t *runtime = bb_runtime_create();

bb_websocket_t *ws = bb_websocket_create_on_runtime(runtime);

/* Or simply:
 *
 * bb_websocket_t *ws = bb_websocket_create();
 *
 * which uses the default runtime.
 */

bb_websocket_set_message_callback(
    ws,
    message_handler,
    NULL
);

bb_websocket_connect(
    ws,
    "ws://127.0.0.1:8080/echo",
    connect_callback,
    NULL
);

bb_runtime_run(runtime);
```

In a typical application, the runtime already exists before WebSocket connections are created. WebSockets remain active for as long as their associated runtime is running and are typically destroyed during application shutdown.

Server-side WebSocket connections are managed automatically by the HTTP server and use the server's runtime.

---

# Relationship with the HTTP Server

WebSocket routes are integrated directly into the HTTP server.

Incoming requests are first processed as HTTP requests.

If a request is identified as a valid WebSocket upgrade targeting a registered WebSocket route, the server upgrades the connection and transfers control to the WebSocket subsystem.

Normal HTTP routes and WebSocket routes can coexist on the same server.

---

# Design Goals

The WebSocket implementation is designed to provide:

- asynchronous operation
- lightweight message abstractions
- automatic HTTP upgrade handling
- shared runtime integration
- minimal API surface
- efficient frame processing

# Protocol validation and message handling

Blue-Bird validates incoming frames against the RFC 6455 framing rules:

- RSV bits must be zero unless an extension is negotiated (extensions are not currently negotiated).
- Only continuation, text, binary, Close, Ping, and Pong opcodes are accepted.
- Client-to-server frames must be masked; server-to-client frames must not be masked.
- Extended payload lengths must use their shortest encoding, and the high bit of a 64-bit length must be zero.
- Control frames must be final and contain no more than 125 payload bytes.
- Close payloads must have a valid status code, cannot contain a one-byte payload, and their reason must be valid UTF-8.

Fragmented text and binary messages are reassembled before the message callback runs. Continuation ordering is checked, and Ping/Pong/Close control frames may be interleaved without disturbing an in-progress fragmented message. Text messages are validated as UTF-8 after reassembly; invalid frames cause a protocol Close response (1002), while invalid text/close-reason UTF-8 uses 1007.

The send helpers currently emit complete data messages rather than exposing a public fragmented-send API. Incoming frames and reassembled messages are currently limited to 64 MiB; control-frame helpers enforce the 125-byte payload limit. Close codes and reasons are validated, and close reasons longer than 123 UTF-8 bytes are rejected rather than silently truncated.
