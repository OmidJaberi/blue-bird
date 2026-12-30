#include "blue-bird/web/websocket/websocket.h"
#include "websocket/websocket_internal.h"
#include "websocket/message_internal.h"
#include "connection/async_connection.h"

#include "blue-bird/runtime/event.h"
#include "blue-bird/error/error.h"
#include "blue-bird/utils/encoding.h"
#include "blue-bird/utils/hash.h"
#include "blue-bird/utils/random.h"

#include "http/parser.h"

#include "blue-bird/web/error.h"

#include <blue-bird/utils/platform.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

typedef struct {
    bb_websocket_t *ws;
    bb_ws_connect_cb connect_cb;
    void *connect_userdata;
    bb_http_parser_t *http_parser;
    size_t parsed_offset;
    char expected_accept[64];
    char *request;
    size_t request_length;
} _bb_ws_client_task_data_t;

static bb_read_status_t _websocket_read_step(void *userdata);
static void _websocket_read_error(bb_error_t err, void *userdata);
static void _bb_ws_handshake_read_error(bb_error_t err, void *userdata);

static int _parse_ws_url(const char *url, char **host, int *port, char **path, bool *use_tls)
{
    if (!url || !host || !port || !path || !use_tls)
        return -1;

    *host = NULL;
    *path = NULL;
    *port = 0;
    *use_tls = false;

    /* URL components are copied into the HTTP request line and Host header.
     * Reject raw controls/whitespace so they cannot inject additional fields. */
    for (const unsigned char *p = (const unsigned char *)url; *p; ++p)
    {
        if (*p <= 0x20 || *p == 0x7f)
            return -1;
    }

    const char *authority = url;
    int default_port = 80;
    const char *scheme = strstr(url, "://");
    if (scheme)
    {
        size_t scheme_len = (size_t)(scheme - url);
        if (scheme_len == 2 && bb_strncasecmp(url, "ws", 2) == 0)
        {
            default_port = 80;
        }
        else if (scheme_len == 3 && bb_strncasecmp(url, "wss", 3) == 0)
        {
            default_port = 443;
            *use_tls = true;
        }
        else
        {
            return -1;
        }
        authority = scheme + 3;
    }

    const char *authority_end = authority + strcspn(authority, "/?#");
    if (authority_end == authority || memchr(authority, '@', (size_t)(authority_end - authority)))
        return -1; /* Empty authority and userinfo are not accepted. */

    const char *host_begin = authority;
    const char *host_end = NULL;
    const char *port_begin = NULL;

    if (*authority == '[')
    {
        const char *rb = memchr(authority, ']', (size_t)(authority_end - authority));
        if (!rb || rb == authority + 1)
            goto error;
        host_begin = authority + 1;
        host_end = rb;
        if (rb + 1 < authority_end)
        {
            if (rb[1] != ':')
                goto error;
            port_begin = rb + 2;
        }
    }
    else
    {
        const char *colon = memchr(authority, ':', (size_t)(authority_end - authority));
        if (colon)
        {
            /* Unbracketed IPv6 literals are ambiguous and rejected. */
            if (memchr(colon + 1, ':', (size_t)(authority_end - colon - 1)))
                goto error;
            host_end = colon;
            port_begin = colon + 1;
        }
        else
        {
            host_end = authority_end;
        }
    }

    if (!host_end || host_end <= host_begin)
        goto error;

    size_t host_len = (size_t)(host_end - host_begin);
    *host = malloc(host_len + 1);
    if (!*host)
        goto error;
    memcpy(*host, host_begin, host_len);
    (*host)[host_len] = '\0';
    if (host_len > 253)
        goto error;

    if (port_begin)
    {
        size_t port_len = (size_t)(authority_end - port_begin);
        if (port_len == 0 || port_len > 5)
            goto error;
        char port_buf[6];
        memcpy(port_buf, port_begin, port_len);
        port_buf[port_len] = '\0';
        for (size_t i = 0; i < port_len; ++i)
            if (port_buf[i] < '0' || port_buf[i] > '9')
                goto error;
        char *endptr = NULL;
        errno = 0;
        long parsed = strtol(port_buf, &endptr, 10);
        if (errno || !endptr || *endptr || parsed < 1 || parsed > 65535)
            goto error;
        *port = (int)parsed;
    }
    else
    {
        *port = default_port;
    }

    const char *target = authority_end;
    const char *fragment = strchr(target, '#');
    const char *target_end = fragment ? fragment : url + strlen(url);
    if (target == target_end || *target == '#')
    {
        *path = bb_strdup("/");
    }
    else if (*target == '?')
    {
        size_t query_len = (size_t)(target_end - target);
        *path = malloc(query_len + 2);
        if (*path)
        {
            (*path)[0] = '/';
            memcpy(*path + 1, target, query_len);
            (*path)[query_len + 1] = '\0';
        }
    }
    else
    {
        size_t target_len = (size_t)(target_end - target);
        *path = malloc(target_len + 1);
        if (*path)
        {
            memcpy(*path, target, target_len);
            (*path)[target_len] = '\0';
        }
    }

    if (!*path)
        goto error;
    return 0;

error:
    free(*host);
    free(*path);
    *host = NULL;
    *path = NULL;
    *port = 0;
    *use_tls = false;
    return -1;
}

static const char *_ws_response_header(const bb_http_response_t *response, const char *name)
{
    if (!response || !name)
        return NULL;
    for (size_t i = 0; i < response->header_count; ++i)
    {
        if (bb_strcasecmp(response->headers[i].name, name) == 0)
            return response->headers[i].value;
    }
    return NULL;
}

static bool _ws_header_has_token(const char *value, const char *token)
{
    if (!value || !token)
        return false;
    size_t token_len = strlen(token);
    while (*value)
    {
        while (*value == ' ' || *value == '\t' || *value == ',')
            ++value;
        const char *end = value;
        while (*end && *end != ',')
            ++end;
        const char *trimmed_end = end;
        while (trimmed_end > value && (trimmed_end[-1] == ' ' || trimmed_end[-1] == '\t'))
            --trimmed_end;
        if ((size_t)(trimmed_end - value) == token_len && bb_strncasecmp(value, token, token_len) == 0)
            return true;
        value = *end ? end + 1 : end;
    }
    return false;
}

/* See bb_websocket_t: callbacks may destroy the websocket that dispatched
 * them, so dispatchers hold a guard and the last one out frees it. */
static void _bb_ws_guard_enter(bb_websocket_t *ws)
{
    ws->guard_depth++;
}

/* Returns true if the websocket was freed: the caller must not touch it. */
static bool _bb_ws_guard_leave(bb_websocket_t *ws)
{
    if (--ws->guard_depth == 0 && ws->destroy_pending)
    {
        free(ws);
        return true;
    }
    return false;
}

/* States only move forward: OPEN -> CLOSING -> CLOSED. */
static void _bb_ws_set_state(bb_websocket_t *ws, bb_ws_state_t state)
{
    if (ws && state > ws->state)
    {
        ws->state = state;
    }
}

bb_ws_state_t bb_websocket_get_state(const bb_websocket_t *ws)
{
    if (!ws || ws->state == BB_WS_STATE_CLOSED)
    {
        return BB_WS_STATE_CLOSED;
    }

    /* Never connected, still in the opening handshake, or the connection has
     * been torn down underneath us. */
    if (!ws->async_conn || !ws->async_conn->connection || ws->pending_connect_data)
    {
        return BB_WS_STATE_CLOSED;
    }

    return ws->state;
}

static bb_read_status_t _bb_ws_handshake_read_step(void *userdata)
{
    _bb_ws_client_task_data_t *data = userdata;
    bb_connection_t *conn = data->ws->async_conn->connection;
    if (!conn)
    {
        return (bb_read_status_t){
            .err = BB_ERROR(BB_ERR_NULL, "No connection"),
            .result = BB_READ_ERROR
        };
    }

    if (!data->http_parser)
    {
        data->http_parser = bb_http_parser_create_response();
        if (!data->http_parser)
            return (bb_read_status_t){ .result = BB_READ_ERROR, .err = BB_ERROR(BB_ERR_ALLOC, "Failed to create HTTP parser") };
    }

    if (data->parsed_offset > conn->buffer_length)
        return (bb_read_status_t){ .result = BB_READ_ERROR, .err = BB_ERROR(BB_ERR_INTERNAL, "HTTP parser buffer offset is invalid") };

    size_t available = conn->buffer_length - data->parsed_offset;
    bb_http_parse_status_t status = bb_http_parser_feed(
        data->http_parser,
        (const uint8_t *)conn->buffer + data->parsed_offset,
        available);
    data->parsed_offset += bb_http_parser_last_consumed(data->http_parser);

    if (status == BB_HTTP_PARSE_INCOMPLETE)
        return (bb_read_status_t){ .result = BB_READ_MORE };

    if (status == BB_HTTP_PARSE_ERROR)
        return (bb_read_status_t){ .result = BB_READ_ERROR, .err = BB_ERROR(BB_ERR_BAD_REQUEST, bb_http_parser_error(data->http_parser)) };

    const bb_http_response_t *response = bb_http_parser_get_response(data->http_parser);
    const char *upgrade = _ws_response_header(response, "Upgrade");
    const char *connection = _ws_response_header(response, "Connection");
    const char *accept = _ws_response_header(response, "Sec-WebSocket-Accept");
    if (!response || response->status_code != 101 ||
        !_ws_header_has_token(upgrade, "websocket") ||
        !_ws_header_has_token(connection, "Upgrade") ||
        !accept || strcmp(accept, data->expected_accept) != 0)
    {
        return (bb_read_status_t){
            .result = BB_READ_ERROR,
            .err = BB_ERROR(BB_ERR_BAD_REQUEST, "Invalid WebSocket Upgrade response")
        };
    }

    /* The parser may have consumed only the HTTP response headers. Any bytes
     * after that boundary already belong to the WebSocket stream (and may be
     * the first frame), so retain them for the frame parser. */
    bb_connection_discard_read(conn, data->parsed_offset);
    data->parsed_offset = 0;

    bb_http_parser_destroy(data->http_parser);
    data->http_parser = NULL;

    bb_websocket_t *ws = data->ws;

    bb_error_t task_err = bb_websocket_create_read_task(ws);
    if (BB_FAILED(task_err))
    {
        _bb_ws_handshake_read_error(task_err, data);
        return (bb_read_status_t){ .result = BB_READ_DONE };
    }

    if (ws->pending_connect_data == data)
        ws->pending_connect_data = NULL;
    free(data->request);
    data->request = NULL;
    _bb_ws_guard_enter(ws);
    data->connect_cb(ws, BB_SUCCESS(), data->connect_userdata);
    free(data);

    /* The connect callback is allowed to destroy the websocket. If it did
     * not, synchronously drain any frame bytes that arrived with HTTP 101;
     * waiting for another fd edge would otherwise strand already-read data. */
    if (!ws->destroy_pending && ws->async_conn && ws->async_conn->connection &&
        ws->async_conn->connection->buffer_length > 0)
    {
        bb_read_status_t buffered = _websocket_read_step(ws);
        if (buffered.result == BB_READ_ERROR && !ws->destroy_pending)
            _websocket_read_error(buffered.err, ws);
    }
    _bb_ws_guard_leave(ws);

    return (bb_read_status_t){ .result = BB_READ_DONE };
}

static void _bb_ws_handshake_read_error(bb_error_t err, void *userdata)
{
    _bb_ws_client_task_data_t *data = userdata;
    bb_websocket_t *ws = data->ws;

    if (data->http_parser)
        bb_http_parser_destroy(data->http_parser);
    free(data->request);

    /* The teardown fires the close callback and connect_cb follows; either may
     * destroy the websocket, so keep it alive until both have run. */
    _bb_ws_guard_enter(ws);

    /* This is still a failed connection attempt, not an established-session
     * close. Detach the pending operation and suppress the close callback. */
    if (ws->pending_connect_data == data)
        ws->pending_connect_data = NULL;
    bb_async_connection_t *async_conn = ws->async_conn;
    ws->async_conn = NULL;
    if (async_conn)
    {
        bb_async_connection_set_disconnect_callback(async_conn, NULL, NULL);
        bb_async_connection_destroy(async_conn);
    }

    data->connect_cb(ws, BB_FAILED(err) ? err : BB_ERROR(BB_ERR_NETWORK, "Handshake failed"), data->connect_userdata);

    free(data);

    _bb_ws_guard_leave(ws);
}

static void _bb_ws_handshake_write_done(bb_task_t *task, void *userdata);
static void _bb_ws_handshake_write_failed(bb_task_t *task, void *userdata);

static bb_read_status_t _bb_ws_tls_ready_step(void *userdata)
{
    _bb_ws_client_task_data_t *data = userdata;
    bb_websocket_t *ws = data->ws;
    bb_async_connection_t *async_conn = ws ? ws->async_conn : NULL;
    if (!async_conn || !async_conn->connection || !data->request)
    {
        return (bb_read_status_t){
            .result = BB_READ_ERROR,
            .err = BB_ERROR(BB_ERR_INTERNAL, "WebSocket TLS handshake completed without a pending request")
        };
    }

    char *request = data->request;
    data->request = NULL;
    if (bb_connection_buffer_add(async_conn->connection, request, data->request_length) != 0)
    {
        return (bb_read_status_t){
            .result = BB_READ_ERROR,
            .err = BB_ERROR(BB_ERR_ALLOC, "Failed to queue secure WebSocket handshake")
        };
    }

    /* Switch this already-running read task from TLS completion to the
     * HTTP Upgrade response parser before the request is sent. */
    bb_error_t err = bb_async_connection_create_read_task(
        async_conn, _bb_ws_handshake_read_step, _bb_ws_handshake_read_error, data);
    if (BB_FAILED(err))
    {
        return (bb_read_status_t){ .result = BB_READ_ERROR, .err = err };
    }

    err = bb_async_connection_create_write_task(
        async_conn, _bb_ws_handshake_write_done, _bb_ws_handshake_write_failed, data);
    if (BB_FAILED(err))
    {
        return (bb_read_status_t){ .result = BB_READ_ERROR, .err = err };
    }

    return (bb_read_status_t){ .result = BB_READ_MORE };
}

static void _bb_ws_handshake_write_done(bb_task_t *task, void *userdata)
{
    (void)task;

    _bb_ws_client_task_data_t *data = userdata;

    bb_error_t err = bb_async_connection_create_read_task(
        data->ws->async_conn, _bb_ws_handshake_read_step, _bb_ws_handshake_read_error, data);
    if (BB_FAILED(err))
        _bb_ws_handshake_read_error(err, data);
}

static void _bb_ws_handshake_write_failed(bb_task_t *task, void *userdata)
{
    (void)task;

    _bb_ws_client_task_data_t *data = userdata;
    bb_websocket_t *ws = data->ws;

    _bb_ws_guard_enter(ws);

    if (ws->pending_connect_data == data)
        ws->pending_connect_data = NULL;
    if (ws->async_conn)
    {
        bb_async_connection_t *async_conn = ws->async_conn;
        ws->async_conn = NULL;
        bb_async_connection_set_disconnect_callback(async_conn, NULL, NULL);
        bb_async_connection_destroy(async_conn);
    }

    free(data->request);
    data->connect_cb(ws, BB_ERROR(BB_ERR_NETWORK, "Handshake write failed"), data->connect_userdata);

    free(data);

    _bb_ws_guard_leave(ws);
}

static void _bb_websocket_handle_disconnect(void *userdata)
{
    bb_websocket_t *ws = userdata;
    if (!ws)
        return;

    _bb_ws_set_state(ws, BB_WS_STATE_CLOSED);

    /* The handshake is over (completed, timed out or the peer vanished). */
    if (ws->close_timer)
    {
        bb_runtime_cancel_task(ws->runtime, ws->close_timer);   /* cleanup clears the pointer */
    }

    /* EOF can arrive before the HTTP Upgrade response. In that state the
     * caller is still waiting for connect_cb, not close_cb. Consume the
     * pending operation here because async_connection reports EOF through
     * disconnect (rather than read_error). */
    _bb_ws_client_task_data_t *data = ws->pending_connect_data;
    if (data)
    {
        ws->pending_connect_data = NULL;
        if (data->http_parser)
            bb_http_parser_destroy(data->http_parser);
        free(data->request);

        _bb_ws_guard_enter(ws);
        bb_async_connection_t *async_conn = ws->async_conn;
        ws->async_conn = NULL;
        if (async_conn)
        {
            bb_async_connection_set_disconnect_callback(async_conn, NULL, NULL);
            bb_async_connection_destroy(async_conn);
        }
        data->connect_cb(ws,
                         BB_ERROR(BB_ERR_CONNECTION_CLOSED, "Server closed during WebSocket handshake."),
                         data->connect_userdata);
        free(data);
        _bb_ws_guard_leave(ws);
        return;
    }

    if (ws->close_cb)
        ws->close_cb(ws, ws->close_userdata);
}

static void _bb_ws_cleanup_connect_attempt(bb_websocket_t *ws, bb_async_connection_t *async_conn)
{
    if (!async_conn)
        return;
    if (ws && ws->async_conn == async_conn)
        ws->async_conn = NULL;
    /* A synchronous setup failure is not an established-session disconnect. */
    bb_async_connection_set_disconnect_callback(async_conn, NULL, NULL);
    bb_async_connection_destroy(async_conn);
}

bb_error_t bb_websocket_set_tls_config(bb_websocket_t *ws, const bb_tls_client_config_t *config)
{
    if (!ws)
        return BB_ERROR(BB_ERR_NULL, "Null WebSocket.");
    if (ws->async_conn)
        return BB_ERROR(BB_ERR_BAD_REQUEST, "WebSocket must be disconnected to change TLS configuration.");

    bb_tls_context_t *replacement = NULL;
    if (config)
    {
        bb_error_t err = BB_SUCCESS();
        replacement = bb_tls_context_create_client(config, &err);
        if (!replacement)
            return BB_FAILED(err) ? err : BB_ERROR(BB_ERR_TLS_CONFIG, "Failed to create WebSocket TLS context.");
    }

    if (ws->tls_ctx)
        bb_tls_context_destroy(ws->tls_ctx);
    ws->tls_ctx = replacement;
    return BB_SUCCESS();
}

void bb_websocket_connect(bb_websocket_t *ws, const char *url, bb_ws_connect_cb connect_callback, void *userdata)
{
    if (!ws || !connect_callback)
        return;

    char *host = NULL;
    char *path = NULL;
    int port = 80;
    bool use_tls = false;

    if (_parse_ws_url(url, &host, &port, &path, &use_tls) < 0)
    {
        connect_callback(ws, BB_ERROR(BB_ERR_BAD_REQUEST, "Invalid websocket URL"), userdata);
        return;
    }

    if (use_tls && !ws->tls_ctx)
    {
        bb_error_t tls_err = BB_SUCCESS();
        ws->tls_ctx = bb_tls_context_create_client(NULL, &tls_err);
        if (!ws->tls_ctx)
        {
            connect_callback(ws, BB_FAILED(tls_err) ? tls_err : BB_ERROR(BB_ERR_TLS_UNSUPPORTED, "Outbound TLS is unavailable."), userdata);
            free(host);
            free(path);
            return;
        }
    }

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);

    bb_async_connection_t *async_conn = bb_async_connection_connect(ws->runtime, host, port_str);

    if (!async_conn || !async_conn->connection)
    {
        connect_callback(ws, BB_ERROR(BB_ERR_NETWORK, "Connection failed"), userdata);

        free(host);
        free(path);

        return;
    }
    ws->async_conn = async_conn;
    ws->state = BB_WS_STATE_OPEN;     /* a new connection starts a new lifecycle */
    ws->close_sent = false;
    ws->close_received = false;
    ws->close_flushed = false;
    ws->close_fail = false;

    bb_async_connection_set_disconnect_callback(async_conn, _bb_websocket_handle_disconnect, ws);

    if (use_tls && bb_connection_upgrade_to_tls_client(async_conn->connection, ws->tls_ctx, host) != 0)
    {
        _bb_ws_cleanup_connect_attempt(ws, async_conn);
        connect_callback(ws, BB_ERROR(BB_ERR_TLS_CONFIG, "Failed to initialize WebSocket TLS transport."), userdata);
        free(host);
        free(path);
        return;
    }

    _bb_ws_client_task_data_t *data = calloc(1, sizeof(*data));
    if (!data)
    {
        free(host);
        free(path);
        _bb_ws_cleanup_connect_attempt(ws, async_conn);
        connect_callback(ws, BB_ERROR(BB_ERR_ALLOC, "Out of memory"), userdata);
        return;
    }

    data->ws = ws;
    data->connect_cb = connect_callback;
    data->connect_userdata = userdata;
    data->http_parser = NULL;
    data->parsed_offset = 0;
    data->request = NULL;
    data->request_length = 0;

    uint8_t nonce[16];

    if (bb_random_bytes(nonce, sizeof(nonce)) != 0)
    {
        free(host);
        free(path);
        free(data);
        _bb_ws_cleanup_connect_attempt(ws, async_conn);
        connect_callback(ws, BB_ERROR(BB_ERR_UNKNOWN, "Random generation failed"), userdata);
        return;
    }

    char *key = bb_base64_encode(nonce, sizeof(nonce));
    if (!key)
    {
        free(host);
        free(path);
        free(data);
        _bb_ws_cleanup_connect_attempt(ws, async_conn);
        connect_callback(ws, BB_ERROR(BB_ERR_ALLOC, "Base64 encode failed"), userdata);
        return;
    }

    char *expected_accept = bb_websocket_accept_key(key);
    if (!expected_accept || strlen(expected_accept) >= sizeof(data->expected_accept))
    {
        free(expected_accept);
        free(key);
        free(host);
        free(path);
        free(data);
        _bb_ws_cleanup_connect_attempt(ws, async_conn);
        connect_callback(ws, BB_ERROR(BB_ERR_ALLOC, "Failed to prepare WebSocket handshake."), userdata);
        return;
    }
    memcpy(data->expected_accept, expected_accept, strlen(expected_accept) + 1);
    free(expected_accept);

    char host_header[512];
    bool ipv6_literal = strchr(host, ':') != NULL;
    bool default_port = port == (use_tls ? 443 : 80);
    if (default_port)
        snprintf(host_header, sizeof(host_header), ipv6_literal ? "[%s]" : "%s", host);
    else
        snprintf(host_header, sizeof(host_header), ipv6_literal ? "[%s]:%d" : "%s:%d", host, port);

    char request[2048];
    int request_len = snprintf(
        request,
        sizeof(request),
        "GET %s HTTP/1.1\r\n"
        "Host: %s\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: %s\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "\r\n",
        path,
        host_header,
        key);
    free(key);

    if (request_len < 0 || (size_t)request_len >= sizeof(request))
    {
        free(host);
        free(path);
        free(data);
        _bb_ws_cleanup_connect_attempt(ws, async_conn);
        connect_callback(ws, BB_ERROR(BB_ERR_BAD_REQUEST, "WebSocket handshake request is too large."), userdata);
        return;
    }

    char *request_copy = bb_strdup(request);
    if (!request_copy)
    {
        free(host);
        free(path);
        free(data);
        _bb_ws_cleanup_connect_attempt(ws, async_conn);
        connect_callback(ws, BB_ERROR(BB_ERR_ALLOC, "Failed to allocate WebSocket handshake."), userdata);
        return;
    }

    free(host);
    free(path);

    ws->pending_connect_data = data;

    if (use_tls)
    {
        /* The TLS handshake is driven by the read task. Do not queue any
         * HTTP bytes until its callback confirms that SSL_connect succeeded. */
        data->request = request_copy;
        data->request_length = (size_t)request_len;
        bb_error_t err = bb_async_connection_create_read_task(
            async_conn, _bb_ws_tls_ready_step, _bb_ws_handshake_read_error, data);
        if (BB_FAILED(err))
        {
            if (ws->pending_connect_data == data)
                ws->pending_connect_data = NULL;
            free(data->request);
            free(data);
            _bb_ws_cleanup_connect_attempt(ws, async_conn);
            connect_callback(ws, err, userdata);
        }
    }
    else
    {
        if (bb_connection_buffer_add(async_conn->connection, request_copy, (size_t)request_len) != 0)
        {
            if (ws->pending_connect_data == data)
                ws->pending_connect_data = NULL;
            free(data);
            _bb_ws_cleanup_connect_attempt(ws, async_conn);
            connect_callback(ws, BB_ERROR(BB_ERR_ALLOC, "Failed to queue WebSocket handshake."), userdata);
            return;
        }
        bb_error_t err = bb_async_connection_create_write_task(
            ws->async_conn, _bb_ws_handshake_write_done, _bb_ws_handshake_write_failed, data);
        if (BB_FAILED(err))
        {
            if (ws->pending_connect_data == data)
                ws->pending_connect_data = NULL;
            free(data);
            _bb_ws_cleanup_connect_attempt(ws, async_conn);
            connect_callback(ws, err, userdata);
        }
    }
}

bool _is_upgrade_request(bb_request_t *req)
{
    if (!req)
    {
        return false;
    }

    const char *upgrade = bb_request_get_header(req, "Upgrade");

    const char *connection = bb_request_get_header(req, "Connection");

    const char *key = bb_request_get_header(req, "Sec-WebSocket-Key");

    const char *version = bb_request_get_header(req, "Sec-WebSocket-Version");

    if (!upgrade || !connection || !key || !version)
    {
        return false;
    }

    if (bb_strcasecmp(upgrade, "websocket") != 0)
    {
        return false;
    }

    bool has_upgrade_token = false;
    const char *token = connection;
    while (*token)
    {
        while (*token == ' ' || *token == '\t' || *token == ',') ++token;
        const char *begin = token;
        while (*token && *token != ',') ++token;
        const char *end = token;
        while (end > begin && (end[-1] == ' ' || end[-1] == '\t')) --end;
        if ((size_t)(end - begin) == 7 && bb_strncasecmp(begin, "Upgrade", 7) == 0)
            has_upgrade_token = true;
        if (*token == ',') ++token;
    }
    if (!has_upgrade_token)
        return false;

    if (strcmp(version, "13") != 0)
    {
        return false;
    }

    return true;
}

static const char BB_WS_GUID[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

char *bb_websocket_accept_key(const char *client_key)
{
    if (!client_key)
    {
        return NULL;
    }

    size_t key_len = strlen(client_key);
    size_t guid_len = strlen(BB_WS_GUID);

    char *combined = malloc(key_len + guid_len + 1);

    if (!combined)
    {
        return NULL;
    }

    memcpy(combined, client_key, key_len);

    memcpy(combined + key_len, BB_WS_GUID, guid_len + 1);

    unsigned char digest[BB_SHA1_DIGEST_LENGTH];

    bb_sha1(combined, key_len + guid_len, digest);

    free(combined);

    return bb_base64_encode(digest, BB_SHA1_DIGEST_LENGTH);
}

static bb_error_t bb_websocket_accept_req(bb_request_t *req, bb_response_t *res)
{
    if (!req || !res)
    {
        return BB_ERROR(BB_ERR_BAD_REQUEST, "Invalid request or response");
    }

    if (!_is_upgrade_request(req))
    {
        return BB_ERROR(BB_ERR_BAD_REQUEST, "Not a websocket upgrade request");
    }

    const char *client_key = bb_request_get_header(req, "Sec-WebSocket-Key");

    if (!client_key)
    {
        return BB_ERROR(BB_ERR_BAD_REQUEST, "Missing Sec-WebSocket-Key");
    }

    char *accept_key = bb_websocket_accept_key(client_key);

    if (!accept_key)
    {
        return BB_ERROR(BB_ERR_ALLOC, "Failed to generate accept key");
    }

    bb_response_set_status(res, 101);

    bb_response_set_header(res, "Upgrade", "websocket");

    bb_response_set_header(res, "Connection", "Upgrade");

    bb_response_set_header(res, "Sec-WebSocket-Accept", accept_key);

    free(accept_key);

    return BB_SUCCESS();
}

bb_websocket_t *bb_websocket_accept(bb_async_connection_t *async_conn, bb_request_t *req, bb_response_t *res, bb_ws_handler_cb handler)
{
    if (!async_conn || !async_conn->connection)
        return NULL;
    bb_error_t err = bb_websocket_accept_req(req, res);
    async_conn->connection->buffer_length = 0; // Temporary Buffer reset

    if (BB_FAILED(err))
    {
        return NULL;
    }

    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);
    if (!ws)
    {
        return NULL;
        // return BB_ERROR(BB_ERR_ALLOC, "Failed to create websocket.");
    }
    ws->handler = handler;

    return ws;
}

bb_websocket_t *bb_websocket_create_with_type(bb_async_connection_t *async_conn, bb_websocket_mode_t mode)
{
    if (!async_conn)
    {
        return NULL;
    }

    /* calloc: every callback/userdata pointer must start NULL (an unset pong_cb used to be garbage). */
    bb_websocket_t *ws = calloc(1, sizeof(*ws));

    if (!ws)
    {
        return NULL;
    }

    ws->runtime = async_conn->runtime;
    ws->async_conn = async_conn;
    ws->mode = mode;
    ws->close_cb = NULL;
    ws->close_userdata = NULL;
    ws->heartbeat_task = NULL;
    ws->heartbeat_interval_ms = 0;
    ws->max_missed_pongs = 0;
    ws->missed_pongs = 0;
    ws->waiting_for_pong = false;

    bb_async_connection_set_disconnect_callback(async_conn, _bb_websocket_handle_disconnect, ws);

    return ws;
}

bb_websocket_t *bb_websocket_create_on_runtime(bb_runtime_t *runtime)
{
    // return bb_websocket_create_with_type(runtime, NULL, BB_WEBSOCKET_CLIENT);
    if (!runtime)
    {
        return NULL;
    }

    /* calloc: every callback/userdata pointer must start NULL (an unset pong_cb used to be garbage). */
    bb_websocket_t *ws = calloc(1, sizeof(*ws));

    if (!ws)
    {
        return NULL;
    }

    ws->runtime = runtime;
    ws->async_conn = NULL;
    ws->mode = BB_WEBSOCKET_CLIENT;
    ws->close_cb = NULL;
    ws->close_userdata = NULL;
    ws->heartbeat_task = NULL;
    ws->heartbeat_interval_ms = 0;
    ws->max_missed_pongs = 0;
    ws->missed_pongs = 0;
    ws->waiting_for_pong = false;

    return ws;
}

void bb_websocket_destroy(bb_websocket_t *ws)
{
    if (!ws || ws->destroy_pending) return;

    ws->destroy_pending = true;
    _bb_ws_set_state(ws, BB_WS_STATE_CLOSED);

    if (ws->close_timer)
    {
        bb_runtime_cancel_task(ws->runtime, ws->close_timer);   /* cleanup clears the pointer */
    }

    if (ws->heartbeat_task)
    {
        bb_runtime_cancel_task(ws->runtime, ws->heartbeat_task);
        ws->heartbeat_task = NULL;
    }

    if (ws->async_conn)
    {
        /* Explicit destroy shouldn't re-trigger the close callback. */
        bb_async_connection_set_disconnect_callback(ws->async_conn, NULL, NULL);
        bb_async_connection_destroy(ws->async_conn);

        /* From here on the session reads as "not connected" to any
         * dispatcher still on the stack. */
        ws->async_conn = NULL;
    }

    /* A caller may destroy a client while its opening handshake is pending.
     * The async task is cancelled with the connection, so release its private
     * callback state here rather than leaving it orphaned. */
    _bb_ws_client_task_data_t *pending = ws->pending_connect_data;
    ws->pending_connect_data = NULL;
    if (pending)
    {
        if (pending->http_parser)
            bb_http_parser_destroy(pending->http_parser);
        free(pending->request);
        free(pending);
    }

    free(ws->fragment_data);
    ws->fragment_data = NULL;
    ws->fragment_length = ws->fragment_capacity = 0;

    if (ws->tls_ctx)
    {
        bb_tls_context_destroy(ws->tls_ctx);
        ws->tls_ctx = NULL;
    }

    if (ws->guard_depth == 0)
    {
        free(ws);
    }
}

void bb_websocket_set_message_callback(bb_websocket_t *ws, bb_ws_handler_cb callback, void *userdata)
{
    if (!ws)
    {
        return;
    }

    ws->handler = callback;
    ws->message_userdata = userdata;
}

void bb_websocket_set_pong_callback(bb_websocket_t *ws, bb_ws_pong_cb callback, void *userdata)
{
    if (!ws)
    {
        return;
    }

    ws->pong_cb = callback;
    ws->pong_userdata = userdata;
}

void bb_websocket_set_close_callback(bb_websocket_t *ws, bb_ws_close_cb callback, void *userdata)
{
    if (!ws)
    {
        return;
    }

    ws->close_cb = callback;
    ws->close_userdata = userdata;
}

static void _bb_websocket_heartbeat_tick(bb_task_t *task, void *userdata)
{
    (void)task;
    bb_websocket_t *ws = userdata;

    if (!ws || !ws->async_conn)
    {
        return;
    }

    /* Once closing has begun the closing handshake owns the connection. */
    if (ws->state != BB_WS_STATE_OPEN)
    {
        return;
    }

    if (ws->waiting_for_pong)
    {
        ws->missed_pongs++;

        if (ws->missed_pongs >= ws->max_missed_pongs)
        {
            /*
             * No FIN/RST ever arrived here -- force the same teardown
             * path a real disconnect takes, so close_cb / server
             * auto-clean still runs.
             */
            bb_async_connection_close(ws->async_conn);
            return;
        }
    }

    ws->waiting_for_pong = true;
    bb_websocket_send_ping(ws, NULL, 0);
}

void bb_websocket_set_heartbeat(bb_websocket_t *ws, uint32_t interval_ms, uint32_t max_missed_pongs)
{
    if (!ws)
    {
        return;
    }

    if (ws->heartbeat_task)
    {
        bb_runtime_cancel_task(ws->runtime, ws->heartbeat_task);
        ws->heartbeat_task = NULL;
    }

    ws->heartbeat_interval_ms = interval_ms;
    ws->max_missed_pongs = max_missed_pongs;
    ws->missed_pongs = 0;
    ws->waiting_for_pong = false;

    if (max_missed_pongs > 0 && interval_ms > 0)
    {
        ws->heartbeat_task = bb_runtime_set_interval(ws->runtime, interval_ms, _bb_websocket_heartbeat_tick, ws);
    }
}

static bool _ws_opcode_valid(uint8_t opcode)
{
    return opcode == BB_WS_CONTINUATION || opcode == BB_WS_TEXT || opcode == BB_WS_BINARY ||
           opcode == BB_WS_CLOSE || opcode == BB_WS_PING || opcode == BB_WS_PONG;
}

static bool _ws_close_code_valid(uint16_t code)
{
    if (code < 1000 || code >= 5000)
        return false;
    if (code == 1004 || code == 1005 || code == 1006 || code == 1015)
        return false;
    return code <= 1014 || code >= 3000;
}

/* Strict UTF-8 validation (reject overlong encodings, surrogates and values
 * above U+10FFFF). WebSocket text messages and close reasons must be UTF-8. */
static bool _ws_utf8_valid(const uint8_t *s, size_t n)
{
    size_t i = 0;
    while (i < n)
    {
        uint8_t c = s[i++];
        if (c <= 0x7f) continue;
        if (c >= 0xc2 && c <= 0xdf)
        {
            if (i >= n || (s[i++] & 0xc0) != 0x80) return false;
        }
        else if (c >= 0xe0 && c <= 0xef)
        {
            if (i + 1 >= n) return false;
            uint8_t c1 = s[i++], c2 = s[i++];
            if ((c1 & 0xc0) != 0x80 || (c2 & 0xc0) != 0x80) return false;
            if ((c == 0xe0 && c1 < 0xa0) || (c == 0xed && c1 >= 0xa0)) return false;
        }
        else if (c >= 0xf0 && c <= 0xf4)
        {
            if (i + 2 >= n) return false;
            uint8_t c1 = s[i++], c2 = s[i++], c3 = s[i++];
            if ((c1 & 0xc0) != 0x80 || (c2 & 0xc0) != 0x80 || (c3 & 0xc0) != 0x80) return false;
            if ((c == 0xf0 && c1 < 0x90) || (c == 0xf4 && c1 >= 0x90)) return false;
        }
        else return false;
    }
    return true;
}

bb_error_t bb_websocket_read_frames(bb_websocket_t *ws, bb_ws_frame_t *frame)
{
    if (!ws || !frame)
        return BB_ERROR(BB_ERR_INTERNAL, "Invalid arguments");

    bb_connection_t *conn = ws->async_conn ? ws->async_conn->connection : NULL;
    if (!conn)
        return BB_ERROR(BB_ERR_NETWORK, "Connection doesn't exist.");

    memset(frame, 0, sizeof(*frame));
    bb_ws_frame_t *current = frame;
    size_t consumed_total = 0;
    bool first = true;

    while (1)
    {
        size_t available = conn->buffer_length - consumed_total;
        if (available < 2) break;

        uint8_t *buf = (uint8_t *)conn->buffer + consumed_total;
        uint8_t fin = (buf[0] >> 7) & 1;
        uint8_t rsv = (buf[0] >> 4) & 7;
        uint8_t opcode = buf[0] & 0x0f;
        uint8_t masked = (buf[1] >> 7) & 1;
        uint8_t marker = buf[1] & 0x7f;
        uint64_t payload_len = marker;
        size_t offset = 2;

        if (rsv != 0 || !_ws_opcode_valid(opcode))
            goto protocol_error;
        if ((ws->mode == BB_WEBSOCKET_CLIENT && masked) ||
            (ws->mode == BB_WEBSOCKET_SERVER && !masked))
            goto protocol_error;
        if (opcode >= 0x8 && (!fin || marker > 125))
            goto protocol_error;

        if (marker == 126)
        {
            if (available < 4) break;
            payload_len = ((uint16_t)buf[2] << 8) | buf[3];
            if (payload_len < 126) goto protocol_error; /* non-minimal length */
            offset += 2;
        }
        else if (marker == 127)
        {
            if (available < 10) break;
            if (buf[2] & 0x80) goto protocol_error; /* RFC 6455: MSB must be zero */
            payload_len = 0;
            for (size_t i = 2; i < 10; ++i)
                payload_len = (payload_len << 8) | buf[i];
            if (payload_len <= 0xffff) goto protocol_error;
            offset += 8;
        }

        if (payload_len > (uint64_t)BB_WS_MAX_MESSAGE_SIZE ||
            payload_len > (uint64_t)(SIZE_MAX - offset - 1))
            goto protocol_error;
        if (masked)
        {
            if (available < offset + 4) break;
            offset += 4;
        }
        if (available < offset || payload_len > (uint64_t)(available - offset))
            break;

        if (!first)
        {
            current->next = calloc(1, sizeof(*current));
            if (!current->next)
            {
                bb_ws_frame_destroy(frame);
                return BB_ERROR(BB_ERR_ALLOC, "Allocation failed");
            }
            current = current->next;
        }
        first = false;
        current->fin = fin;
        current->opcode = opcode;
        current->masked = masked;
        current->payload_length = payload_len;
        if (masked)
            memcpy(current->masking_key, buf + offset - 4, 4);

        current->payload = malloc((size_t)payload_len + 1);
        if (!current->payload)
        {
            bb_ws_frame_destroy(frame);
            return BB_ERROR(BB_ERR_ALLOC, "Allocation failed");
        }
        memcpy(current->payload, buf + offset, (size_t)payload_len);
        if (masked)
            for (uint64_t i = 0; i < payload_len; ++i)
                current->payload[i] ^= current->masking_key[i & 3];
        current->payload[payload_len] = '\0';

        if (opcode == BB_WS_CLOSE)
        {
            if (payload_len == 1) goto protocol_error;
            if (payload_len >= 2)
            {
                uint16_t net_code;
                memcpy(&net_code, current->payload, sizeof(net_code));
                uint16_t code = ntohs(net_code);
                if (!_ws_close_code_valid(code))
                    goto protocol_error;
                if (!_ws_utf8_valid((const uint8_t *)current->payload + 2, (size_t)payload_len - 2))
                {
                    bb_ws_frame_destroy(frame);
                    return BB_ERROR(BB_ERR_BAD_REQUEST, "Invalid UTF-8 in WebSocket close reason.");
                }
            }
        }

        consumed_total += offset + (size_t)payload_len;
    }

    if (consumed_total == 0)
        return BB_ERROR(BB_ERR_INTERNAL, "Incomplete frame");

    size_t remaining = conn->buffer_length - consumed_total;
    if (remaining > 0)
        memmove(conn->buffer, conn->buffer + consumed_total, remaining);
    conn->buffer_length = remaining;
    return BB_SUCCESS();

protocol_error:
    bb_ws_frame_destroy(frame);
    return BB_ERROR(BB_ERR_BAD_REQUEST, "Invalid WebSocket frame.");
}

bb_error_t bb_websocket_queue_frame(bb_websocket_t *ws, const bb_ws_frame_t *frame)
{
    if (!ws || !frame)
    {
        return BB_ERROR(BB_ERR_INTERNAL, "Invalid arguments");
    }

    if (!ws->async_conn || !ws->async_conn->connection)
        return BB_ERROR(BB_ERR_NETWORK, "Connection doesn't exist.");
    bb_connection_t *conn = ws->async_conn->connection;

    /* At most one Close frame, and nothing else once closing has begun
     * (RFC 6455 5.5.1: no data frames after a Close). */
    if (frame->opcode == BB_WS_CLOSE)
    {
        if (ws->close_sent)
            return BB_ERROR(BB_ERR_CONNECTION_CLOSED, "WebSocket Close frame already sent.");
    }
    else if (ws->state != BB_WS_STATE_OPEN || ws->close_sent)
    {
        return BB_ERROR(BB_ERR_CONNECTION_CLOSED, "WebSocket is closing or closed.");
    }

    if (!_ws_opcode_valid(frame->opcode) || frame->fin != 1 ||
        (frame->payload_length && !frame->payload))
        return BB_ERROR(BB_ERR_BAD_REQUEST, "Invalid WebSocket frame.");
    if (frame->opcode >= 0x8 && (frame->fin != 1 || frame->payload_length > 125))
        return BB_ERROR(BB_ERR_BAD_REQUEST, "Invalid WebSocket control frame.");
    if (frame->opcode == BB_WS_CONTINUATION)
        return BB_ERROR(BB_ERR_BAD_REQUEST, "Fragmented frames are not exposed by the send API.");
    if (frame->opcode == BB_WS_TEXT && !_ws_utf8_valid((const uint8_t *)frame->payload, frame->payload_length))
        return BB_ERROR(BB_ERR_BAD_REQUEST, "WebSocket text payload is not valid UTF-8.");
    if (frame->opcode == BB_WS_CLOSE)
    {
        if (frame->payload_length == 1)
            return BB_ERROR(BB_ERR_BAD_REQUEST, "Invalid WebSocket close payload.");
        if (frame->payload_length >= 2)
        {
            uint16_t network_code;
            memcpy(&network_code, frame->payload, sizeof(network_code));
            if (!_ws_close_code_valid(ntohs(network_code)) ||
                !_ws_utf8_valid((const uint8_t *)frame->payload + 2, frame->payload_length - 2))
                return BB_ERROR(BB_ERR_BAD_REQUEST, "Invalid WebSocket close code or reason.");
        }
    }

    const int masked = (ws->mode == BB_WEBSOCKET_CLIENT);

    /* RFC 6455 5.2: <126 fits the 7-bit length, <=0xFFFF uses a 16-bit extension (126), else 64-bit (127). */
    const uint64_t payload_length = (uint64_t) frame->payload_length;
    size_t ext_len = 0;
    if (payload_length > 0xFFFF)
    {
        ext_len = 8;
    }
    else if (payload_length >= 126)
    {
        ext_len = 2;
    }
    size_t header_size = 2 + ext_len + (masked ? 4 : 0);
    if (frame->payload_length > SIZE_MAX - header_size)
        return BB_ERROR(BB_ERR_BAD_REQUEST, "WebSocket frame is too large.");
    size_t size = header_size + frame->payload_length;

    uint8_t *buffer = malloc(size ? size : 1);

    if (!buffer)
    {
        return BB_ERROR(BB_ERR_ALLOC, "Allocation failed");
    }

    uint8_t *out = buffer;
    size_t pos = 0;

    /* FIN + opcode */
    out[pos++] = 0x80 | (frame->opcode & 0x0F);

    /* Length + MASK bit */
    if (payload_length < 126)
    {
        out[pos++] =
            (masked ? 0x80 : 0x00) |
            (uint8_t) payload_length;
    }
    else if (payload_length <= 0xFFFF)
    {
        out[pos++] = (masked ? 0x80 : 0x00) | 126;
        out[pos++] = (payload_length >> 8) & 0xff;
        out[pos++] = payload_length & 0xff;
    }
    else
    {
        out[pos++] = (masked ? 0x80 : 0x00) | 127;
        for (int shift = 56; shift >= 0; shift -= 8)
        {
            out[pos++] = (payload_length >> shift) & 0xff;
        }
    }

    if (masked)
    {
        uint8_t mask[4];

        /* RFC 6455 5.3: the masking key must be unpredictable. */
        if (bb_random_bytes(mask, sizeof(mask)) != 0)
        {
            free(buffer);
            return BB_ERROR(BB_ERR_NETWORK, "Random generation failed");
        }

        memcpy(out + pos, mask, 4);
        pos += 4;

        for (size_t i = 0; i < frame->payload_length; i++)
        {
            out[pos + i] =
                ((const uint8_t *)frame->payload)[i] ^
                mask[i & 3];
        }

        pos += frame->payload_length;
    }
    else
    {
        if (frame->payload_length > 0)
        {
            memcpy(out + pos, frame->payload, frame->payload_length);
        }
        pos += frame->payload_length;
    }

    int rc = bb_connection_buffer_add(conn, (char *)buffer, pos);
    if (rc != 0)
    {
        free(buffer);
        return BB_ERROR(BB_ERR_ALLOC, "Allocation failed.");
    }

    if (frame->opcode == BB_WS_CLOSE)
    {
        ws->close_sent = true;
        _bb_ws_set_state(ws, BB_WS_STATE_CLOSING);
    }

    return BB_SUCCESS();
}

bb_error_t bb_websocket_queue_text(bb_websocket_t *ws, const char *text)
{
    if (!text)
        return BB_ERROR(BB_ERR_NULL, "Null WebSocket text payload.");
    bb_ws_frame_t frame = {0};

    frame.fin = 1;
    frame.opcode = BB_WS_TEXT;

    frame.payload = (char *)text;
    frame.payload_length = strlen(text);

    return bb_websocket_queue_frame(ws, &frame);
}

bb_error_t bb_websocket_queue_binary(bb_websocket_t *ws, const void *data, size_t length)
{
    if (!data && length > 0)
    {
        return BB_ERROR(BB_ERR_INTERNAL, "Invalid payload");
    }

    bb_ws_frame_t frame = {0};

    frame.fin = 1;
    frame.opcode = BB_WS_BINARY;

    frame.payload = (char *)data;
    frame.payload_length = length;

    return bb_websocket_queue_frame(ws, &frame);
}

static bb_error_t _bb_websocket_queue_control(bb_websocket_t *ws, bb_ws_opcode_t opcode, const void *payload, size_t length)
{
    bb_ws_frame_t frame = {0};

    frame.fin = 1;
    frame.opcode = opcode;

    frame.payload = (char *)payload;
    frame.payload_length = length;

    return bb_websocket_queue_frame(ws, &frame);
}

bb_error_t bb_websocket_queue_ping(bb_websocket_t *ws, const void *payload, size_t length)
{
    return _bb_websocket_queue_control(ws, BB_WS_PING, payload, length);
}

bb_error_t bb_websocket_queue_pong(bb_websocket_t *ws, const void *payload, size_t length)
{
    return _bb_websocket_queue_control(ws, BB_WS_PONG, payload, length);
}

bb_error_t bb_websocket_queue_close(bb_websocket_t *ws, uint16_t code, const char *reason)
{
    if (!_ws_close_code_valid(code))
        return BB_ERROR(BB_ERR_BAD_REQUEST, "Invalid WebSocket close code.");
    uint8_t payload[125];
    size_t length = 2;

    uint16_t network = htons(code);

    memcpy(payload, &network, sizeof(network));

    if (reason)
    {
        size_t reason_length = strlen(reason);

        if (reason_length > 123)
            return BB_ERROR(BB_ERR_BAD_REQUEST, "WebSocket close reason exceeds 123 bytes.");
        if (!_ws_utf8_valid((const uint8_t *)reason, reason_length))
            return BB_ERROR(BB_ERR_BAD_REQUEST, "WebSocket close reason is not valid UTF-8.");
        memcpy(payload + 2, reason, reason_length);

        length += reason_length;
    }
    return _bb_websocket_queue_control(ws, BB_WS_CLOSE, payload, length);
}

#define BB_WS_DEFAULT_CLOSE_TIMEOUT_MS 5000u

static void _websocket_after_write(bb_task_t *task, void *userdata);
static void _websocket_write_error(bb_task_t *task, void *userdata);

/*
 * Closing handshake.
 *
 *   local close     queue our Close -> flush it -> wait for the peer's Close
 *                   -> close the connection
 *   peer's Close    queue the echo  -> flush it -> close the connection
 *   failing         queue our Close -> flush it -> close the connection
 *
 * "Flush" goes through the connection's normal write machinery: one write
 * attempt now and, if the socket is full, a write watcher that finishes the job
 * when it becomes writable (TLS readiness flips included). A deadline bounds the
 * whole thing so a stalled or silent peer cannot hold the connection open.
 */

/* Owner pointer hygiene: the timer's cleanup is the only place that clears it,
 * so it is never left dangling by completion, cancellation or runtime shutdown. */
static void _bb_ws_close_timer_cleanup(bb_task_t *task, void *userdata, bb_task_result_t result)
{
    (void)task;
    (void)result;
    bb_websocket_t *ws = userdata;
    ws->close_timer = NULL;
}

static void _bb_ws_close_timeout(bb_task_t *task, void *userdata)
{
    (void)task;
    bb_websocket_t *ws = userdata;

    if (!ws || ws->destroy_pending || !ws->async_conn)
    {
        return;
    }

    /* Deadline passed: drop the connection. The disconnect handler runs the
     * close callback and may destroy the session; nothing touches it after. */
    bb_async_connection_close(ws->async_conn);
}

void bb_websocket_set_close_timeout(bb_websocket_t *ws, uint32_t timeout_ms)
{
    if (ws)
    {
        ws->close_timeout_ms = timeout_ms;
    }
}

/* If no deadline can be armed the handshake must not wait for the peer. */
static void _bb_ws_arm_close_timer(bb_websocket_t *ws)
{
    if (ws->close_timer)
    {
        return;
    }

    if (ws->runtime && !ws->destroy_pending)
    {
        uint32_t timeout_ms = ws->close_timeout_ms ? ws->close_timeout_ms : BB_WS_DEFAULT_CLOSE_TIMEOUT_MS;

        ws->close_timer = bb_runtime_set_timeout_ex(ws->runtime, timeout_ms, &(bb_task_config_t) {
            .run = _bb_ws_close_timeout,
            .cleanup = _bb_ws_close_timer_cleanup,
            .userdata = ws
        });
    }

    if (!ws->close_timer)
    {
        ws->close_fail = true;
    }
}

/* Closes the connection once the handshake is complete from our side. The
 * session may be gone when this returns. */
static void _bb_ws_maybe_finish_close(bb_websocket_t *ws)
{
    if (!ws->close_sent || !ws->close_flushed)
    {
        return;
    }

    if (!ws->close_received && !ws->close_fail)
    {
        return; /* still waiting for the peer's Close, until the deadline */
    }

    /* Clean transport shutdown (for TLS: our close_notify, delivered even through
     * a full send buffer) before the connection goes. The same deadline that
     * bounds the handshake bounds this, and a timeout still closes at once. */
    if (ws->async_conn)
    {
        bb_async_connection_shutdown(ws->async_conn, ws->close_timeout_ms ? ws->close_timeout_ms : BB_WS_DEFAULT_CLOSE_TIMEOUT_MS);
    }
}

/* Called whenever the output buffer has been fully written. */
static void _bb_ws_note_write_complete(bb_websocket_t *ws)
{
    if (ws->close_sent && !ws->close_flushed &&
        ws->async_conn && ws->async_conn->connection && !ws->async_conn->connection->write_data)
    {
        ws->close_flushed = true;
    }

    _bb_ws_maybe_finish_close(ws);
}

/*
 * One write attempt; whatever does not fit is left to a write watcher, so a
 * send never depends on a later read event to get its data out. The session may
 * be gone when this returns (a completed close ends the connection).
 */
static bb_error_t _bb_ws_flush(bb_websocket_t *ws)
{
    bb_connection_t *conn = ws->async_conn ? ws->async_conn->connection : NULL;

    if (!conn)
    {
        return BB_ERROR(BB_ERR_INTERNAL, "Websocket not connected");
    }

    if (BB_FAILED(bb_connection_write(conn)))
    {
        return BB_ERROR(BB_ERR_IO, "Write failed");
    }

    if (!conn->write_data)
    {
        _bb_ws_note_write_complete(ws);
        return BB_SUCCESS();
    }

    if (BB_FAILED(bb_async_connection_create_write_task(ws->async_conn, _websocket_after_write, _websocket_write_error, ws)))
    {
        return BB_ERROR(BB_ERR_INTERNAL, "Couldn't schedule write task.");
    }

    return BB_SUCCESS();
}

/* Common precondition of every application send. */
static bb_error_t _bb_ws_check_sendable(const bb_websocket_t *ws)
{
    if (!ws)
        return BB_ERROR(BB_ERR_INTERNAL, "Websocket not connected");
    if (ws->state != BB_WS_STATE_OPEN || ws->close_sent)
        return BB_ERROR(BB_ERR_CONNECTION_CLOSED, "WebSocket is closing or closed.");
    if (!ws->async_conn || !ws->async_conn->connection)
        return BB_ERROR(BB_ERR_INTERNAL, "Websocket not connected");
    return BB_SUCCESS();
}

bb_error_t bb_websocket_send_text_n(bb_websocket_t *ws, const void *data, size_t length)
{
    bb_error_t sendable = _bb_ws_check_sendable(ws);
    if (BB_FAILED(sendable))
        return sendable;
    if ((!data && length > 0) || length > BB_WS_MAX_MESSAGE_SIZE)
        return BB_ERROR(BB_ERR_BAD_REQUEST, "Invalid or oversized WebSocket text payload.");

    bb_ws_frame_t frame = {0};
    frame.fin = 1;
    frame.opcode = BB_WS_TEXT;
    frame.payload = (char *)data;
    frame.payload_length = length;

    bb_error_t err = bb_websocket_queue_frame(ws, &frame);
    if (BB_FAILED(err))
        return err;

    return _bb_ws_flush(ws);
}

bb_error_t bb_websocket_send_text(bb_websocket_t *ws, const char *text)
{
    if (!text)
        return BB_ERROR(BB_ERR_NULL, "Null WebSocket text payload.");
    return bb_websocket_send_text_n(ws, text, strlen(text));
}

bb_error_t bb_websocket_send_binary(bb_websocket_t *ws, const void *data, size_t length)
{
    bb_error_t sendable = _bb_ws_check_sendable(ws);

    if (BB_FAILED(sendable))
    {
        return sendable;
    }

    bb_error_t err = bb_websocket_queue_binary(ws, data, length);

    if (BB_FAILED(err))
    {
        return err;
    }

    return _bb_ws_flush(ws);
}

static bb_error_t bb_websocket_send_pong(bb_websocket_t *ws, const void *payload, size_t length)
{
    bb_error_t sendable = _bb_ws_check_sendable(ws);

    if (BB_FAILED(sendable))
    {
        return sendable;
    }

    bb_error_t err = bb_websocket_queue_pong(ws, payload, length);

    if (BB_FAILED(err))
    {
        return err;
    }

    return _bb_ws_flush(ws);
}

bb_error_t bb_websocket_send_ping(bb_websocket_t *ws, const void *payload, size_t length)
{
    bb_error_t sendable = _bb_ws_check_sendable(ws);

    if (BB_FAILED(sendable))
    {
        return sendable;
    }

    bb_error_t err = bb_websocket_queue_ping(ws, payload, length);

    if (BB_FAILED(err))
    {
        return err;
    }

    return _bb_ws_flush(ws);
}

/*
 * Starts the closing handshake. `fail_connection` is for protocol failures
 * (RFC 6455 7.1.7): send the Close, then drop the connection without waiting
 * for the peer to answer.
 */
static bb_error_t _bb_ws_start_close(bb_websocket_t *ws, uint16_t code, const char *reason, bool fail_connection)
{
    bb_error_t sendable = _bb_ws_check_sendable(ws);

    if (BB_FAILED(sendable))
    {
        return sendable;
    }

    bb_error_t err = bb_websocket_queue_close(ws, code, reason);

    if (BB_FAILED(err))
    {
        return err;
    }

    ws->close_fail = fail_connection;
    _bb_ws_arm_close_timer(ws);

    err = _bb_ws_flush(ws);

    if (BB_FAILED(err) && ws->async_conn)
    {
        /* The transport is unusable; there is nothing left to hand-shake with. */
        bb_async_connection_close(ws->async_conn);
    }

    return err;
}

/*
 * Queues the Close frame and returns; delivery and the rest of the handshake
 * happen in the event loop. The session is CLOSING from here on.
 */
bb_error_t bb_websocket_send_close(bb_websocket_t *ws, uint16_t code, const char *reason)
{
    if (!ws)
    {
        return BB_ERROR(BB_ERR_INTERNAL, "Websocket not connected");
    }

    /* A completed close tears the connection down and its callback may
     * destroy the session while we are still on the stack. */
    _bb_ws_guard_enter(ws);
    bb_error_t err = _bb_ws_start_close(ws, code, reason, false);
    _bb_ws_guard_leave(ws);

    return err;
}

static void _websocket_after_write(bb_task_t *task, void *userdata)
{
    (void) task;
    bb_websocket_t *ws = userdata;
    bb_error_t err = bb_websocket_create_read_task(ws);
    if (BB_FAILED(err))
    {
        bb_async_connection_close(ws->async_conn);
        return;
    }

    /* A buffered Close frame may just have gone out. */
    _bb_ws_note_write_complete(ws);
}

static void _websocket_write_error(bb_task_t *task, void *userdata)
{
    (void) task;
    bb_websocket_t *ws = userdata;
    bb_async_connection_close(ws->async_conn);
}

static void _websocket_read_error(bb_error_t err, void *userdata)
{
    bb_websocket_t *ws = userdata;
    if (!ws || ws->destroy_pending || !ws->async_conn)
        return;

    /* RFC 6455 requires a protocol Close response before the connection is
     * dropped. Invalid UTF-8 uses 1007; other framing/sequence violations use
     * 1002. Transport and allocation failures still close without a protocol
     * status because they are not peer protocol violations. */
    if (err.code == BB_ERR_BAD_REQUEST)
    {
        uint16_t code = (err.msg && strstr(err.msg, "UTF-8") != NULL) ? 1007 : 1002;
        _bb_ws_guard_enter(ws);
        (void)_bb_ws_start_close(ws, code, NULL, true);
        _bb_ws_guard_leave(ws);
        return;
    }
    bb_async_connection_close(ws->async_conn);
}

static bb_error_t _ws_fragment_append(bb_websocket_t *ws, const void *data, size_t length)
{
    if (ws->fragment_length > BB_WS_MAX_MESSAGE_SIZE ||
        length > SIZE_MAX - ws->fragment_length ||
        length > BB_WS_MAX_MESSAGE_SIZE - ws->fragment_length)
        return BB_ERROR(BB_ERR_BAD_REQUEST, "WebSocket message is too large.");
    size_t needed = ws->fragment_length + length;
    if (needed > ws->fragment_capacity)
    {
        size_t capacity = ws->fragment_capacity ? ws->fragment_capacity : 256;
        while (capacity < needed)
        {
            if (capacity > SIZE_MAX / 2) { capacity = needed; break; }
            capacity *= 2;
        }
        uint8_t *next = realloc(ws->fragment_data, capacity ? capacity : 1);
        if (!next)
            return BB_ERROR(BB_ERR_ALLOC, "Failed to assemble fragmented WebSocket message.");
        ws->fragment_data = next;
        ws->fragment_capacity = capacity;
    }
    if (length)
        memcpy(ws->fragment_data + ws->fragment_length, data, length);
    ws->fragment_length = needed;
    return BB_SUCCESS();
}

static bb_error_t _ws_dispatch_data_message(bb_websocket_t *ws, uint8_t opcode,
                                             const void *payload, size_t length)
{
    if (opcode == BB_WS_TEXT && !_ws_utf8_valid(payload, length))
        return BB_ERROR(BB_ERR_BAD_REQUEST, "WebSocket text message is not valid UTF-8.");
    bb_ws_message_t *msg = bb_ws_message_create(
        opcode == BB_WS_TEXT ? BB_WS_MESSAGE_TEXT : BB_WS_MESSAGE_BINARY, payload, length);
    if (!msg)
        return BB_ERROR(BB_ERR_ALLOC, "Failed to allocate WebSocket message.");
    if (ws->handler)
        ws->handler(ws, msg);
    bb_ws_message_destroy(msg);
    return BB_SUCCESS();
}

bb_error_t bb_websocket_process_data_frame(bb_websocket_t *ws, const bb_ws_frame_t *frame)
{
    /* Not OPEN: the application no longer receives messages (same rule as the
     * browser WebSocket API). The frame was validated by the reader; drop it. */
    if (ws && ws->state != BB_WS_STATE_OPEN)
    {
        return BB_SUCCESS();
    }

    if (!ws || !frame || (frame->payload_length && !frame->payload) ||
        frame->payload_length > SIZE_MAX || frame->payload_length > BB_WS_MAX_MESSAGE_SIZE)
        return BB_ERROR(BB_ERR_BAD_REQUEST, "Invalid or oversized WebSocket data frame.");
    if (frame->opcode == BB_WS_CONTINUATION)
    {
        if (ws->fragment_opcode == 0)
            return BB_ERROR(BB_ERR_BAD_REQUEST, "Unexpected WebSocket continuation frame.");
        bb_error_t err = _ws_fragment_append(ws, frame->payload, (size_t)frame->payload_length);
        if (BB_FAILED(err)) return err;
        if (frame->fin)
        {
            err = _ws_dispatch_data_message(ws, ws->fragment_opcode,
                                            ws->fragment_data, ws->fragment_length);
            ws->fragment_opcode = 0;
            ws->fragment_length = 0;
            return err;
        }
        return BB_SUCCESS();
    }

    if (frame->opcode != BB_WS_TEXT && frame->opcode != BB_WS_BINARY)
        return BB_ERROR(BB_ERR_BAD_REQUEST, "Invalid WebSocket data-frame opcode.");
    if (ws->fragment_opcode != 0)
        return BB_ERROR(BB_ERR_BAD_REQUEST, "New data frame received during fragmented WebSocket message.");

    if (frame->fin)
        return _ws_dispatch_data_message(ws, frame->opcode, frame->payload,
                                         (size_t)frame->payload_length);

    ws->fragment_opcode = frame->opcode;
    ws->fragment_length = 0;
    return _ws_fragment_append(ws, frame->payload, (size_t)frame->payload_length);
}

static bb_read_status_t _websocket_read_step_impl(bb_websocket_t *ws)
{
    bb_ws_frame_t frame = {0};

    bb_error_t err = bb_websocket_read_frames(ws, &frame);

    if (err.code == BB_ERR_INTERNAL)
    {
        return (bb_read_status_t){ BB_READ_MORE, BB_SUCCESS() };
    }

    if (BB_FAILED(err))
    {
        return (bb_read_status_t){ BB_READ_ERROR, err };
    }

    for (bb_ws_frame_t *current = &frame; current; current = current->next)
    {
        /* A handler/callback below may have destroyed the session. */
        if (ws->destroy_pending)
        {
            break;
        }

        ws->waiting_for_pong = false;
        ws->missed_pongs = 0;

        switch (current->opcode)
        {
            case BB_WS_CONTINUATION:
            case BB_WS_TEXT:
            case BB_WS_BINARY:
            {
                bb_error_t message_err = bb_websocket_process_data_frame(ws, current);
                if (BB_FAILED(message_err))
                {
                    bb_ws_frame_destroy(&frame);
                    return (bb_read_status_t){ BB_READ_ERROR, message_err };
                }
                break;
            }
            case BB_WS_PING:
                if (ws->state != BB_WS_STATE_OPEN)
                    break;   /* closing: no more frames from us but the Close */
                if (BB_FAILED(bb_websocket_send_pong(ws, current->payload, (size_t)current->payload_length)))
                {
                    bb_ws_frame_destroy(&frame);
                    return (bb_read_status_t){ BB_READ_ERROR, BB_ERROR(BB_ERR_IO, "Failed to respond to WebSocket ping.") };
                }
                break;
            case BB_WS_PONG:
                if (ws->pong_cb)
                    ws->pong_cb(ws, current->payload, (size_t)current->payload_length, ws->pong_userdata);
                break;
            case BB_WS_CLOSE:
            {
                if (ws->close_received)
                    break;   /* a repeated Close changes nothing */

                /* The peer's Close starts (or completes) the closing handshake. */
                ws->close_received = true;
                _bb_ws_set_state(ws, BB_WS_STATE_CLOSING);

                if (!ws->close_sent)
                {
                    /* Echo the peer's exact Close payload. In particular, an
                     * empty Close payload must not be rewritten as status
                     * 1000. The connection closes once the echo is out. */
                    bb_ws_frame_t reply = {0};
                    reply.fin = 1;
                    reply.opcode = BB_WS_CLOSE;
                    reply.payload = current->payload;
                    reply.payload_length = current->payload_length;

                    if (BB_FAILED(bb_websocket_queue_frame(ws, &reply)))
                    {
                        if (ws->async_conn)
                            bb_async_connection_close(ws->async_conn);
                    }
                    else
                    {
                        _bb_ws_arm_close_timer(ws);
                        if (BB_FAILED(_bb_ws_flush(ws)) && ws->async_conn)
                            bb_async_connection_close(ws->async_conn);
                    }
                }
                else
                {
                    /* We started the close and this is the peer's answer. */
                    _bb_ws_maybe_finish_close(ws);
                }

                bb_ws_frame_destroy(&frame);
                return (bb_read_status_t){ BB_READ_DONE, BB_SUCCESS() };
            }
        }
    }

    bb_ws_frame_destroy(&frame);

    if (ws->destroy_pending)
    {
        return (bb_read_status_t){ BB_READ_DONE, BB_SUCCESS() };
    }

    if (ws->async_conn && ws->async_conn->connection && ws->async_conn->connection->write_data && ws->async_conn->connection->write_data->write_buffer)
    {
        if (BB_FAILED(bb_async_connection_create_write_task(ws->async_conn, _websocket_after_write, _websocket_write_error, ws)))
        {
            return (bb_read_status_t){ BB_READ_ERROR, BB_ERROR(BB_ERR_INTERNAL, "Couldn't schedule write task.") };
        }
    }

    return (bb_read_status_t){ BB_READ_MORE, BB_SUCCESS() };
}

static bb_read_status_t _websocket_read_step(void *userdata)
{
    bb_websocket_t *ws = userdata;

    _bb_ws_guard_enter(ws);
    bb_read_status_t status = _websocket_read_step_impl(ws);
    _bb_ws_guard_leave(ws);

    return status;
}

bb_error_t bb_websocket_create_read_task(bb_websocket_t *ws)
{
    if (!ws)
    {
        return BB_ERROR(BB_ERR_NULL, "Null websocket.");
    }

    bb_error_t err = bb_async_connection_create_read_task(ws->async_conn, _websocket_read_step, _websocket_read_error, ws);
    if (BB_FAILED(err))
    {
        bb_async_connection_close(ws->async_conn);
    }
    return err;
}
