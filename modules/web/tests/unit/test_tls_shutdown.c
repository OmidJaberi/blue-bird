/*
 * TLS transport shutdown (the close_notify exchange) against real OpenSSL, over
 * a socketpair: clean exchange, ordering after application data, a full send
 * buffer (WANT_WRITE), data arriving while waiting for the peer's close_notify,
 * a peer that vanishes, and a peer that hangs up without any close_notify.
 *
 * Without TLS support compiled in there is nothing to test.
 */
#include <blue-bird/error/assert.h>
#include <blue-bird/utils/platform.h>

#include <stdio.h>

#if !defined(BB_WITH_TLS)

int main(void)
{
    printf("TLS shutdown tests skipped (built without BB_WITH_TLS).\n");
    return 0;
}

#else

#include "transport/transport.h"
#include "blue-bird/web/tls.h"

#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <signal.h>
#include <unistd.h>
#endif

#if defined(_WIN32)
#define _BB_NULL_REDIRECT ">NUL 2>&1"
#else
#define _BB_NULL_REDIRECT ">/dev/null 2>&1"
#endif

static char g_tmp_dir[] = "bb_tls_shutdown_test_fixtures";
static char g_cert[512];
static char g_key[512];

static void generate_fixtures(void)
{
    remove(g_tmp_dir);
    bb_mkdir(g_tmp_dir);

    snprintf(g_cert, sizeof(g_cert), "%s/cert.pem", g_tmp_dir);
    snprintf(g_key, sizeof(g_key), "%s/key.pem", g_tmp_dir);

    char cmd[2048];
    snprintf(cmd, sizeof(cmd),
        "openssl req -x509 -newkey rsa:2048 -keyout %s -out %s "
        "-days 1 -nodes -subj \"/CN=localhost\" "
        "-addext \"subjectAltName=DNS:localhost,IP:127.0.0.1\" " _BB_NULL_REDIRECT,
        g_key, g_cert);
    BB_ASSERT(system(cmd) == 0);
}

static void cleanup_fixtures(void)
{
    remove(g_cert);
    remove(g_key);
#if defined(_WIN32)
    _rmdir(g_tmp_dir);
#else
    rmdir(g_tmp_dir);
#endif
}

typedef struct
{
    bb_tls_context_t *server_ctx;
    bb_tls_context_t *client_ctx;
    bb_socket_t cfd;
    bb_socket_t sfd;
    bb_transport_t *client;
    bb_transport_t *server;
} pair_t;

static bool is_wait(bb_transport_status_t st)
{
    return st == BB_TRANSPORT_WANT_READ || st == BB_TRANSPORT_WANT_WRITE;
}

static void pair_open(pair_t *p, bool handshake)
{
    bb_error_t err;
    bb_tls_config_t sc = { g_cert, g_key };
    bb_tls_client_config_t cc = { .ca_file = g_cert };

    memset(p, 0, sizeof(*p));
    p->server_ctx = bb_tls_context_create_server(&sc, &err);
    p->client_ctx = bb_tls_context_create_client(&cc, &err);
    BB_ASSERT(p->server_ctx && p->client_ctx);

    bb_socket_t sv[2];
    BB_ASSERT(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    BB_ASSERT(bb_socket_set_nonblocking(sv[0]) == 0);
    BB_ASSERT(bb_socket_set_nonblocking(sv[1]) == 0);
    p->cfd = sv[0];
    p->sfd = sv[1];

    p->client = bb_transport_create_tls_client(p->cfd, p->client_ctx, "localhost");
    p->server = bb_transport_create_tls_server(p->sfd, p->server_ctx);
    BB_ASSERT(p->client && p->server);

    if (!handshake)
        return;

    bool cdone = false, sdone = false;
    for (int i = 0; i < 5000 && !(cdone && sdone); i++)
    {
        if (!cdone)
        {
            bb_transport_status_t st = bb_transport_handshake(p->client);
            BB_ASSERT(st == BB_TRANSPORT_OK || is_wait(st));
            cdone = (st == BB_TRANSPORT_OK);
        }
        if (!sdone)
        {
            bb_transport_status_t st = bb_transport_handshake(p->server);
            BB_ASSERT(st == BB_TRANSPORT_OK || is_wait(st));
            sdone = (st == BB_TRANSPORT_OK);
        }
    }
    BB_ASSERT(cdone && sdone);
}

static void pair_close(pair_t *p)
{
    bb_transport_destroy(p->client);
    bb_transport_destroy(p->server);
    bb_socket_close(p->cfd);
    bb_socket_close(p->sfd);
    bb_tls_context_destroy(p->client_ctx);
    bb_tls_context_destroy(p->server_ctx);
}

/* Reads everything currently available; returns the byte count. `*end` is the
 * status that stopped the loop (WANT_READ: drained; CLOSED: close_notify; ...). */
static size_t drain(bb_transport_t *t, bb_transport_status_t *end)
{
    char buf[4096];
    size_t total = 0;

    for (;;)
    {
        size_t n = 0;
        bb_transport_status_t st = bb_transport_read(t, buf, sizeof(buf), &n);

        if (st != BB_TRANSPORT_OK)
        {
            *end = st;
            return total;
        }
        total += n;
    }
}

static void test_clean_exchange(void)
{
    printf("\tTesting a clean close_notify exchange...\n");

    pair_t p;
    pair_open(&p, true);

    /* The initiator's alert goes out; it then waits for the peer's. */
    BB_ASSERT(bb_transport_shutdown(p.client) == BB_TRANSPORT_WANT_READ);

    /* The peer sees an orderly TLS-level close (not an error)... */
    bb_transport_status_t end;
    BB_ASSERT(drain(p.server, &end) == 0);
    BB_ASSERT(end == BB_TRANSPORT_CLOSED);

    /* ...answers with its own alert... */
    BB_ASSERT(bb_transport_shutdown(p.server) == BB_TRANSPORT_OK);

    /* ...which completes the initiator's wait. */
    BB_ASSERT(bb_transport_shutdown(p.client) == BB_TRANSPORT_OK);

    pair_close(&p);
}

static void test_alert_follows_application_data(void)
{
    printf("\tTesting close_notify arrives after all earlier application data...\n");

    pair_t p;
    pair_open(&p, true);

    size_t written = 0;
    BB_ASSERT(bb_transport_write(p.client, "hello, ", 7, &written) == BB_TRANSPORT_OK && written == 7);
    BB_ASSERT(bb_transport_write(p.client, "world", 5, &written) == BB_TRANSPORT_OK && written == 5);
    BB_ASSERT(bb_transport_shutdown(p.client) == BB_TRANSPORT_WANT_READ);

    char buf[64];
    size_t got = 0, n = 0;
    bb_transport_status_t st;
    while ((st = bb_transport_read(p.server, buf + got, sizeof(buf) - got, &n)) == BB_TRANSPORT_OK)
        got += n;

    BB_ASSERT(got == 12 && memcmp(buf, "hello, world", 12) == 0);
    BB_ASSERT(st == BB_TRANSPORT_CLOSED);

    pair_close(&p);
}

/* Fills the client's send path until it blocks, then lets the server drain just
 * enough for the blocked record to complete: no application write is left
 * half-done (OpenSSL forbids SSL_shutdown then), yet the kernel buffer is full. */
static size_t fill_send_buffer(pair_t *p)
{
    char data[4096];
    memset(data, 'a', sizeof(data));

    size_t total = 0;
    size_t w = 0;
    bb_transport_status_t st;

    while ((st = bb_transport_write(p->client, data, 1000, &w)) == BB_TRANSPORT_OK)
        total += w;
    BB_ASSERT(st == BB_TRANSPORT_WANT_WRITE);

    /* Retry the same write while the server drains in small sips. */
    char sip[64];
    size_t n = 0;
    for (int i = 0; i < 100000 && st == BB_TRANSPORT_WANT_WRITE; i++)
    {
        bb_transport_status_t rs = bb_transport_read(p->server, sip, sizeof(sip), &n);
        BB_ASSERT(rs == BB_TRANSPORT_OK || rs == BB_TRANSPORT_WANT_READ);
        if (rs == BB_TRANSPORT_OK)
            total += 0;   /* counted below via the totals check */
        st = bb_transport_write(p->client, data, 1000, &w);
    }
    BB_ASSERT(st == BB_TRANSPORT_OK);
    return 0;
}

static void test_shutdown_through_a_full_send_buffer(void)
{
    printf("\tTesting shutdown is retried when the send buffer is full (WANT_WRITE)...\n");

    pair_t p;
    pair_open(&p, false);

    int small = 2048;
    BB_ASSERT(setsockopt(p.cfd, SOL_SOCKET, SO_SNDBUF, (const char *)&small, sizeof(small)) == 0);

    /* handshake */
    {
        bool cdone = false, sdone = false;
        for (int i = 0; i < 5000 && !(cdone && sdone); i++)
        {
            if (!cdone)
                cdone = (bb_transport_handshake(p.client) == BB_TRANSPORT_OK);
            if (!sdone)
                sdone = (bb_transport_handshake(p.server) == BB_TRANSPORT_OK);
        }
        BB_ASSERT(cdone && sdone);
    }

    (void) fill_send_buffer(&p);

    /* The alert cannot be written: it must be reported as a wait for writability. */
    bb_transport_status_t st = bb_transport_shutdown(p.client);
    BB_ASSERT(st == BB_TRANSPORT_WANT_WRITE);

    /* Keep stepping while the peer drains; it makes progress and never errors. */
    bb_transport_status_t end = BB_TRANSPORT_OK;
    for (int i = 0; i < 100000 && st == BB_TRANSPORT_WANT_WRITE; i++)
    {
        (void) drain(p.server, &end);
        BB_ASSERT(end == BB_TRANSPORT_WANT_READ);   /* only data so far: no close_notify yet */
        st = bb_transport_shutdown(p.client);
        BB_ASSERT(st == BB_TRANSPORT_WANT_WRITE || st == BB_TRANSPORT_WANT_READ);
    }
    BB_ASSERT(st == BB_TRANSPORT_WANT_READ);   /* our alert is out now */

    /* The peer reads the rest of the data and then the alert. */
    (void) drain(p.server, &end);
    BB_ASSERT(end == BB_TRANSPORT_CLOSED);
    BB_ASSERT(bb_transport_shutdown(p.server) == BB_TRANSPORT_OK);
    BB_ASSERT(bb_transport_shutdown(p.client) == BB_TRANSPORT_OK);

    pair_close(&p);
}

static void test_data_while_waiting_is_discarded(void)
{
    printf("\tTesting data arriving while waiting for the peer's close_notify is discarded...\n");

    pair_t p;
    pair_open(&p, true);

    BB_ASSERT(bb_transport_shutdown(p.client) == BB_TRANSPORT_WANT_READ);

    /* The peer has not noticed yet and sends more data, then its own alert. */
    size_t w = 0;
    BB_ASSERT(bb_transport_write(p.server, "late data", 9, &w) == BB_TRANSPORT_OK);
    BB_ASSERT(bb_transport_shutdown(p.server) == BB_TRANSPORT_WANT_READ);

    /* The initiator skips the data and completes on the alert. OpenSSL consumes one
     * record per call, so "still waiting" is a normal answer while the discarded
     * data is being read; the socket already holds everything, so a few steps do it. */
    bb_transport_status_t st = BB_TRANSPORT_WANT_READ;
    for (int i = 0; i < 10 && st == BB_TRANSPORT_WANT_READ; i++)
        st = bb_transport_shutdown(p.client);
    BB_ASSERT(st == BB_TRANSPORT_OK);

    pair_close(&p);
}

static void test_peer_closes_without_close_notify(void)
{
    printf("\tTesting a peer that just closes the TCP connection is a close, not a TLS error...\n");

    pair_t p;
    pair_open(&p, true);

    bb_socket_close(p.sfd);
    p.sfd = BB_INVALID_SOCKET;

    char buf[16];
    size_t n = 0;
    BB_ASSERT(bb_transport_read(p.client, buf, sizeof(buf), &n) == BB_TRANSPORT_CLOSED);

    /* Nothing to say to a peer that is gone; SSL_shutdown() is not even attempted
     * after a fatal condition. */
    BB_ASSERT(bb_transport_shutdown(p.client) == BB_TRANSPORT_OK);

    bb_transport_destroy(p.client);
    bb_transport_destroy(p.server);
    bb_socket_close(p.cfd);
    bb_tls_context_destroy(p.client_ctx);
    bb_tls_context_destroy(p.server_ctx);
}

static void test_peer_vanishes_during_shutdown(void)
{
    printf("\tTesting a peer that disappears mid-shutdown ends it instead of hanging it...\n");

    pair_t p;
    pair_open(&p, true);

    bb_socket_close(p.sfd);
    p.sfd = BB_INVALID_SOCKET;

    bb_transport_status_t st = bb_transport_shutdown(p.client);
    BB_ASSERT(st == BB_TRANSPORT_CLOSED || st == BB_TRANSPORT_OK || st == BB_TRANSPORT_WANT_READ);

    /* Whatever the first answer was, it must converge without waiting forever. */
    for (int i = 0; i < 10 && st != BB_TRANSPORT_CLOSED && st != BB_TRANSPORT_OK; i++)
        st = bb_transport_shutdown(p.client);
    BB_ASSERT(st == BB_TRANSPORT_CLOSED || st == BB_TRANSPORT_OK);

    bb_transport_destroy(p.client);
    bb_transport_destroy(p.server);
    bb_socket_close(p.cfd);
    bb_tls_context_destroy(p.client_ctx);
    bb_tls_context_destroy(p.server_ctx);
}

static void test_shutdown_before_the_handshake(void)
{
    printf("\tTesting there is nothing to shut down before the handshake...\n");

    pair_t p;
    pair_open(&p, false);

    BB_ASSERT(bb_transport_shutdown(p.client) == BB_TRANSPORT_OK);
    BB_ASSERT(bb_transport_shutdown(p.server) == BB_TRANSPORT_OK);

    pair_close(&p);
}

int main(void)
{
    printf("Starting TLS shutdown tests...\n");

#if !defined(_WIN32)
    signal(SIGPIPE, SIG_IGN);   /* writing an alert to a vanished peer must not kill the test */
#endif

    generate_fixtures();

    test_clean_exchange();
    test_alert_follows_application_data();
    test_shutdown_through_a_full_send_buffer();
    test_data_while_waiting_is_discarded();
    test_peer_closes_without_close_notify();
    test_peer_vanishes_during_shutdown();
    test_shutdown_before_the_handshake();

    cleanup_fixtures();
    printf("All TLS shutdown tests passed.\n");
    return 0;
}

#endif /* BB_WITH_TLS */
