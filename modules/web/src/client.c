#include "blue-bird/web/client.h"
#include "http/parser.h"
#include "http/response.h"
#include "connection/connection.h"
#include "connection/async_connection.h"
#include "client_internal.h"

#include "blue-bird/web/error.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct {
    bb_client_t *client;
    bb_client_callback_t callback;
    void *userdata;
} _bb_client_task_data_t;

bb_client_t *bb_client_create_on_runtime(bb_runtime_t *runtime)
{
    if (!runtime)
    {
        return NULL;
    }
    bb_client_t *client = malloc(sizeof(bb_client_t));
    if (!client)
    {
        return NULL;
    }
    client->req = bb_request_client_create();
    if (!client->req)
    {
        free(client);
        return NULL;
    }
    client->res = bb_response_create();
    if (!client->res)
    {
        bb_request_destroy(client->req);
        free(client);
        return NULL;
    }
    client->async_conn = NULL;
    client->connection = NULL;
    client->runtime = runtime;
    client->http_parser = NULL;
    client->parsed_offset = 0;
    client->tls_ctx = NULL;
    return client;
}

void bb_client_destroy(bb_client_t *client)
{
    if (!client) return;

    if (client->async_conn)
    {
        bb_async_connection_destroy(client->async_conn);
    }

    if (client->req) bb_request_destroy(client->req);
    if (client->res) bb_response_destroy(client->res);
    if (client->http_parser) bb_http_parser_destroy(client->http_parser);
    if (client->tls_ctx) bb_tls_context_destroy(client->tls_ctx);
    free(client);
}

void bb_client_reset(bb_client_t *client)
{
    if (!client)
    {
        return;
    }
    bb_client_close(client);
    bb_request_reset(client->req);
    bb_response_reset(client->res);
    if (client->http_parser)
        bb_http_parser_reset(client->http_parser);
    client->parsed_offset = 0;
}

void bb_client_close(bb_client_t *client)
{
    if (!client) return;

    if (client->async_conn)
    {
        bb_async_connection_destroy(client->async_conn);
        client->async_conn = NULL;
    }
    if (client->connection)
    {
        bb_connection_destroy(client->connection);
        client->connection = NULL;
    }
}

bb_request_t *bb_client_get_request(bb_client_t *client)
{
    return client->req;
}

bb_response_t *bb_client_get_response(bb_client_t *client)
{
    return client->res;
}

bb_error_t bb_client_set_tls_config(bb_client_t *client, const bb_tls_client_config_t *config)
{
    if (!client)
        return BB_ERROR(BB_ERR_NULL, "Invalid client.");

    bb_tls_context_t *replacement = NULL;
    if (config)
    {
        bb_error_t err = BB_SUCCESS();
        replacement = bb_tls_context_create_client(config, &err);
        if (!replacement)
            return BB_FAILED(err) ? err : BB_ERROR(BB_ERR_TLS_CONFIG, "Failed to create TLS client context.");
    }

    if (client->tls_ctx)
        bb_tls_context_destroy(client->tls_ctx);
    client->tls_ctx = replacement;
    return BB_SUCCESS();
}

static bool _client_request_uses_tls(bb_client_t *client)
{
    const char *scheme = client ? bb_request_get_scheme(client->req) : NULL;
    return scheme && strcmp(scheme, "https") == 0;
}

static bb_error_t _client_ensure_tls_context(bb_client_t *client)
{
    if (!_client_request_uses_tls(client) || client->tls_ctx)
        return BB_SUCCESS();

    bb_error_t err = BB_SUCCESS();
    client->tls_ctx = bb_tls_context_create_client(NULL, &err);
    if (!client->tls_ctx)
        return BB_FAILED(err) ? err : BB_ERROR(BB_ERR_TLS_UNSUPPORTED, "Outbound TLS is unavailable.");

    return BB_SUCCESS();
}

static bb_error_t _client_prepare_tls(bb_client_t *client, bb_connection_t *connection)
{
    if (!_client_request_uses_tls(client))
        return BB_SUCCESS();

    bb_error_t err = _client_ensure_tls_context(client);
    if (BB_FAILED(err))
        return err;

    const char *host = bb_request_get_host(client->req);
    if (!host || bb_connection_upgrade_to_tls_client(connection, client->tls_ctx, host) != 0)
        return BB_ERROR(BB_ERR_TLS_HANDSHAKE, "Failed to initialize outbound TLS transport.");

    return BB_SUCCESS();
}

// Sync Client:
bb_error_t bb_client_connect(bb_client_t *client)
{
    if (!client || !client->req)
    {
        return BB_ERROR(BB_ERR_UNKNOWN, "Invalid client or request");
    }

    const char *host = bb_request_get_host(client->req);
    int port = bb_request_get_port(client->req);

    if (!host || port <= 0)
    {
        return BB_ERROR(BB_ERR_UNKNOWN, "Invalid host or port");
    }

    bb_error_t tls_err = _client_ensure_tls_context(client);
    if (BB_FAILED(tls_err))
        return tls_err;

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);

    /* create connection */
    bb_connection_t *new_conn = bb_connection_connect(host, port_str);
    if (!new_conn)
    {
        return BB_ERROR(BB_ERR_NETWORK, "Failed to create connection");
    }
    tls_err = _client_prepare_tls(client, new_conn);
    if (BB_FAILED(tls_err))
    {
        bb_connection_destroy(new_conn);
        return tls_err;
    }
    if (new_conn->state == BB_CONNECTION_HANDSHAKE)
    {
        tls_err = bb_connection_perform_tls_handshake(new_conn);
        if (BB_FAILED(tls_err))
        {
            bb_connection_destroy(new_conn);
            return tls_err;
        }
    }

    if (client->connection)
    {
        bb_connection_destroy(client->connection);
    }
    client->connection = new_conn;
    return BB_SUCCESS();
}

bb_error_t bb_client_send(bb_client_t *client)
{
    if (!client || !client->req)
        return BB_ERROR(BB_ERR_UNKNOWN,"Invalid client or request");

    if (!client->connection)
        return BB_ERROR(BB_ERR_UNKNOWN, "Client not connected");

    char *buffer = NULL;
    size_t length = 0;
    if (bb_request_serialize(client->req, &buffer, &length) != 0 || !buffer)
        return BB_ERROR(BB_ERR_BAD_REQUEST, "Failed to serialize HTTP request.");
    if (bb_connection_buffer_add(client->connection, buffer, length) != 0)
        return BB_ERROR(BB_ERR_ALLOC, "Failed to queue HTTP request.");

    bb_error_t err = bb_connection_write(client->connection);
    if (BB_FAILED(err))
    {
        return BB_ERROR(BB_ERR_IO, "Write failed");
    }
    return BB_SUCCESS();
}

bb_error_t bb_client_receive(bb_client_t *client)
{
    if (!client || !client->res)
        return BB_ERROR(BB_ERR_UNKNOWN, "Invalid client or response");

    if (!client->connection)
        return BB_ERROR(BB_ERR_UNKNOWN, "Client not connected");

    bb_connection_t *conn = client->connection;

    if (!client->http_parser)
    {
        client->http_parser = bb_http_parser_create_response();
        if (!client->http_parser)
            return BB_ERROR(BB_ERR_ALLOC, "Failed to create HTTP parser");
        client->parsed_offset = 0;
    }

    for (;;)
    {
        size_t available = conn->buffer_length - client->parsed_offset;
        bb_http_parse_status_t status = bb_http_parser_feed(
            client->http_parser,
            (const uint8_t *)conn->buffer + client->parsed_offset,
            available);
        client->parsed_offset += bb_http_parser_last_consumed(client->http_parser);

        if (status == BB_HTTP_PARSE_COMPLETE)
            break;
        if (status == BB_HTTP_PARSE_ERROR)
            return BB_ERROR(BB_ERR_BAD_REQUEST, bb_http_parser_error(client->http_parser));

        bb_error_t err = bb_connection_read(conn);
        if (err.code == BB_ERR_IO)
            return BB_ERROR(BB_ERR_IO, "Read failed");
        if (err.code == BB_ERR_CONNECTION_CLOSED)
            return BB_ERROR(BB_ERR_CONNECTION_CLOSED, "Connection closed before response was complete");
        if (BB_FAILED(err))
            return err;
    }

    if (bb_response_from_parsed(bb_http_parser_get_response(client->http_parser), client->res) != 0)
        return BB_ERROR(BB_ERR_UNKNOWN, "Failed to build response");

    return BB_SUCCESS();
}

// Async Client:
static void _client_read_error(bb_error_t err, void *userdata)
{
    _bb_client_task_data_t *data = userdata;

    data->callback(data->client, err, data->userdata);

    bb_client_close(data->client);
    free(data);
}

static bb_read_status_t _client_read_step(void *userdata)
{
    _bb_client_task_data_t *data = userdata;

    bb_client_t *client = data->client;
    bb_async_connection_t *async_conn = client->async_conn;
    bb_connection_t *conn = async_conn->connection;

    if (!client->http_parser)
    {
        client->http_parser = bb_http_parser_create_response();
        if (!client->http_parser)
            return (bb_read_status_t){ BB_READ_ERROR, BB_ERROR(BB_ERR_ALLOC, "Failed to create HTTP parser") };
        client->parsed_offset = 0;
    }

    if (client->parsed_offset > conn->buffer_length)
        return (bb_read_status_t){ BB_READ_ERROR, BB_ERROR(BB_ERR_INTERNAL, "HTTP parser buffer offset is invalid") };

    size_t available = conn->buffer_length - client->parsed_offset;
    bb_http_parse_status_t status = bb_http_parser_feed(
        client->http_parser,
        (const uint8_t *)conn->buffer + client->parsed_offset,
        available);
    client->parsed_offset += bb_http_parser_last_consumed(client->http_parser);

    if (status == BB_HTTP_PARSE_INCOMPLETE)
        return (bb_read_status_t){ BB_READ_MORE, BB_SUCCESS() };

    if (status == BB_HTTP_PARSE_ERROR)
        return (bb_read_status_t){ BB_READ_ERROR, BB_ERROR(BB_ERR_BAD_REQUEST, bb_http_parser_error(client->http_parser)) };

    if (bb_response_from_parsed(bb_http_parser_get_response(client->http_parser), client->res))
    {
        return (bb_read_status_t){ BB_READ_ERROR, BB_ERROR(BB_ERR_INTERNAL, "Response parse failed") };
    }

    data->callback(client, BB_SUCCESS(), data->userdata);
    bb_client_close(client);
    free(data);

    return (bb_read_status_t){ BB_READ_DONE, BB_SUCCESS() };
}

static void _client_after_write(bb_task_t *task, void *userdata)
{
    (void) task;
    _bb_client_task_data_t *data = userdata;
    bb_error_t err = bb_async_connection_create_read_task(
        data->client->async_conn, _client_read_step, _client_read_error, data);
    if (BB_FAILED(err))
        _client_read_error(err, data);
}

static void _client_write_error(bb_task_t *task, void *userdata)
{
    (void) task;
    _bb_client_task_data_t *data = userdata;
    data->callback(data->client, BB_ERROR(BB_ERR_IO, "Write failed"), data->userdata);
    bb_client_close(data->client);
    free(data);
}

static bb_error_t _client_create_write_task(bb_client_t *client, bb_client_callback_t callback, void *userdata);

static bb_read_status_t _client_tls_handshake_step(void *userdata)
{
    _bb_client_task_data_t *data = userdata;
    bb_async_connection_t *async_conn = data->client->async_conn;

    /* The async read driver invokes this only after connection_read() has
     * completed the handshake and moved the connection out of HANDSHAKE. */
    if (!async_conn || !async_conn->connection ||
        async_conn->connection->state == BB_CONNECTION_HANDSHAKE)
        return (bb_read_status_t){ BB_READ_MORE, BB_SUCCESS() };

    bb_async_connection_pause_read(async_conn);
    bb_error_t err = _client_create_write_task(data->client, data->callback, data->userdata);
    if (BB_FAILED(err))
    {
        data->callback(data->client, err, data->userdata);
        bb_client_close(data->client);
    }

    /* The handshake read task is gone (paused or the client closed) and the
     * request phase carries its own task data: this one is spent either way. */
    free(data);
    return (bb_read_status_t){ BB_READ_DONE, BB_SUCCESS() };
}

static void _client_tls_handshake_error(bb_error_t err, void *userdata)
{
    _bb_client_task_data_t *data = userdata;
    data->callback(data->client, err, data->userdata);
    bb_client_close(data->client);
    free(data);
}

static bb_error_t _client_create_write_task(bb_client_t *client, bb_client_callback_t callback, void *userdata)
{
    _bb_client_task_data_t *data = malloc(sizeof(*data));
    if (!data)
    {
        return BB_ERROR(BB_ERR_ALLOC, "Allocation failed");
    }

    data->client = client;
    data->callback = callback;
    data->userdata = userdata;

    char *buffer = NULL;
    size_t length = 0;
    if (bb_request_serialize(client->req, &buffer, &length) != 0 || !buffer)
    {
        free(data);
        return BB_ERROR(BB_ERR_BAD_REQUEST, "Failed to serialize HTTP request.");
    }
    if (bb_connection_buffer_add(client->async_conn->connection, buffer, length) != 0)
    {
        free(data);
        return BB_ERROR(BB_ERR_ALLOC, "Failed to queue HTTP request.");
    }

    bb_error_t err = bb_async_connection_create_write_task(
        client->async_conn, _client_after_write, _client_write_error, data);
    if (BB_FAILED(err))
        free(data);
    return err;
}

void bb_client_execute_async(bb_client_t *client, bb_client_callback_t callback, void *userdata)
{
    if (!client || !client->req || !callback)
        return;

    const char *host = bb_request_get_host(client->req);
    int port = bb_request_get_port(client->req);
    if (!host || !*host || port <= 0 || port > 65535)
    {
        callback(client, BB_ERROR(BB_ERR_BAD_REQUEST, "Invalid host or port."), userdata);
        return;
    }

    bb_error_t err = _client_ensure_tls_context(client);
    if (BB_FAILED(err))
    {
        callback(client, err, userdata);
        return;
    }

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", port);

    client->async_conn = bb_async_connection_connect(client->runtime, host, port_str);
    if (!client->async_conn || !client->async_conn->connection)
    {
        callback(client, BB_ERROR(BB_ERR_NETWORK, "Connection failed"), userdata);
        return;
    }

    err = _client_prepare_tls(client, client->async_conn->connection);
    if (BB_FAILED(err))
    {
        callback(client, err, userdata);
        bb_client_close(client);
        return;
    }

    if (client->async_conn->connection->state == BB_CONNECTION_HANDSHAKE)
    {
        _bb_client_task_data_t *data = malloc(sizeof(*data));
        if (!data)
        {
            callback(client, BB_ERROR(BB_ERR_ALLOC, "Allocation failed"), userdata);
            bb_client_close(client);
            return;
        }
        data->client = client;
        data->callback = callback;
        data->userdata = userdata;
        err = bb_async_connection_create_read_task(client->async_conn,
            _client_tls_handshake_step, _client_tls_handshake_error, data);
        if (BB_FAILED(err))
        {
            free(data);
            callback(client, err, userdata);
            bb_client_close(client);
        }
        return;
    }

    err = _client_create_write_task(client, callback, userdata);
    if (BB_FAILED(err))
    {
        callback(client, err, userdata);
        bb_client_close(client);
        return;
    }
}
