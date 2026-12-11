#include "connection/connection.h"

#include <blue-bird/utils/platform.h>
#include <blue-bird/error/assert.h>
#include <pthread.h>
#if !defined(_WIN32)
#include <sys/select.h>
#endif
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define TEST_PORT 18080

static volatile int finished = 0;
static bb_connection_t *server_listener = NULL;


static void complete_client_connect(bb_connection_t *client)
{
    fd_set write_fds;
    FD_ZERO(&write_fds);
    FD_SET(client->fd, &write_fds);
    struct timeval timeout = { 2, 0 };
#if defined(_WIN32)
    BB_ASSERT(select(0, NULL, &write_fds, NULL, &timeout) > 0);
#else
    BB_ASSERT(select(client->fd + 1, NULL, &write_fds, NULL, &timeout) > 0);
#endif
    BB_ASSERT(!BB_FAILED(bb_connection_complete_connect(client)));
}

/* ============================================================
 * Server
 * ============================================================ */

static void *server_thread(void *arg)
{
    (void)arg;

    server_listener = bb_connection_serve(TEST_PORT);
    BB_ASSERT(server_listener != NULL);

    while (!finished)
    {
        bb_usleep(1000);
    }

    bb_connection_destroy(server_listener);

    return NULL;
}

/* ============================================================
 * Tests
 * ============================================================ */

static void connection_test(void)
{
    printf("\tTesting connection establishment...\n");

    bb_connection_t *client = bb_connection_connect_nonblocking("127.0.0.1", "18080");

    BB_ASSERT(client != NULL);
    complete_client_connect(client);

    bb_connection_t *server = NULL;

    while (!server)
    {
        server = bb_connection_accept(server_listener->fd);
        bb_usleep(1000);
    }

    BB_ASSERT(server != NULL);

    bb_connection_destroy(client);
    bb_connection_destroy(server);
}

static void client_to_server_test(void)
{
    printf("\tTesting client -> server transfer...\n");

    bb_connection_t *client = bb_connection_connect_nonblocking("127.0.0.1", "18080");

    BB_ASSERT(client);
    complete_client_connect(client);

    bb_connection_t *server = NULL;

    while (!server)
    {
        server = bb_connection_accept(server_listener->fd);
        bb_usleep(1000);
    }

    char *msg = malloc(6);
    memcpy(msg, "hello", 6);

    BB_ASSERT(bb_connection_buffer_add(client, msg, 6) == 0);
    BB_ASSERT(!BB_FAILED(bb_connection_write(client)));

    while (server->buffer_length < 6)
    {
        bb_connection_read(server);
        bb_usleep(1000);
    }

    BB_ASSERT(server->buffer_length == 6);
    BB_ASSERT(memcmp(server->buffer, "hello", 6) == 0);

    bb_connection_destroy(client);
    bb_connection_destroy(server);
}

static void server_to_client_test(void)
{
    printf("\tTesting server -> client transfer...\n");

    bb_connection_t *client = bb_connection_connect_nonblocking("127.0.0.1", "18080");

    BB_ASSERT(client);
    complete_client_connect(client);

    bb_connection_t *server = NULL;

    while (!server)
    {
        server = bb_connection_accept(server_listener->fd);
        bb_usleep(1000);
    }

    char *msg = malloc(6);
    memcpy(msg, "world", 6);

    BB_ASSERT(bb_connection_buffer_add(server, msg, 6) == 0);
    BB_ASSERT(!BB_FAILED(bb_connection_write(server)));

    while (client->buffer_length < 6)
    {
        bb_connection_read(client);
        bb_usleep(1000);
    }

    BB_ASSERT(client->buffer_length == 6);
    BB_ASSERT(memcmp(client->buffer, "world", 6) == 0);

    bb_connection_destroy(client);
    bb_connection_destroy(server);
}

#define LARGE_SIZE 10000

static void large_transfer_test(void)
{
    printf("\tTesting large transfer...\n");

    bb_connection_t *client = bb_connection_connect_nonblocking("127.0.0.1", "18080");

    BB_ASSERT(client);
    complete_client_connect(client);

    bb_connection_t *server = NULL;

    while (!server)
    {
        server = bb_connection_accept(server_listener->fd);
        bb_usleep(1000);
    }

    char *buffer = malloc(LARGE_SIZE);

    memset(buffer, 'A', LARGE_SIZE);

    BB_ASSERT(bb_connection_buffer_add(client, buffer, LARGE_SIZE) == 0);
    BB_ASSERT(!BB_FAILED(bb_connection_write(client)));

    while (server->buffer_length < LARGE_SIZE)
    {
        bb_connection_read(server);
        bb_usleep(1000);
    }

    BB_ASSERT(server->buffer_length == LARGE_SIZE);

    for (int i = 0; i < LARGE_SIZE; i++)
    {
        BB_ASSERT(server->buffer[i] == 'A');
    }

    BB_ASSERT(server->buffer_capacity >= LARGE_SIZE);

    bb_connection_destroy(client);
    bb_connection_destroy(server);
}

int main(void)
{
    bb_platform_net_init();
    pthread_t thread;

    BB_ASSERT(pthread_create(&thread, NULL, server_thread, NULL) == 0);

    while (!server_listener)
    {
        bb_usleep(1000);
    }

    printf("Running connection integration tests...\n");

    connection_test();
    client_to_server_test();
    server_to_client_test();
    large_transfer_test();

    finished = 1;

    pthread_join(thread, NULL);

    printf("All connection integration tests passed.\n");

    return 0;
}
