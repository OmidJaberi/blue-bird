#include "blue-bird/web/server.h"
#include "blue-bird/web/client.h"
#include "blue-bird/web/websocket/websocket.h"
#include "blue-bird/utils/platform.h"

#include <blue-bird/error/assert.h>
#include <blue-bird/error/error.h>
#include <blue-bird/web/error.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(BB_WITH_TLS)

#include <pthread.h>

#include <openssl/ssl.h>
#include <openssl/err.h>

#if defined(_WIN32)
#define _BB_NULL_REDIRECT ">NUL 2>&1"
#else
#define _BB_NULL_REDIRECT ">/dev/null 2>&1"
#endif

#define TEST_PORT 8443

/* Fixed, non-unique directory name: this test binary runs once per
 * ctest invocation, so a temp-unique name (POSIX mkdtemp(), unavailable
 * on Windows anyway) isn't needed -- just don't collide with other test
 * fixtures. */
static char g_tmp_dir[] = "bb_https_pipeline_test_fixtures";
static char g_cert_path[512];
static char g_key_path[512];

static bb_runtime_t *server_runtime = NULL;
static bb_server_t *server = NULL;

/* ============================================================
 * Server
 * ============================================================ */

static bb_error_t root_handler(bb_request_t *req, bb_response_t *res)
{
    (void) req;
    bb_response_set_header(res, "Content-Type", "text/plain");
    bb_response_set_body(res, "Hello over TLS");
    return BB_SUCCESS();
}

static bb_error_t echo_body_handler(bb_request_t *req, bb_response_t *res)
{
    bb_http_message_t *msg = bb_request_get_message(req);
    const char *body = bb_message_get_body(msg);
    bb_response_set_header(res, "Content-Type", "text/plain");
    // bb_response_set_body() only reads/copies its argument (see
    // bb_message_set_body()); the non-const char* parameter is just an
    // API wart, not an ownership transfer.
    bb_response_set_body(res, (char *)(body ? body : ""));
    return BB_SUCCESS();
}

static bb_error_t large_response_handler(bb_request_t *req, bb_response_t *res)
{
    (void) req;
    const size_t size = 256 * 1024;
    char *body = malloc(size + 1);
    for (size_t i = 0; i < size; i++)
    {
        body[i] = 'a' + (char)(i % 26);
    }
    body[size] = '\0';
    bb_response_set_header(res, "Content-Type", "text/plain");
    bb_response_set_body(res, body);
    free(body);
    return BB_SUCCESS();
}

/* More than the kernel will buffer for a client that is not reading, so the
 * server finishes writing with its send buffer full. */
enum { HUGE_BODY_SIZE = 8 * 1024 * 1024 };

static bb_error_t huge_response_handler(bb_request_t *req, bb_response_t *res)
{
    (void) req;
    char *body = malloc(HUGE_BODY_SIZE + 1);
    BB_ASSERT(body != NULL);
    memset(body, 'z', HUGE_BODY_SIZE);
    body[HUGE_BODY_SIZE] = '\0';
    bb_response_set_header(res, "Content-Type", "text/plain");
    bb_response_set_body(res, body);
    free(body);
    return BB_SUCCESS();
}

static bb_error_t ws_echo_handler(bb_websocket_t *ws, const bb_ws_message_t *msg)
{
    if (bb_ws_message_get_type(msg) == BB_WS_MESSAGE_TEXT)
    {
        return bb_websocket_send_text_n(ws, bb_ws_message_get_data(msg), bb_ws_message_get_length(msg));
    }
    return BB_SUCCESS();
}

static void *server_thread(void *arg)
{
    (void) arg;

    server_runtime = bb_runtime_create();

    bb_tls_config_t tls_config = {
        .certificate_file = g_cert_path,
        .private_key_file = g_key_path,
    };

    bb_error_t err;
    server = bb_server_create_tls_on_runtime(server_runtime, TEST_PORT, &tls_config, &err);
    BB_ASSERT(server != NULL);

    bb_server_add_route(server, "GET", "/", root_handler);
    bb_server_add_route(server, "POST", "/echo", echo_body_handler);
    bb_server_add_route(server, "GET", "/large", large_response_handler);
    bb_server_add_route(server, "GET", "/huge", huge_response_handler);
    bb_server_add_websocket(server, "/ws", ws_echo_handler);

    bb_server_start(server);

    bb_runtime_run(server_runtime);

    bb_server_destroy(server);
    bb_runtime_destroy(server_runtime);

    return NULL;
}

/* ============================================================
 * Minimal raw TLS client helpers
 *
 * Raw OpenSSL clients continue to exercise the server independently.
 * Additional bb_client_t tests exercise integrated outbound HTTPS with
 * the generated self-signed certificate explicitly configured as a CA.
 * ============================================================ */

static bb_socket_t _connect_tcp(void)
{
    bb_socket_t fd = socket(AF_INET, SOCK_STREAM, 0);
    BB_ASSERT(!bb_socket_is_invalid(fd));

    struct sockaddr_in addr;
    addr.sin_family = AF_INET;
    addr.sin_port = htons(TEST_PORT);
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    BB_ASSERT(connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    return fd;
}

static SSL_CTX *_test_client_ctx(void)
{
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    BB_ASSERT(ctx != NULL);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, NULL); /* self-signed test fixture */
    return ctx;
}

static SSL *_tls_connect(bb_socket_t fd, SSL_CTX *ctx)
{
    SSL *ssl = SSL_new(ctx);
    BB_ASSERT(ssl != NULL);
    BB_ASSERT(SSL_set_fd(ssl, (int)fd) == 1);

    int rc = SSL_connect(ssl);
    BB_ASSERT(rc == 1);

    return ssl;
}

static void _ssl_send_all(SSL *ssl, const char *data, size_t len)
{
    size_t sent = 0;
    while (sent < len)
    {
        int n = SSL_write(ssl, data + sent, (int)(len - sent));
        BB_ASSERT(n > 0);
        sent += (size_t)n;
    }
}

/* Reads until the peer closes or `capacity` is exhausted. Good enough
 * for these short-lived, single-response test connections. */
static size_t _ssl_read_all(SSL *ssl, char *buf, size_t capacity)
{
    size_t total = 0;
    while (total < capacity - 1)
    {
        int n = SSL_read(ssl, buf + total, (int)(capacity - 1 - total));
        if (n <= 0)
            break;
        total += (size_t)n;
    }
    buf[total] = '\0';
    return total;
}

/* ============================================================
 * HTTPS tests
 * ============================================================ */

static void https_bb_client_sync_test(void)
{
    printf("\tTesting bb_client_t synchronous GET over HTTPS...\n");

    bb_client_t *client = bb_client_create();
    BB_ASSERT(client != NULL);

    bb_tls_client_config_t tls_config = { .ca_file = g_cert_path, .ca_path = NULL };
    bb_error_t err = bb_client_set_tls_config(client, &tls_config);
    BB_ASSERT(!BB_FAILED(err));

    err = bb_client_get(client, "https://localhost:8443/");
    BB_ASSERT(!BB_FAILED(err));
    BB_ASSERT(bb_response_get_status(bb_client_get_response(client)) == 200);
    BB_ASSERT(strcmp(bb_response_get_body(bb_client_get_response(client)), "Hello over TLS") == 0);

    bb_client_destroy(client);
}

static bb_runtime_t *g_client_runtime = NULL;
static bool g_async_client_succeeded = false;

static void _https_async_client_callback(bb_client_t *client, bb_error_t err, void *userdata)
{
    (void)userdata;
    if (!BB_FAILED(err) &&
        bb_response_get_status(bb_client_get_response(client)) == 200 &&
        strcmp(bb_response_get_body(bb_client_get_response(client)), "Hello over TLS") == 0)
    {
        g_async_client_succeeded = true;
    }
    bb_runtime_stop(g_client_runtime);
}

static void https_bb_client_async_test(void)
{
    printf("\tTesting bb_client_t asynchronous GET over HTTPS...\n");

    g_client_runtime = bb_runtime_create();
    BB_ASSERT(g_client_runtime != NULL);
    g_async_client_succeeded = false;

    bb_client_t *client = bb_client_create_on_runtime(g_client_runtime);
    BB_ASSERT(client != NULL);

    bb_tls_client_config_t tls_config = { .ca_file = g_cert_path, .ca_path = NULL };
    bb_error_t err = bb_client_set_tls_config(client, &tls_config);
    BB_ASSERT(!BB_FAILED(err));

    bb_client_get_async(client, "https://127.0.0.1:8443/", _https_async_client_callback, NULL);
    bb_runtime_run(g_client_runtime);

    BB_ASSERT(g_async_client_succeeded);
    bb_client_destroy(client);
    bb_runtime_destroy(g_client_runtime);
    g_client_runtime = NULL;
}

static void https_bb_client_rejects_hostname_mismatch_test(void)
{
    printf("\tTesting bb_client_t rejects an HTTPS hostname mismatch...\n");

    bb_client_t *client = bb_client_create();
    BB_ASSERT(client != NULL);

    bb_tls_client_config_t tls_config = { .ca_file = g_cert_path, .ca_path = NULL };
    bb_error_t err = bb_client_set_tls_config(client, &tls_config);
    BB_ASSERT(!BB_FAILED(err));

    err = bb_client_get(client, "https://127.0.0.2:8443/");
    BB_ASSERT(BB_FAILED(err));
    BB_ASSERT(err.code == BB_ERR_TLS_HANDSHAKE);

    bb_client_destroy(client);
}

static void https_get_test(void)
{
    printf("\tTesting GET / over HTTPS...\n");

    SSL_CTX *ctx = _test_client_ctx();
    bb_socket_t fd = _connect_tcp();
    SSL *ssl = _tls_connect(fd, ctx);

    const char *req = "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    _ssl_send_all(ssl, req, strlen(req));

    char buf[4096];
    size_t n = _ssl_read_all(ssl, buf, sizeof(buf));
    BB_ASSERT(n > 0);
    BB_ASSERT(strstr(buf, "200") != NULL);
    BB_ASSERT(strstr(buf, "Hello over TLS") != NULL);

    SSL_shutdown(ssl);
    SSL_free(ssl);
    bb_socket_close(fd);
    SSL_CTX_free(ctx);
}

static void https_post_body_test(void)
{
    printf("\tTesting POST body over HTTPS...\n");

    SSL_CTX *ctx = _test_client_ctx();
    bb_socket_t fd = _connect_tcp();
    SSL *ssl = _tls_connect(fd, ctx);

    const char *body = "hello from an HTTPS client";
    char req[512];
    snprintf(req, sizeof(req),
        "POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
        strlen(body), body);

    _ssl_send_all(ssl, req, strlen(req));

    char buf[4096];
    size_t n = _ssl_read_all(ssl, buf, sizeof(buf));
    BB_ASSERT(n > 0);
    BB_ASSERT(strstr(buf, "200") != NULL);
    BB_ASSERT(strstr(buf, body) != NULL);

    SSL_shutdown(ssl);
    SSL_free(ssl);
    bb_socket_close(fd);
    SSL_CTX_free(ctx);
}

static void https_large_response_test(void)
{
    printf("\tTesting large response over HTTPS...\n");

    SSL_CTX *ctx = _test_client_ctx();
    bb_socket_t fd = _connect_tcp();
    SSL *ssl = _tls_connect(fd, ctx);

    const char *req = "GET /large HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    _ssl_send_all(ssl, req, strlen(req));

    char *buf = malloc(512 * 1024);
    BB_ASSERT(buf != NULL);
    size_t n = _ssl_read_all(ssl, buf, 512 * 1024);
    BB_ASSERT(n > 256 * 1024); /* headers + 256 KiB body */
    BB_ASSERT(strstr(buf, "200") != NULL);
    BB_ASSERT(strstr(buf, "abcdefghijklmnopqrstuvwxyz") != NULL);

    free(buf);
    SSL_shutdown(ssl);
    SSL_free(ssl);
    bb_socket_close(fd);
    SSL_CTX_free(ctx);
}

/* Reads until `needle` has arrived (or the peer ends the session). */
/* Reads until the TLS stream ends and reports how: the peer must say goodbye with a
 * close_notify (SSL_ERROR_ZERO_RETURN), not just drop the TCP connection. */
static size_t _ssl_read_to_end(SSL *ssl, int *final_error)
{
    static char chunk[64 * 1024];
    size_t total = 0;

    for (;;)
    {
        int n = SSL_read(ssl, chunk, (int)sizeof(chunk));
        if (n <= 0)
        {
            *final_error = SSL_get_error(ssl, n);
            return total;
        }
        total += (size_t)n;
    }
}

static void https_close_notify_after_huge_response_test(void)
{
    printf("\tTesting a huge Connection: close response to a slow reader ends with a close_notify...\n");

    SSL_CTX *ctx = _test_client_ctx();
    bb_socket_t fd = _connect_tcp();

    /* Small enough that the server's backlog cannot hide in the receive window,
     * large enough that the transfer is not throttled to a crawl afterwards. */
    int small = 64 * 1024;
    BB_ASSERT(setsockopt(fd, SOL_SOCKET, SO_RCVBUF, (const char *)&small, sizeof(small)) == 0);

    SSL *ssl = _tls_connect(fd, ctx);

    const char *req = "GET /huge HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    _ssl_send_all(ssl, req, strlen(req));

    /* Not reading: the server's socket buffers fill and its write has to wait for
     * the client. (Whether the alert then fits depends on timing, so this is an
     * end-to-end regression check; the full-buffer case itself is covered
     * deterministically by test_tls_shutdown.c and test_async_shutdown.c.) */
    bb_usleep(500000);

    int final_error = SSL_ERROR_NONE;
    size_t total = _ssl_read_to_end(ssl, &final_error);

    BB_ASSERT(total > (size_t)HUGE_BODY_SIZE);               /* every byte arrived */
    BB_ASSERT(final_error == SSL_ERROR_ZERO_RETURN);          /* and the stream ended with a close_notify */

    SSL_free(ssl);
    bb_socket_close(fd);
    SSL_CTX_free(ctx);
}

static void wss_close_handshake_ends_with_close_notify_test(void)
{
    printf("\tTesting a WSS closing handshake ends with a TLS close_notify...\n");

    SSL_CTX *ctx = _test_client_ctx();
    bb_socket_t fd = _connect_tcp();
    SSL *ssl = _tls_connect(fd, ctx);

    const char *upgrade =
        "GET /ws HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "\r\n";
    _ssl_send_all(ssl, upgrade, strlen(upgrade));

    char head[1024];
    int hn = SSL_read(ssl, head, sizeof(head) - 1);
    BB_ASSERT(hn > 0);
    head[hn] = '\0';
    BB_ASSERT(strstr(head, "101") != NULL);

    /* Masked Close, status 1000. */
    const uint8_t mask[4] = {0x12, 0x34, 0x56, 0x78};
    uint8_t close_frame[8] = {0x88, 0x80 | 2, mask[0], mask[1], mask[2], mask[3],
                              (uint8_t)(0x03 ^ mask[0]), (uint8_t)(0xE8 ^ mask[1])};
    _ssl_send_all(ssl, (const char *)close_frame, sizeof(close_frame));

    /* The server echoes the Close... */
    uint8_t echo[8];
    size_t got = 0;
    while (got < 4)
    {
        int n = SSL_read(ssl, echo + got, (int)(sizeof(echo) - got));
        BB_ASSERT(n > 0);
        got += (size_t)n;
    }
    BB_ASSERT(echo[0] == 0x88 && echo[1] == 2 && echo[2] == 0x03 && echo[3] == 0xE8);

    /* ...and then closes the TLS session properly. */
    int final_error = SSL_ERROR_NONE;
    BB_ASSERT(_ssl_read_to_end(ssl, &final_error) == 0);
    BB_ASSERT(final_error == SSL_ERROR_ZERO_RETURN);

    SSL_free(ssl);
    bb_socket_close(fd);
    SSL_CTX_free(ctx);
}

static size_t _ssl_read_until(SSL *ssl, char *buf, size_t capacity, const char *needle)
{
    size_t total = 0;
    buf[0] = '\0';

    while (total + 1 < capacity && strstr(buf, needle) == NULL)
    {
        int n = SSL_read(ssl, buf + total, (int)(capacity - 1 - total));
        if (n <= 0)
        {
            break;
        }
        total += (size_t)n;
        buf[total] = '\0';
    }

    return total;
}

static void https_multiple_requests_one_connection_test(void)
{
    printf("\tTesting multiple requests on one TLS connection...\n");

    SSL_CTX *ctx = _test_client_ctx();
    bb_socket_t fd = _connect_tcp();
    SSL *ssl = _tls_connect(fd, ctx);

    /* The connection is persistent: the same established TLS session carries
     * three requests, and the one that asks to close ends it. */
    for (int i = 1; i <= 3; i++)
    {
        const char *req = (i < 3)
            ? "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n"
            : "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
        _ssl_send_all(ssl, req, strlen(req));

        char buf[4096];
        size_t n = _ssl_read_until(ssl, buf, sizeof(buf), "Hello over TLS");
        BB_ASSERT(n > 0);
        BB_ASSERT(strstr(buf, " 200 ") != NULL);
        BB_ASSERT(strstr(buf, "Hello over TLS") != NULL);

        if (i < 3)
        {
            BB_ASSERT(strstr(buf, "Connection: close") == NULL);
        }
        else
        {
            BB_ASSERT(strstr(buf, "Connection: close") != NULL);
        }
    }

    /* After the closing response the server ends the session. */
    char tail[16];
    BB_ASSERT(SSL_read(ssl, tail, sizeof(tail)) <= 0);

    SSL_shutdown(ssl);
    SSL_free(ssl);
    bb_socket_close(fd);
    SSL_CTX_free(ctx);
}

static void https_parser_error_test(void)
{
    printf("\tTesting malformed HTTP request over TLS...\n");

    SSL_CTX *ctx = _test_client_ctx();
    bb_socket_t fd = _connect_tcp();
    SSL *ssl = _tls_connect(fd, ctx);

    const char *req = "NOTAMETHOD / HTTP/9.9\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    _ssl_send_all(ssl, req, strlen(req));

    char buf[4096];
    size_t n = _ssl_read_all(ssl, buf, sizeof(buf));
    BB_ASSERT(n > 0);
    BB_ASSERT(strstr(buf, "400") != NULL);

    SSL_shutdown(ssl);
    SSL_free(ssl);
    bb_socket_close(fd);
    SSL_CTX_free(ctx);
}

/* ============================================================
 * WSS test
 *
 * Hand-rolled: minimal WebSocket upgrade handshake plus a single
 * masked text frame, all over the OpenSSL client session above.
 * ============================================================ */

static void wss_echo_test(void)
{
    printf("\tTesting WebSocket over TLS (WSS)...\n");

    SSL_CTX *ctx = _test_client_ctx();
    bb_socket_t fd = _connect_tcp();
    SSL *ssl = _tls_connect(fd, ctx);

    const char *upgrade =
        "GET /ws HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "\r\n";
    _ssl_send_all(ssl, upgrade, strlen(upgrade));

    char buf[1024];
    int n = SSL_read(ssl, buf, sizeof(buf) - 1);
    BB_ASSERT(n > 0);
    buf[n] = '\0';
    BB_ASSERT(strstr(buf, "101") != NULL);

    /* Client->server frames must be masked. Payload: "hi" (2 bytes). */
    const char payload[2] = { 'h', 'i' };
    uint8_t mask[4] = { 0x12, 0x34, 0x56, 0x78 };
    uint8_t frame[2 + 4 + 2];
    frame[0] = 0x81; /* FIN + text opcode */
    frame[1] = 0x80 | (uint8_t)sizeof(payload); /* MASK bit + length */
    memcpy(frame + 2, mask, 4);
    for (size_t i = 0; i < sizeof(payload); i++)
    {
        frame[6 + i] = (uint8_t)(payload[i] ^ mask[i % 4]);
    }

    _ssl_send_all(ssl, (const char *)frame, sizeof(frame));

    uint8_t resp[16];
    int rn = SSL_read(ssl, resp, sizeof(resp));
    BB_ASSERT(rn >= 4);
    BB_ASSERT((resp[0] & 0x0F) == 0x1); /* text opcode */
    BB_ASSERT((resp[1] & 0x80) == 0);   /* server frames are unmasked */
    uint8_t len = resp[1] & 0x7F;
    BB_ASSERT(len == sizeof(payload));
    BB_ASSERT(memcmp(resp + 2, payload, sizeof(payload)) == 0);

    SSL_shutdown(ssl);
    SSL_free(ssl);
    bb_socket_close(fd);
    SSL_CTX_free(ctx);
}

typedef struct
{
    bb_runtime_t *runtime;
    bb_websocket_t *ws;
    int connect_called;
    int message_received;
    bb_error_t connect_error;
    char message[64];
} wss_client_state_t;

static void _wss_client_connected(bb_websocket_t *ws, bb_error_t err, void *userdata)
{
    wss_client_state_t *state = userdata;
    state->connect_called = 1;
    state->connect_error = err;
    if (!BB_FAILED(err))
    {
        bb_error_t send_err = bb_websocket_send_text(ws, "hello from Blue-Bird");
        if (BB_FAILED(send_err))
            state->connect_error = send_err;
    }
}

static wss_client_state_t *g_wss_client_state = NULL;

static bb_error_t _wss_client_message(bb_websocket_t *ws, const bb_ws_message_t *message)
{
    (void)ws;
    wss_client_state_t *state = g_wss_client_state;
    if (state && bb_ws_message_get_type(message) == BB_WS_MESSAGE_TEXT)
    {
        const char *text = bb_ws_message_get_data(message);
        snprintf(state->message, sizeof(state->message), "%s", text ? text : "");
        state->message_received = 1;
    }
    return BB_SUCCESS();
}

static void wss_bb_websocket_client_test(void)
{
    printf("\tTesting Blue-Bird WSS client with verified TLS...\n");

    wss_client_state_t state;
    memset(&state, 0, sizeof(state));
    state.runtime = bb_runtime_create();
    BB_ASSERT(state.runtime != NULL);
    bb_runtime_set_running(state.runtime);

    state.ws = bb_websocket_create_on_runtime(state.runtime);
    BB_ASSERT(state.ws != NULL);
    g_wss_client_state = &state;
    bb_websocket_set_message_callback(state.ws, _wss_client_message, NULL);

    bb_tls_client_config_t tls_config = { .ca_file = g_cert_path };
    bb_error_t err = bb_websocket_set_tls_config(state.ws, &tls_config);
    BB_ASSERT(!BB_FAILED(err));

    bb_websocket_connect(state.ws, "wss://127.0.0.1:8443/ws?source=test#ignored",
                         _wss_client_connected, &state);

    time_t deadline = time(NULL) + 8;
    while (!state.message_received && time(NULL) <= deadline)
        bb_runtime_tick(state.runtime);

    BB_ASSERT(state.connect_called);
    BB_ASSERT(!BB_FAILED(state.connect_error));
    BB_ASSERT(state.message_received);
    BB_ASSERT(strcmp(state.message, "hello from Blue-Bird") == 0);

    bb_websocket_destroy(state.ws);
    bb_runtime_destroy(state.runtime);
    g_wss_client_state = NULL;
}

static void _generate_cert_fixture(void)
{
    remove(g_tmp_dir); /* in case a stray file exists from a previous run */
    bb_mkdir(g_tmp_dir);

    snprintf(g_cert_path, sizeof(g_cert_path), "%s/cert.pem", g_tmp_dir);
    snprintf(g_key_path, sizeof(g_key_path), "%s/key.pem", g_tmp_dir);

    char cmd[2048];
    snprintf(cmd, sizeof(cmd),
        "openssl req -x509 -newkey rsa:2048 -keyout %s -out %s "
        "-days 1 -nodes -subj \"/CN=localhost\" "
        "-addext \"subjectAltName=DNS:localhost,IP:127.0.0.1\" " _BB_NULL_REDIRECT,
        g_key_path, g_cert_path);

    BB_ASSERT(system(cmd) == 0);
}

static void _cleanup_cert_fixture(void)
{
    /* Best effort: remove the files we know we created, then the
     * now-empty directory. Avoids shelling out to rm/rmdir, which
     * differ in syntax between POSIX and Windows shells. */
    remove(g_cert_path);
    remove(g_key_path);
#if defined(_WIN32)
    _rmdir(g_tmp_dir);
#else
    rmdir(g_tmp_dir);
#endif
}

int main(void)
{
    OPENSSL_init_ssl(OPENSSL_INIT_LOAD_SSL_STRINGS | OPENSSL_INIT_LOAD_CRYPTO_STRINGS, NULL);

    _generate_cert_fixture();

    pthread_t thread_id;
    BB_ASSERT(pthread_create(&thread_id, NULL, server_thread, NULL) == 0);

    while (!server_runtime || !bb_runtime_is_running(server_runtime))
    {
        bb_usleep(10000);
    }

    https_bb_client_sync_test();
    https_bb_client_async_test();
    https_bb_client_rejects_hostname_mismatch_test();
    https_get_test();
    https_post_body_test();
    https_large_response_test();
    https_close_notify_after_huge_response_test();
    https_multiple_requests_one_connection_test();
    https_parser_error_test();
    wss_echo_test();
    wss_close_handshake_ends_with_close_notify_test();
    wss_bb_websocket_client_test();

    printf("HTTPS/WSS integration tests passed.\n");

    bb_runtime_stop(server_runtime);
    pthread_join(thread_id, NULL);

    _cleanup_cert_fixture();

    return 0;
}

#else /* !defined(BB_WITH_TLS) */

/* No OpenSSL in this build: there's no TLS server to talk to. Just
 * confirm the TLS server API fails loudly and predictably instead of
 * silently falling back to plaintext. */
static void _wss_unsupported_callback(bb_websocket_t *ws, bb_error_t err, void *userdata)
{
    (void)ws;
    *(bb_error_t *)userdata = err;
}

int main(void)
{
    printf("Testing HTTPS/WSS APIs on a build without BB_WITH_TLS...\n");

    bb_tls_config_t config = {
        .certificate_file = "cert.pem",
        .private_key_file = "key.pem",
    };

    bb_error_t err;
    bb_server_t *server = bb_server_create_tls(9443, &config, &err);

    BB_ASSERT(server == NULL);
    BB_ASSERT(err.code == BB_ERR_TLS_UNSUPPORTED);

    /* HTTPS must fail as unsupported before attempting a TCP connection;
     * it must never silently fall back to plaintext. */
    bb_client_t *client = bb_client_create();
    BB_ASSERT(client != NULL);
    err = bb_client_get(client, "https://127.0.0.1:1/");
    BB_ASSERT(BB_FAILED(err));
    BB_ASSERT(err.code == BB_ERR_TLS_UNSUPPORTED);
    bb_client_destroy(client);

    bb_runtime_t *runtime = bb_runtime_create();
    BB_ASSERT(runtime != NULL);
    bb_websocket_t *ws = bb_websocket_create_on_runtime(runtime);
    BB_ASSERT(ws != NULL);
    bb_error_t ws_err = BB_SUCCESS();
    bb_websocket_connect(ws, "wss://localhost:1/", _wss_unsupported_callback, &ws_err);
    BB_ASSERT(ws_err.code == BB_ERR_TLS_UNSUPPORTED);
    bb_websocket_destroy(ws);
    bb_runtime_destroy(runtime);

    printf("HTTPS/WSS integration tests skipped (built without BB_WITH_TLS).\n");
    return 0;
}

#endif
