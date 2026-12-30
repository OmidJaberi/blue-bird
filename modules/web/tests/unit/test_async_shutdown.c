/*
 * bb_async_connection_shutdown() / bb_async_connection_release().
 *
 * The transport is a scripted fake, so every readiness transition the TLS
 * close_notify exchange can go through (partial write, waiting for the peer,
 * peer gone, never finishing) is reproduced deterministically and without
 * OpenSSL. The real TLS behaviour is covered by test_tls_shutdown.c and the
 * HTTPS/WSS pipeline tests.
 */
#include "connection/async_connection.h"
#include "connection/connection.h"
#include "transport/transport.h"
#include "blue-bird/runtime/runtime.h"

#include <blue-bird/error/assert.h>
#include <blue-bird/utils/platform.h>
#include <blue-bird/utils/time.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <unistd.h>
#endif

#define W BB_TRANSPORT_WANT_WRITE
#define R BB_TRANSPORT_WANT_READ
#define OK BB_TRANSPORT_OK
#define GONE BB_TRANSPORT_CLOSED

typedef struct
{
    const bb_transport_status_t *script;   /* the last entry repeats */
    int len;
    int calls;
    int *total_calls;   /* survives the fake, which dies with the connection */
    int *destroyed;
} fake_t;

static bb_transport_status_t fake_shutdown(bb_transport_t *transport)
{
    fake_t *f = transport->impl;
    int i = f->calls++;

    if (f->total_calls)
        (*f->total_calls)++;

    if (i >= f->len)
        i = f->len - 1;
    return f->script[i];
}

static void fake_destroy(bb_transport_t *transport)
{
    fake_t *f = transport->impl;

    if (f->destroyed)
        (*f->destroyed)++;
    free(f);
    free(transport);
}

static const bb_transport_ops_t fake_ops = {
    .handshake = NULL,
    .read = NULL,
    .write = NULL,
    .shutdown = fake_shutdown,
    .destroy = fake_destroy,
};

typedef struct
{
    bb_runtime_t *runtime;
    bb_async_connection_t *async;
    bb_socket_t peer;
    fake_t *fake;           /* NULL when the connection uses plain TCP */
    int disconnects;
    int transport_destroyed;
    int shutdown_calls;
} fx_t;

static void on_disconnect(void *userdata)
{
    ((fx_t *)userdata)->disconnects++;
}

/* `script == NULL` keeps the plain TCP transport (no shutdown handshake). */
static void fx_open(fx_t *fx, const bb_transport_status_t *script, int len)
{
    bb_socket_t pair[2];

    BB_ASSERT(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    BB_ASSERT(bb_socket_set_nonblocking(pair[0]) == 0);
    BB_ASSERT(bb_socket_set_nonblocking(pair[1]) == 0);

    memset(fx, 0, sizeof(*fx));
    fx->peer = pair[1];
    fx->runtime = bb_runtime_create();
    BB_ASSERT(fx->runtime != NULL);
    bb_runtime_set_running(fx->runtime);

    fx->async = bb_async_connection_create(fx->runtime);
    BB_ASSERT(fx->async != NULL);
    fx->async->connection = bb_connection_create(pair[0]);
    BB_ASSERT(fx->async->connection != NULL);

    if (script)
    {
        bb_transport_t *transport = calloc(1, sizeof(*transport));
        fake_t *fake = calloc(1, sizeof(*fake));
        BB_ASSERT(transport != NULL && fake != NULL);

        fake->script = script;
        fake->len = len;
        fake->destroyed = &fx->transport_destroyed;
        fake->total_calls = &fx->shutdown_calls;
        transport->ops = &fake_ops;
        transport->fd = pair[0];
        transport->impl = fake;

        bb_transport_destroy(fx->async->connection->transport);
        fx->async->connection->transport = transport;
        fx->fake = fake;
    }

    bb_async_connection_set_disconnect_callback(fx->async, on_disconnect, fx);
}

static void fx_tick_until(fx_t *fx, const int *counter, int want, int ms)
{
    int64_t deadline = bb_time_monotonic_ms() + ms;

    while (*counter < want && bb_time_monotonic_ms() < deadline)
        bb_runtime_tick(fx->runtime);
}

static void fx_tick_for(fx_t *fx, int ms)
{
    int64_t until = bb_time_monotonic_ms() + ms;

    while (bb_time_monotonic_ms() < until)
        bb_runtime_tick(fx->runtime);
}

/* True once the far end sees EOF. */
static bool fx_peer_sees_eof(fx_t *fx)
{
    char c;
    int n = (int)recv(fx->peer, &c, 1, 0);

    return n == 0;
}

static void fx_close_peer(fx_t *fx)
{
    bb_socket_close(fx->peer);
}

static void test_waits_through_partial_write_then_peer(void)
{
    printf("\tTesting shutdown rides out WANT_WRITE and WANT_READ before closing...\n");

    static const bb_transport_status_t script[] = {W, W, R, OK};
    fx_t fx;
    fx_open(&fx, script, 4);

    bb_async_connection_shutdown(fx.async, 5000);

    /* Waiting for the socket: still open, callback not run. */
    BB_ASSERT(fx.disconnects == 0);
    BB_ASSERT(fx.async->connection != NULL);

    /* The socket is writable, so the WANT_WRITE wait ends at once; the
     * script then asks for readable data from the peer. */
    int64_t until = bb_time_monotonic_ms() + 1000;
    while (fx.fake->calls < 3 && bb_time_monotonic_ms() < until)
        bb_runtime_tick(fx.runtime);
    BB_ASSERT(fx.fake->calls == 3);
    BB_ASSERT(fx.disconnects == 0);

    /* Nothing readable yet: it keeps waiting, it does not spin or give up. */
    fx_tick_for(&fx, 100);
    BB_ASSERT(fx.fake->calls == 3);
    BB_ASSERT(fx.disconnects == 0);

    /* The peer's reply arrives; the last step completes and the connection closes. */
    BB_ASSERT(send(fx.peer, "x", 1, 0) == 1);
    fx_tick_until(&fx, &fx.disconnects, 1, 2000);
    BB_ASSERT(fx.disconnects == 1);
    BB_ASSERT(fx.async->connection == NULL);
    BB_ASSERT(fx.transport_destroyed == 1);

    /* Nothing is left behind to fire later. */
    fx_tick_for(&fx, 50);
    BB_ASSERT(fx.disconnects == 1);

    fx_close_peer(&fx);
    bb_async_connection_destroy(fx.async);
    bb_runtime_destroy(fx.runtime);
}

static void test_deadline_closes_a_silent_peer(void)
{
    printf("\tTesting the deadline closes the connection when the peer never answers...\n");

    static const bb_transport_status_t script[] = {R};
    fx_t fx;
    fx_open(&fx, script, 1);

    int64_t start = bb_time_monotonic_ms();
    bb_async_connection_shutdown(fx.async, 80);
    BB_ASSERT(fx.disconnects == 0);

    fx_tick_until(&fx, &fx.disconnects, 1, 3000);
    int64_t waited = bb_time_monotonic_ms() - start;

    BB_ASSERT(fx.disconnects == 1);
    BB_ASSERT(waited >= 60);      /* it did wait for the peer... */
    BB_ASSERT(waited < 1500);     /* ...but only until the deadline */
    BB_ASSERT(fx.async->connection == NULL);

    fx_close_peer(&fx);
    bb_async_connection_destroy(fx.async);
    bb_runtime_destroy(fx.runtime);
}

static void test_immediate_completion_needs_no_event_loop(void)
{
    printf("\tTesting a shutdown that completes on the first step closes synchronously...\n");

    static const bb_transport_status_t script[] = {OK};
    fx_t fx;
    fx_open(&fx, script, 1);

    bb_async_connection_shutdown(fx.async, 5000);
    BB_ASSERT(fx.disconnects == 1);
    BB_ASSERT(fx.async->connection == NULL);

    fx_close_peer(&fx);
    bb_async_connection_destroy(fx.async);
    bb_runtime_destroy(fx.runtime);
}

static void test_peer_already_gone_closes_at_once(void)
{
    printf("\tTesting a peer that is already gone does not make shutdown wait...\n");

    static const bb_transport_status_t script[] = {GONE};
    fx_t fx;
    fx_open(&fx, script, 1);

    bb_async_connection_shutdown(fx.async, 5000);
    BB_ASSERT(fx.disconnects == 1);

    fx_close_peer(&fx);
    bb_async_connection_destroy(fx.async);
    bb_runtime_destroy(fx.runtime);
}

static void test_owner_close_aborts_the_shutdown(void)
{
    printf("\tTesting bb_async_connection_close() aborts a shutdown in progress...\n");

    static const bb_transport_status_t script[] = {R};
    fx_t fx;
    fx_open(&fx, script, 1);

    bb_async_connection_shutdown(fx.async, 80);
    BB_ASSERT(fx.disconnects == 0);

    bb_async_connection_close(fx.async);
    BB_ASSERT(fx.disconnects == 1);
    BB_ASSERT(fx.async->connection == NULL);

    /* The deadline would have fired by now; a leftover timer would touch the
     * aborted shutdown (ASan). */
    fx_tick_for(&fx, 200);
    BB_ASSERT(fx.disconnects == 1);

    fx_close_peer(&fx);
    bb_async_connection_destroy(fx.async);
    bb_runtime_destroy(fx.runtime);
}

static void test_owner_destroy_during_the_shutdown(void)
{
    printf("\tTesting destroying the connection mid-shutdown leaves nothing behind...\n");

    static const bb_transport_status_t script[] = {W, W, R};
    fx_t fx;
    fx_open(&fx, script, 3);

    bb_async_connection_shutdown(fx.async, 80);
    BB_ASSERT(fx.disconnects == 0);

    bb_async_connection_destroy(fx.async);
    BB_ASSERT(fx.disconnects == 1);
    BB_ASSERT(fx.transport_destroyed == 1);

    fx_tick_for(&fx, 200);

    fx_close_peer(&fx);
    bb_runtime_destroy(fx.runtime);
}

static void test_release_finishes_in_the_background(void)
{
    printf("\tTesting a released connection finishes its shutdown and frees itself...\n");

    static const bb_transport_status_t script[] = {W, W, OK};
    fx_t fx;
    fx_open(&fx, script, 3);

    bb_async_connection_release(fx.async, 5000);

    /* Ownership is gone: the disconnect callback was dropped. */
    BB_ASSERT(fx.disconnects == 0);

    int64_t until = bb_time_monotonic_ms() + 2000;
    while (fx.transport_destroyed == 0 && bb_time_monotonic_ms() < until)
        bb_runtime_tick(fx.runtime);

    BB_ASSERT(fx.transport_destroyed == 1);   /* the connection was destroyed... */
    BB_ASSERT(fx.disconnects == 0);           /* ...without telling its old owner */
    BB_ASSERT(fx_peer_sees_eof(&fx));

    fx_tick_for(&fx, 50);

    fx_close_peer(&fx);
    bb_runtime_destroy(fx.runtime);   /* LeakSanitizer: the connection freed itself */
}

static void test_release_after_shutdown_takes_over(void)
{
    printf("\tTesting release during a shutdown takes over its ownership...\n");

    static const bb_transport_status_t script[] = {R, R, OK};
    fx_t fx;
    fx_open(&fx, script, 3);

    bb_async_connection_shutdown(fx.async, 5000);
    bb_async_connection_release(fx.async, 5000);

    BB_ASSERT(send(fx.peer, "x", 1, 0) == 1);

    int64_t until = bb_time_monotonic_ms() + 2000;
    while (fx.transport_destroyed == 0 && bb_time_monotonic_ms() < until)
        bb_runtime_tick(fx.runtime);

    BB_ASSERT(fx.transport_destroyed == 1);
    BB_ASSERT(fx.disconnects == 0);

    fx_close_peer(&fx);
    bb_runtime_destroy(fx.runtime);
}

static void test_runtime_shutdown_frees_a_released_connection(void)
{
    printf("\tTesting runtime teardown frees a released connection that is still waiting...\n");

    static const bb_transport_status_t script[] = {R};
    fx_t fx;
    fx_open(&fx, script, 1);

    bb_async_connection_release(fx.async, 60000);
    BB_ASSERT(fx.transport_destroyed == 0);

    /* Nobody else will ever free it: the runtime's teardown has to. */
    bb_runtime_destroy(fx.runtime);

    BB_ASSERT(fx.transport_destroyed == 1);
    BB_ASSERT(fx_peer_sees_eof(&fx));

    fx_close_peer(&fx);
}

static void test_runtime_shutdown_with_an_owned_shutdown(void)
{
    printf("\tTesting runtime teardown mid-shutdown leaves an owned connection destroyable...\n");

    static const bb_transport_status_t script[] = {R};
    fx_t fx;
    fx_open(&fx, script, 1);

    bb_async_connection_shutdown(fx.async, 60000);
    bb_runtime_destroy(fx.runtime);

    /* The owner still holds the connection and may destroy it afterwards. */
    BB_ASSERT(fx.transport_destroyed == 0);
    bb_async_connection_destroy(fx.async);
    BB_ASSERT(fx.transport_destroyed == 1);

    fx_close_peer(&fx);
}

static void test_plain_tcp_closes_immediately(void)
{
    printf("\tTesting plain TCP has no shutdown to wait for...\n");

    fx_t fx;
    fx_open(&fx, NULL, 0);

    bb_async_connection_shutdown(fx.async, 5000);
    BB_ASSERT(fx.disconnects == 1);
    BB_ASSERT(fx.async->connection == NULL);
    BB_ASSERT(fx_peer_sees_eof(&fx));
    fx_close_peer(&fx);
    bb_async_connection_destroy(fx.async);
    bb_runtime_destroy(fx.runtime);

    /* release: the connection is destroyed on the spot, callback dropped. */
    fx_open(&fx, NULL, 0);
    bb_async_connection_release(fx.async, 5000);
    BB_ASSERT(fx.disconnects == 0);
    BB_ASSERT(fx_peer_sees_eof(&fx));
    fx_close_peer(&fx);
    bb_runtime_destroy(fx.runtime);
}

#if !defined(_WIN32)

static int g_reuse_fired;

static void reuse_probe(bb_task_t *task, void *userdata)
{
    (void)task;
    (void)userdata;
    g_reuse_fired++;
}

/*
 * Every watcher the shutdown arms must be deregistered before the fd is
 * closed. With another descriptor keeping the open file alive (a dup(), a
 * forked child) a leftover epoll registration survives the close and reports
 * the old connection's readiness under the old fd number -- which the next
 * connection reuses.
 */
static void test_deadline_deregisters_the_waiting_watcher(void)
{
    printf("\tTesting the shutdown leaves no stale readiness behind when the deadline closes it...\n");

    static const bb_transport_status_t script[] = {W, W, R};   /* ends up waiting to read */
    fx_t fx;
    fx_open(&fx, script, 3);

    int keep = dup((int)fx.async->connection->fd);   /* keeps the open file (and any epoll entry) alive */
    BB_ASSERT(keep >= 0);
    int old_number = (int)fx.async->connection->fd;

    bb_async_connection_shutdown(fx.async, 80);

    /* Let it get from the write wait into the read wait, then run into the deadline. */
    fx_tick_until(&fx, &fx.disconnects, 1, 3000);
    BB_ASSERT(fx.disconnects == 1);
    BB_ASSERT(fx.shutdown_calls >= 3);

    /* An unrelated socket takes over the freed descriptor number and is watched. */
    bb_socket_t other[2];
    BB_ASSERT(socketpair(AF_UNIX, SOCK_STREAM, 0, other) == 0);
    if ((int)other[0] != old_number)
    {
        BB_ASSERT(dup2((int)other[0], old_number) == old_number);
        bb_socket_close(other[0]);
    }
    g_reuse_fired = 0;
    BB_ASSERT(bb_runtime_watch_fd_ex(fx.runtime, old_number, BB_EVENT_READ, BB_WATCH_PERSISTENT,
                                     &(bb_task_config_t){ .run = reuse_probe }) != NULL);

    /* Data from the old peer would wake a stale registration. */
    BB_ASSERT(send(fx.peer, "x", 1, 0) == 1);
    fx_tick_for(&fx, 150);
    BB_ASSERT(g_reuse_fired == 0);

    close(keep);
    fx_close_peer(&fx);
    bb_socket_close(old_number);
    bb_socket_close(other[1]);
    bb_async_connection_destroy(fx.async);
    bb_runtime_destroy(fx.runtime);
}

#endif /* !_WIN32 */

int main(void)
{
    printf("Starting async shutdown tests...\n");
    test_waits_through_partial_write_then_peer();
    test_deadline_closes_a_silent_peer();
    test_immediate_completion_needs_no_event_loop();
    test_peer_already_gone_closes_at_once();
    test_owner_close_aborts_the_shutdown();
    test_owner_destroy_during_the_shutdown();
    test_release_finishes_in_the_background();
    test_release_after_shutdown_takes_over();
    test_runtime_shutdown_frees_a_released_connection();
    test_runtime_shutdown_with_an_owned_shutdown();
    test_plain_tcp_closes_immediately();
#if !defined(_WIN32)
    test_deadline_deregisters_the_waiting_watcher();
#endif
    printf("All async shutdown tests passed.\n");
    return 0;
}
