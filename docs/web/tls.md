# TLS, HTTPS & WSS

Blue-Bird supports TLS as an optional build-time feature, giving you HTTPS and WSS (WebSocket-over-TLS) servers using the exact same HTTP parser, router, middleware, handlers, and WebSocket code as plain HTTP/WS.

TLS is implemented as a **transport abstraction** underneath the connection layer, so nothing above it — routes, middleware, handlers, WebSocket framing — needs to know or care whether a given connection is plaintext TCP or TLS/TCP.

---

# Enabling TLS

TLS is off by default and requires OpenSSL. Enable it at configure time:

```bash
cmake .. -DBB_WITH_TLS=ON
make
```

| Build                | Behavior                                                              |
|----------------------|------------------------------------------------------------------------|
| `BB_WITH_TLS=OFF` (default) | Project builds with no OpenSSL dependency. Plain HTTP/WS work as usual. `bb_server_create_tls*()` compiles fine but always fails with `BB_ERR_TLS_UNSUPPORTED`. |
| `BB_WITH_TLS=ON`     | OpenSSL is located via `find_package(OpenSSL REQUIRED)`. HTTPS/WSS become available. |

Because the API surface is identical either way, application code that calls `bb_server_create_tls_on_runtime()` never needs `#ifdef`s — it just needs to check the returned error if TLS support wasn't compiled in.

---

# Starting an HTTPS Server

```c
#include <blue-bird/web/server.h>

bb_error_t root_handler(bb_request_t *req, bb_response_t *res)
{
    (void) req;
    bb_response_set_header(res, "Content-Type", "text/plain");
    bb_response_set_body(res, "Hello over TLS");
    return BB_SUCCESS();
}

int main(void)
{
    bb_tls_config_t tls_config = {
        .certificate_file = "cert.pem", // certificate, or full chain (leaf first)
        .private_key_file = "key.pem",
    };

    bb_error_t err;
    bb_server_t *server = bb_server_create_tls(8443, &tls_config, &err);

    if (!server)
    {
        fprintf(stderr, "Failed to start HTTPS server: %s\n", err.message);
        return 1;
    }

    bb_server_add_route(server, "GET", "/", root_handler);

    bb_server_start(server);
    bb_runtime_run_default();
    return 0;
}
```

`bb_server_add_route`, `bb_server_add_websocket`, middleware registration, and every route handler are used exactly as they are for a plain-TCP server — see [Routing](routing.md), [Middleware](middleware.md), and [WebSockets](websockets.md).

A runtime-bound variant is also available, mirroring `bb_server_create_on_runtime()`:

```c
bb_server_t *bb_server_create_tls_on_runtime(
    bb_runtime_t *runtime,
    int port,
    const bb_tls_config_t *tls_config,
    bb_error_t *out_err
);
```

---

# Certificate & Key Validation

The certificate and private key are loaded and validated **immediately**, during server creation — never deferred until the first client connects.

`bb_server_create_tls*()` returns `NULL` and fills in `out_err` if:

- the certificate file is missing or unreadable
- the private key file is missing or unreadable
- the certificate is malformed
- the private key is malformed
- the certificate and private key don't match
- the TLS context can't be initialized (e.g. TLS support wasn't compiled in)

```c
bb_error_t err;
bb_server_t *server = bb_server_create_tls(8443, &tls_config, &err);

if (!server)
{
    // err.code is one of:
    //   BB_ERR_TLS_CONFIG      - certificate/key/context problem
    //   BB_ERR_TLS_UNSUPPORTED - built without BB_WITH_TLS
    fprintf(stderr, "%s\n", err.message);
}
```

`certificate_file` may be a single leaf certificate or a full chain (PEM, leaf certificate first, intermediates following).

---

# Loading TLS Configuration from bb_config

Rather than hard-coding `cert.pem`/`key.pem`, an application typically wants the certificate and private-key paths to come from its configuration -- an environment file, a JSON config file, or environment variables merged into one. Blue-Bird's generic config loader (see [Configuration](../utils/config.md)) recognizes two well-known keys for this:

```c
#define BB_CONFIG_KEY_TLS_CERTIFICATE_FILE "tls_certificate_file"
#define BB_CONFIG_KEY_TLS_PRIVATE_KEY_FILE "tls_private_key_file"
```

A `.env` file might look like:

```
tls_certificate_file=/etc/blue-bird/cert.pem
tls_private_key_file=/etc/blue-bird/key.pem
```

Load it with `bb_config_load_env()`, then hand the resulting config straight to `bb_tls_config_from_json()` to build a `bb_tls_config_t`:

```c
#include <blue-bird/utils/bb_config.h>
#include <blue-bird/web/server.h>

bb_json_t *config = bb_json_create(BB_JSON_OBJECT);
bb_error_t err = bb_config_load_env(config, ".env");
if (BB_FAILED(err))
{
    fprintf(stderr, "Failed to load config: %s\n", err.message);
    return 1;
}

bb_tls_config_t tls_config;
err = bb_tls_config_from_json(config, &tls_config);
if (BB_FAILED(err))
{
    fprintf(stderr, "Failed to load TLS config: %s\n", err.message);
    return 1;
}

bb_server_t *server = bb_server_create_tls(8443, &tls_config, &err);
```

`bb_tls_config_from_json()` only checks that both keys are present and hold non-empty strings -- it returns `BB_ERR_TLS_CONFIG` otherwise. The `certificate_file`/`private_key_file` pointers it fills in alias strings owned by `config`, so `config` must stay alive for as long as `tls_config` (and any server created from it) is in use. Whether the paths actually point at a valid, matching certificate/key pair is still verified the usual way, during `bb_server_create_tls()`/`bb_server_create_tls_on_runtime()`.

The existing `bb_tls_config_t` struct and `bb_server_create_tls*()` functions are unchanged -- building a `bb_tls_config_t` by hand, as in the previous section, remains just as valid.

---

# WSS (WebSocket over TLS)

WebSocket routes registered with `bb_server_add_websocket()` automatically work over TLS on an HTTPS server — there is no separate "WSS route" concept. A client that completes a WebSocket upgrade handshake over an already-established TLS connection gets a normal `bb_websocket_t`, and message framing, ping/pong, and close handling all behave identically to plain `ws://`.

```c
bb_error_t echo_handler(bb_websocket_t *ws, const bb_ws_message_t *msg)
{
    if (bb_ws_message_get_type(msg) == BB_WS_MESSAGE_TEXT)
    {
        return bb_websocket_send_text_n(ws, bb_ws_message_get_data(msg), bb_ws_message_get_length(msg));
    }
    return BB_SUCCESS();
}

bb_server_t *server = bb_server_create_tls(8443, &tls_config, &err);
bb_server_add_websocket(server, "/echo", echo_handler);
```

A browser or client would connect to this endpoint with `wss://host:8443/echo`.

> **Outbound clients:** `bb_client_t` automatically selects TLS for `https://` URLs, and `bb_websocket_connect()` does the same for `wss://` URLs. Both verify the certificate chain and hostname/IP before sending application-protocol bytes. `http://` and `ws://` continue to use plain TCP.

## HTTPS Client

The client uses OpenSSL's system trust paths by default. To use a private or test CA, configure the client before executing an HTTPS request:

```c
#include <blue-bird/web/client.h>

bb_client_t *client = bb_client_create();
bb_tls_client_config_t tls_config = {
    .ca_file = "./test-ca.pem", // optional PEM CA bundle
    .ca_path = NULL             // optional directory of CA certificates
};

bb_error_t err = bb_client_set_tls_config(client, &tls_config);
if (BB_FAILED(err)) {
    /* TLS context could not be created or trust configuration was invalid. */
}

err = bb_client_get(client, "https://example.com/");
if (BB_FAILED(err)) {
    /* Includes TLS handshake and certificate verification failures. */
}

bb_client_destroy(client);
```

`bb_client_set_tls_config()` consumes the CA paths immediately while creating a reusable client TLS context; the caller does not need to keep the path strings alive. Passing `NULL` restores the default system trust paths. Peer verification cannot be disabled. The same configuration is used by synchronous and asynchronous `bb_client_t` requests. When built without `BB_WITH_TLS`, an HTTPS request fails with `BB_ERR_TLS_UNSUPPORTED` and never falls back to plaintext.

The synchronous client completes the TLS handshake on its blocking connection before `bb_client_send()`. The asynchronous client drives the handshake through the runtime's read task, honoring OpenSSL's `WANT_READ`/`WANT_WRITE` direction changes, and only schedules the HTTP write task after handshake success.

## WSS Client

`bb_websocket_connect()` accepts both `ws://` and `wss://` URLs. For `wss://`, it creates or reuses a verified client TLS context, completes the nonblocking TCP connection and TLS handshake through the runtime, and only then queues the HTTP Upgrade request. A failed TLS handshake or certificate/identity check closes the connection; it never falls back to plaintext.

```c
#include <blue-bird/web/websocket/websocket.h>

bb_websocket_t *ws = bb_websocket_create();
bb_tls_client_config_t tls_config = {
    .ca_file = "./private-ca.pem",
    .ca_path = NULL
};

bb_error_t err = bb_websocket_set_tls_config(ws, &tls_config);
if (BB_FAILED(err)) {
    /* Invalid trust configuration or TLS unavailable. */
}

bb_websocket_connect(ws, "wss://example.com/events", on_connect, userdata);
```

`bb_websocket_set_tls_config()` consumes the CA paths immediately. Passing `NULL` restores system trust roots. Configure it before connecting; changing the TLS context while connected is rejected. The WSS Upgrade response is checked for status `101`, the `Upgrade` and `Connection` tokens, and the expected `Sec-WebSocket-Accept` value before the WebSocket session is reported as connected. When built without `BB_WITH_TLS`, a `wss://` connection reports `BB_ERR_TLS_UNSUPPORTED` and does not downgrade to `ws://`.

---

# Architecture

TLS is implemented as a small transport abstraction that sits underneath `bb_connection_t`, the same layer both HTTP and WebSocket code already read and write through:

```txt
                HTTP / WebSocket
                       │
              bb_connection_t
             (read / write buffers)
                       │
               bb_transport_t
                  /        \
                 /          \
          Plain TCP     TLS/TCP
         (recv/send)   (SSL_read/write)
```

HTTP parsing, routing, middleware, and WebSocket framing only ever call `bb_connection_read()`/`bb_connection_write()`. Whether those calls end up doing `recv()`/`send()` or `SSL_read()`/`SSL_write()` is decided entirely by which transport is attached to the connection — none of that code contains OpenSSL-specific logic, or even knows OpenSSL exists.

## Handshake

A newly accepted TLS connection starts in a dedicated handshake state before it's treated as an open HTTP/WebSocket connection:

```txt
TCP accepted
      │
      ▼
TLS handshake   (BB_CONNECTION_HANDSHAKE)
      │
      ▼
HTTP / WebSocket connection   (BB_CONNECTION_READING)
```

No bytes reach the HTTP parser until the handshake completes. If it fails, the connection is closed cleanly.

## Non-Blocking I/O and Direction Flips

Everything runs on Blue-Bird's existing async runtime and event loop — TLS does not introduce a second event loop or ever block the runtime.

OpenSSL's handshake and I/O calls can require *either* read or write readiness at any point (`SSL_ERROR_WANT_READ` / `SSL_ERROR_WANT_WRITE`), regardless of which operation triggered them. For example, a read can need to wait on write-readiness mid-handshake, and a write can need to wait on read-readiness during renegotiation.

The transport layer surfaces this as a small status enum:

```c
typedef enum {
    BB_TRANSPORT_OK,
    BB_TRANSPORT_WANT_READ,
    BB_TRANSPORT_WANT_WRITE,
    BB_TRANSPORT_CLOSED,
    BB_TRANSPORT_ERROR
} bb_transport_status_t;
```

The async connection layer watches for a direction mismatch and, instead of busy-looping, flips which poller event its read/write task is registered for — waiting on `WRITE` for a read that needs it, or `READ` for a write that needs it — and resumes the original operation once that readiness fires.

## Outbound Client Handshake State

The internal connection layer exposes `bb_connection_upgrade_to_tls_client()` for attaching a client TLS transport to a nonblocking TCP connection. It accepts the verified TLS client context and the original hostname (used for certificate identity verification and SNI). The connection enters `BB_CONNECTION_HANDSHAKE` and starts with a write-readiness hint so the async driver can send the ClientHello.

Create the async read task after the upgrade. It initially watches for write readiness, checks `SO_ERROR` to finish a pending TCP connect, and then calls the transport handshake. Subsequent `WANT_READ`/`WANT_WRITE` results switch the watched event without spinning. The read callback does not receive application data until the handshake succeeds. `bb_connection_write()` rejects application writes while the connection remains in the handshake state, preventing HTTP or WebSocket bytes from preceding the TLS handshake.

`bb_client_t` uses this capability for `https://` URLs, and `bb_websocket_connect()` uses it for `wss://` URLs. Both asynchronous paths complete the handshake before scheduling their application-protocol write. The HTTP client also supports a synchronous handshake on its blocking connection.

## Partial Writes & Backpressure

Blue-Bird's existing output-buffering/backpressure mechanism remains authoritative. A partial `SSL_write()` (e.g. 3 KB written out of 10 KB requested) leaves the remaining bytes queued exactly as a partial plain-TCP `send()` would — no bytes are discarded, and the write resumes from where it left off once the connection is writable again.

## Shutdown & Cleanup

Connection teardown always releases the transport (`SSL *`), the socket, and connection buffers, in that order, regardless of which transport was in use.

### Graceful shutdown (`close_notify`)

A TLS session is ended by exchanging `close_notify` alerts, so a peer can tell an orderly close from a truncated stream. The transport's shutdown is a non-blocking *step* that can be repeated whenever the socket reports the readiness the previous step asked for:

| Status | Meaning |
|--------|---------|
| `BB_TRANSPORT_OK` | Both alerts exchanged, or there was no established session to close. |
| `BB_TRANSPORT_WANT_WRITE` | Our alert is only partly written (the send buffer is full): retry when the socket is writable. |
| `BB_TRANSPORT_WANT_READ` | Our alert is out; the peer's has not arrived yet. |
| `BB_TRANSPORT_CLOSED` | The peer is already gone (reset or EOF): nothing more can be exchanged. |
| `BB_TRANSPORT_ERROR` | Fatal. |

While waiting for the peer's alert, application data it sends in the meantime is read and discarded (`SSL_read()` is used for that phase, because OpenSSL 3's `SSL_shutdown()` fails on such data). `SSL_shutdown()` is never called after a fatal error.

The async connection layer drives these steps with two helpers:

- `bb_async_connection_shutdown(conn, timeout_ms)` stops the owner's read/write tasks, runs the steps as the socket becomes ready, and closes the connection when the exchange completes, the peer turns out to be gone, or `timeout_ms` passes. The disconnect callback then runs exactly as for `bb_async_connection_close()`.
- `bb_async_connection_release(conn, timeout_ms)` does the same for an owner that is finished with the connection: ownership passes to the runtime, which frees it when the shutdown ends (or when the runtime is destroyed).

On plain TCP both close immediately. Unsent data in the write buffer is not flushed by either: write first, then shut down. Calling `bb_async_connection_close()` or `_destroy()` during a shutdown aborts it and closes at once.

Used by:

- WebSocket sessions, after the closing handshake completes (including WSS), bounded by the session's close timeout.
- The HTTP server, when it is finished with a connection (`Connection: close`, idle timeouts, shutdown drain); the wait is limited to one second.

Forced teardown (server or runtime destruction, protocol failures where the transport is unusable) still closes at once, with a single best-effort `SSL_shutdown()`.

### Peers that hang up without `close_notify`

Many clients simply close the TCP connection. OpenSSL 3 reports that as a protocol error (`unexpected EOF while reading`); Blue-Bird treats it as a closed connection, the same as an abrupt EOF on OpenSSL 1.1.

---

# Security Notes

- Certificate verification is never disabled by Blue-Bird itself, and there is no configuration option to weaken it.
- TLS 1.0/1.1 are disabled; the minimum negotiated version is TLS 1.2, using OpenSSL's own secure cipher/version defaults above that floor.
- OpenSSL error details are logged locally through Blue-Bird's logging system and are never sent to remote clients.
- HTTPS never silently downgrades to HTTP. A TLS handshake or certificate verification failure closes the connection instead.
- Outbound WSS uses the same TLS 1.2+ minimum, mandatory peer-chain verification, and hostname/IP identity checks as the HTTPS client.

---

# Out of Scope

The following are intentionally not part of this feature set:

- HTTP/2, HTTP/3, QUIC
- Certificate authority management or automatic provisioning (ACME/Let's Encrypt)
- Client certificate authentication (mTLS)
- Custom cipher negotiation or other application-level TLS tuning beyond secure defaults

---

# Related Documentation

- [Web Overview](overview.md)
- [Routing](routing.md)
- [Middleware](middleware.md)
- [WebSockets](websockets.md)
