#include "blue-bird/web/websocket/websocket.h"
#include "websocket/websocket_internal.h"

#include <blue-bird/utils/platform.h>
#include <blue-bird/utils/time.h>
#include <blue-bird/error/assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bb_async_connection_t *create_test_connection(void)
{
    bb_async_connection_t *async_conn = calloc(1, sizeof(*async_conn));

    BB_ASSERT(async_conn);

    async_conn->connection = calloc(1, sizeof(*async_conn->connection));

    BB_ASSERT(async_conn->connection);

    async_conn->connection->fd = -1;

    return async_conn;
}

void test_websocket_create_destroy(void)
{
    printf("\tTesting websocket create/destroy...\n");

    bb_async_connection_t *async_conn = create_test_connection();

    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);

    BB_ASSERT(ws != NULL);

    bb_websocket_destroy(ws);
}

void test_queue_text_frame(void)
{
    printf("\tTesting text frame serialization...\n");

    bb_async_connection_t *async_conn = create_test_connection();

    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);

    bb_error_t err = bb_websocket_queue_text(ws, "hello");

    BB_ASSERT(err.code == BB_OK);

    BB_ASSERT(async_conn->connection->write_data != NULL);

    unsigned char *buf = (unsigned char *)async_conn->connection->write_data->write_buffer;

    BB_ASSERT(buf[0] == 0x81);

    BB_ASSERT(buf[1] == 5);

    BB_ASSERT(memcmp(buf + 2, "hello", 5) == 0);

    bb_websocket_destroy(ws);
}

void test_queue_binary_frame(void)
{
    printf("\tTesting binary frame serialization...\n");

    bb_async_connection_t *async_conn = create_test_connection();

    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);

    unsigned char payload[] =
    {
        0x01,
        0x02,
        0x03,
        0x04
    };

    bb_error_t err = bb_websocket_queue_binary(ws, payload, sizeof(payload));

    BB_ASSERT(err.code == BB_OK);

    unsigned char *buf = (unsigned char *)async_conn->connection->write_data->write_buffer;

    BB_ASSERT(buf[0] == 0x82);

    BB_ASSERT(buf[1] == 4);

    BB_ASSERT(memcmp(buf + 2, payload, 4) == 0);

    bb_websocket_destroy(ws);
}

void test_queue_ping(void)
{
    printf("\tTesting ping frame...\n");

    bb_async_connection_t *async_conn = create_test_connection();

    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);

    bb_error_t err = bb_websocket_queue_ping(ws, NULL, 0);

    BB_ASSERT(err.code == BB_OK);

    unsigned char *buf = (unsigned char *)async_conn->connection->write_data->write_buffer;

    BB_ASSERT(buf[0] == 0x89);

    BB_ASSERT(buf[1] == 0);

    bb_websocket_destroy(ws);
}

void test_queue_pong(void)
{
    printf("\tTesting pong frame...\n");

    bb_async_connection_t *async_conn = create_test_connection();

    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);

    bb_error_t err = bb_websocket_queue_pong(ws, NULL, 0);

    BB_ASSERT(err.code == BB_OK);

    unsigned char *buf = (unsigned char *)async_conn->connection->write_data->write_buffer;

    BB_ASSERT(buf[0] == 0x8A);

    BB_ASSERT(buf[1] == 0);

    bb_websocket_destroy(ws);
}

void test_queue_close(void)
{
    printf("\tTesting close frame...\n");

    bb_async_connection_t *async_conn = create_test_connection();

    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);

    bb_error_t err = bb_websocket_queue_close(ws, 1000, NULL);

    BB_ASSERT(err.code == BB_OK);

    unsigned char *buf = (unsigned char *)async_conn->connection->write_data->write_buffer;

    BB_ASSERT(buf[0] == 0x88);

    BB_ASSERT(buf[1] == 2);

    uint16_t code;
    memcpy(&code, buf + 2, sizeof(code));
    BB_ASSERT(ntohs(code) == 1000);

    bb_websocket_destroy(ws);
}

void test_parse_unmasked_text_frame(void)
{
    printf("\tTesting frame parsing...\n");

    bb_async_connection_t *async_conn = create_test_connection();

    async_conn->connection->buffer = malloc(7);

    memcpy(async_conn->connection->buffer, "\x81\x05hello", 7);

    async_conn->connection->buffer_length = 7;
    async_conn->connection->buffer_capacity = 7;

    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_CLIENT);

    bb_ws_frame_t frame = {0};

    bb_error_t err = bb_websocket_read_frames(ws, &frame);

    BB_ASSERT(err.code == BB_OK);

    BB_ASSERT(frame.fin == 1);

    BB_ASSERT(frame.opcode == BB_WS_TEXT);

    BB_ASSERT(frame.payload_length == 5);

    BB_ASSERT(strcmp(frame.payload, "hello") == 0);

    bb_ws_frame_destroy(&frame);

    bb_websocket_destroy(ws);
}

void test_parse_masked_text_frame(void)
{
    printf("\tTesting masked frame parsing...\n");

    bb_async_connection_t *async_conn = create_test_connection();

    unsigned char frame_bytes[] =
    {
        0x81,
        0x85,

        0x37,
        0xFA,
        0x21,
        0x3D,

        0x7F,
        0x9F,
        0x4D,
        0x51,
        0x58
    };

    async_conn->connection->buffer = malloc(sizeof(frame_bytes));

    memcpy(async_conn->connection->buffer, frame_bytes, sizeof(frame_bytes));

    async_conn->connection->buffer_length = sizeof(frame_bytes);

    async_conn->connection->buffer_capacity = sizeof(frame_bytes);

    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);

    bb_ws_frame_t frame = {0};

    bb_error_t err = bb_websocket_read_frames(ws, &frame);

    BB_ASSERT(err.code == BB_OK);

    BB_ASSERT(frame.opcode == BB_WS_TEXT);

    BB_ASSERT(strcmp(frame.payload, "Hello") == 0);

    bb_ws_frame_destroy(&frame);

    bb_websocket_destroy(ws);
}

static int g_fragment_messages = 0;
static char g_fragment_payload[32];
static size_t g_fragment_length = 0;

static bb_error_t fragment_message_handler(bb_websocket_t *ws, const bb_ws_message_t *message)
{
    (void)ws;
    BB_ASSERT(bb_ws_message_get_type(message) == BB_WS_MESSAGE_TEXT);
    g_fragment_length = bb_ws_message_get_length(message);
    BB_ASSERT(g_fragment_length < sizeof(g_fragment_payload));
    memcpy(g_fragment_payload, bb_ws_message_get_data(message), g_fragment_length);
    g_fragment_messages++;
    return BB_SUCCESS();
}

void test_fragmented_message_reassembly(void)
{
    printf("\tTesting fragmented WebSocket message reassembly...\n");
    bb_async_connection_t *async_conn = create_test_connection();
    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);
    BB_ASSERT(ws != NULL);
    ws->handler = fragment_message_handler;
    g_fragment_messages = 0;
    g_fragment_length = 0;

    bb_ws_frame_t first = {0};
    first.fin = 0;
    first.opcode = BB_WS_TEXT;
    first.payload = "hel";
    first.payload_length = 3;
    BB_ASSERT(bb_websocket_process_data_frame(ws, &first).code == BB_OK);
    BB_ASSERT(g_fragment_messages == 0);

    /* A control frame can be interleaved; it does not touch fragment state. */
    bb_ws_frame_t last = {0};
    last.fin = 1;
    last.opcode = BB_WS_CONTINUATION;
    last.payload = "lo";
    last.payload_length = 2;
    BB_ASSERT(bb_websocket_process_data_frame(ws, &last).code == BB_OK);
    BB_ASSERT(g_fragment_messages == 1);
    BB_ASSERT(g_fragment_length == 5);
    BB_ASSERT(memcmp(g_fragment_payload, "hello", 5) == 0);
    BB_ASSERT(ws->fragment_opcode == 0);
    BB_ASSERT(ws->fragment_length == 0);
    bb_websocket_destroy(ws);
}

void test_fragmentation_sequence_validation(void)
{
    printf("\tTesting WebSocket fragmentation sequence validation...\n");
    bb_async_connection_t *async_conn = create_test_connection();
    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);
    bb_ws_frame_t continuation = {0};
    continuation.fin = 1;
    continuation.opcode = BB_WS_CONTINUATION;
    continuation.payload = "x";
    continuation.payload_length = 1;
    BB_ASSERT(bb_websocket_process_data_frame(ws, &continuation).code == BB_ERR_BAD_REQUEST);

    bb_ws_frame_t first = {0};
    first.fin = 0;
    first.opcode = BB_WS_TEXT;
    first.payload = "a";
    first.payload_length = 1;
    BB_ASSERT(bb_websocket_process_data_frame(ws, &first).code == BB_OK);
    bb_ws_frame_t overlapping = {0};
    overlapping.fin = 1;
    overlapping.opcode = BB_WS_BINARY;
    overlapping.payload = "b";
    overlapping.payload_length = 1;
    BB_ASSERT(bb_websocket_process_data_frame(ws, &overlapping).code == BB_ERR_BAD_REQUEST);
    bb_websocket_destroy(ws);
}

void test_fragmented_text_utf8_validation(void)
{
    printf("\tTesting UTF-8 validation across WebSocket fragments...\n");
    bb_async_connection_t *async_conn = create_test_connection();
    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);
    ws->handler = fragment_message_handler;
    g_fragment_messages = 0;
    const char first_byte[] = {(char)0xE2};
    const char remaining[] = {(char)0x82, (char)0xAC};
    bb_ws_frame_t first = {0};
    first.fin = 0; first.opcode = BB_WS_TEXT;
    first.payload = (char *)first_byte; first.payload_length = sizeof(first_byte);
    BB_ASSERT(bb_websocket_process_data_frame(ws, &first).code == BB_OK);
    bb_ws_frame_t last = {0};
    last.fin = 1; last.opcode = BB_WS_CONTINUATION;
    last.payload = (char *)remaining; last.payload_length = sizeof(remaining);
    BB_ASSERT(bb_websocket_process_data_frame(ws, &last).code == BB_OK);
    BB_ASSERT(g_fragment_messages == 1);
    BB_ASSERT(g_fragment_length == 3);
    bb_websocket_destroy(ws);

    async_conn = create_test_connection();
    ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);
    const char invalid_utf8[] = {(char)0xC0};
    first.payload = (char *)invalid_utf8; first.payload_length = 1; first.fin = 1;
    BB_ASSERT(bb_websocket_process_data_frame(ws, &first).code == BB_ERR_BAD_REQUEST);
    bb_websocket_destroy(ws);
}

static void assert_frame_rejected(const unsigned char *bytes, size_t length, bb_websocket_mode_t mode)
{
    bb_async_connection_t *async_conn = create_test_connection();
    async_conn->connection->buffer = malloc(length);
    BB_ASSERT(async_conn->connection->buffer != NULL);
    memcpy(async_conn->connection->buffer, bytes, length);
    async_conn->connection->buffer_length = length;
    async_conn->connection->buffer_capacity = length;
    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, mode);
    bb_ws_frame_t frame = {0};
    bb_error_t err = bb_websocket_read_frames(ws, &frame);
    BB_ASSERT(err.code == BB_ERR_BAD_REQUEST);
    bb_ws_frame_destroy(&frame);
    bb_websocket_destroy(ws);
}

void test_reject_invalid_rfc6455_frames(void)
{
    printf("\tTesting RFC 6455 frame validation...\n");
    const unsigned char rsv_set[] = {0xC1, 0x80, 1, 2, 3, 4};
    const unsigned char reserved_opcode[] = {0x83, 0x80, 1, 2, 3, 4};
    const unsigned char fragmented_ping[] = {0x09, 0x80, 1, 2, 3, 4};
    const unsigned char oversized_ping[] = {0x89, 0xFE, 0x00, 0x7E, 1, 2, 3, 4};
    const unsigned char nonminimal_length[] = {0x81, 0xFE, 0x00, 0x01, 1, 2, 3, 4, 'x'};
    const unsigned char high_bit_length[] = {0x82, 0xFF, 0x80, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4};
    const unsigned char unmasked_client_frame[] = {0x81, 0x01, 'x'};
    const unsigned char masked_server_frame[] = {0x81, 0x81, 1, 2, 3, 4, 'x'};
    const unsigned char one_byte_close[] = {0x88, 0x81, 1, 2, 3, 4, 'x' ^ 1};
    const unsigned char forbidden_close_code[] = {0x88, 0x82, 1, 2, 3, 4, 0x02, 0xEF};
    const unsigned char invalid_close_utf8[] = {0x88, 0x83, 1, 2, 3, 4, 0x02, 0xEA, 0xC1};
    assert_frame_rejected(rsv_set, sizeof(rsv_set), BB_WEBSOCKET_SERVER);
    assert_frame_rejected(reserved_opcode, sizeof(reserved_opcode), BB_WEBSOCKET_SERVER);
    assert_frame_rejected(fragmented_ping, sizeof(fragmented_ping), BB_WEBSOCKET_SERVER);
    assert_frame_rejected(oversized_ping, sizeof(oversized_ping), BB_WEBSOCKET_SERVER);
    assert_frame_rejected(nonminimal_length, sizeof(nonminimal_length), BB_WEBSOCKET_SERVER);
    assert_frame_rejected(high_bit_length, sizeof(high_bit_length), BB_WEBSOCKET_SERVER);
    assert_frame_rejected(unmasked_client_frame, sizeof(unmasked_client_frame), BB_WEBSOCKET_SERVER);
    assert_frame_rejected(masked_server_frame, sizeof(masked_server_frame), BB_WEBSOCKET_CLIENT);
    assert_frame_rejected(one_byte_close, sizeof(one_byte_close), BB_WEBSOCKET_SERVER);
    assert_frame_rejected(forbidden_close_code, sizeof(forbidden_close_code), BB_WEBSOCKET_SERVER);
    assert_frame_rejected(invalid_close_utf8, sizeof(invalid_close_utf8), BB_WEBSOCKET_SERVER);
}

void test_outbound_control_and_text_validation(void)
{
    printf("\tTesting outbound WebSocket payload validation...\n");
    bb_async_connection_t *async_conn = create_test_connection();
    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);
    char oversized_reason[125];
    memset(oversized_reason, 'r', sizeof(oversized_reason) - 1);
    oversized_reason[sizeof(oversized_reason) - 1] = '\0';
    char oversized_ping[126];
    memset(oversized_ping, 'p', sizeof(oversized_ping));
    const char invalid_text[] = {(char)0xC0, '\0'};
    BB_ASSERT(bb_websocket_queue_ping(ws, oversized_ping, sizeof(oversized_ping)).code == BB_ERR_BAD_REQUEST);
    BB_ASSERT(bb_websocket_queue_close(ws, 1005, NULL).code == BB_ERR_BAD_REQUEST);
    BB_ASSERT(bb_websocket_queue_close(ws, 1000, oversized_reason).code == BB_ERR_BAD_REQUEST);
    BB_ASSERT(bb_websocket_queue_text(ws, invalid_text).code == BB_ERR_BAD_REQUEST);
    bb_websocket_destroy(ws);
}

void test_invalid_arguments(void)
{
    printf("\tTesting invalid arguments...\n");

    bb_error_t err;

    err = bb_websocket_queue_text(NULL, "hello");

    BB_ASSERT(err.code != BB_OK);

    err = bb_websocket_queue_binary(NULL, "abc", 3);

    BB_ASSERT(err.code != BB_OK);
}

void test_websocket_accept_key(void)
{
    printf("\tTesting websocket accept key...\n");

    char *accept = bb_websocket_accept_key("dGhlIHNhbXBsZSBub25jZQ==");

    BB_ASSERT(accept != NULL);

    BB_ASSERT(strcmp(accept, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 0);

    free(accept);
}

void test_parse_multiple_frames(void)
{
    printf("\tTesting multiple frames...\n");

    bb_async_connection_t *async_conn = create_test_connection();

    unsigned char frames[] =
    {
        0x81, 0x05,
        'h','e','l','l','o',

        0x81, 0x05,
        'w','o','r','l','d'
    };

    async_conn->connection->buffer = malloc(sizeof(frames));

    memcpy(async_conn->connection->buffer, frames, sizeof(frames));

    async_conn->connection->buffer_length = sizeof(frames);
    async_conn->connection->buffer_capacity = sizeof(frames);

    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_CLIENT);

    bb_ws_frame_t frame = {0};

    bb_error_t err = bb_websocket_read_frames(ws, &frame);

    BB_ASSERT(err.code == BB_OK);

    BB_ASSERT(strcmp(frame.payload, "hello") == 0);
    BB_ASSERT(frame.next != NULL);

    BB_ASSERT(strcmp(frame.next->payload, "world") == 0);
    BB_ASSERT(frame.next->next == NULL);

    BB_ASSERT(async_conn->connection->buffer_length == 0);

    bb_ws_frame_destroy(&frame);

    bb_websocket_destroy(ws);
}


static int g_state_messages = 0;

static bb_error_t state_message_handler(bb_websocket_t *ws, const bb_ws_message_t *message)
{
    (void)ws;
    (void)message;
    g_state_messages++;
    return BB_SUCCESS();
}

void test_websocket_state_reporting(void)
{
    printf("\tTesting WebSocket state reporting...\n");

    /* A session without a connection is CLOSED, whatever its flags say. */
    BB_ASSERT(bb_websocket_get_state(NULL) == BB_WS_STATE_CLOSED);

    bb_runtime_t *runtime = bb_runtime_create();
    bb_websocket_t *unconnected = bb_websocket_create_on_runtime(runtime);
    BB_ASSERT(unconnected != NULL);
    BB_ASSERT(bb_websocket_get_state(unconnected) == BB_WS_STATE_CLOSED);
    bb_websocket_destroy(unconnected);
    bb_runtime_destroy(runtime);

    bb_async_connection_t *async_conn = create_test_connection();
    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);
    BB_ASSERT(ws != NULL);
    BB_ASSERT(bb_websocket_get_state(ws) == BB_WS_STATE_OPEN);

    /* The connection going away underneath the session is CLOSED. */
    bb_connection_t *connection = async_conn->connection;
    async_conn->connection = NULL;
    BB_ASSERT(bb_websocket_get_state(ws) == BB_WS_STATE_CLOSED);
    async_conn->connection = connection;

    bb_websocket_destroy(ws);
}

void test_websocket_close_starts_closing(void)
{
    printf("\tTesting a queued Close moves the session to CLOSING (one Close only)...\n");

    bb_async_connection_t *async_conn = create_test_connection();
    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);
    BB_ASSERT(ws != NULL);

    BB_ASSERT(bb_websocket_queue_close(ws, 1000, "bye").code == BB_OK);
    BB_ASSERT(bb_websocket_get_state(ws) == BB_WS_STATE_CLOSING);

    /* Exactly one frame is buffered, and it is the Close. */
    BB_ASSERT(async_conn->connection->write_data != NULL);
    BB_ASSERT(async_conn->connection->write_data->next == NULL);
    BB_ASSERT((unsigned char)async_conn->connection->write_data->write_buffer[0] == 0x88);

    /* No new application messages, no control frames, no second Close. */
    BB_ASSERT(bb_websocket_queue_text(ws, "late").code == BB_ERR_CONNECTION_CLOSED);
    BB_ASSERT(bb_websocket_queue_binary(ws, "x", 1).code == BB_ERR_CONNECTION_CLOSED);
    BB_ASSERT(bb_websocket_queue_ping(ws, NULL, 0).code == BB_ERR_CONNECTION_CLOSED);
    BB_ASSERT(bb_websocket_queue_pong(ws, NULL, 0).code == BB_ERR_CONNECTION_CLOSED);
    BB_ASSERT(bb_websocket_queue_close(ws, 1001, NULL).code == BB_ERR_CONNECTION_CLOSED);
    BB_ASSERT(async_conn->connection->write_data->next == NULL);

    /* The public senders report the same error before touching the wire. */
    BB_ASSERT(bb_websocket_send_text(ws, "late").code == BB_ERR_CONNECTION_CLOSED);
    BB_ASSERT(bb_websocket_send_binary(ws, "x", 1).code == BB_ERR_CONNECTION_CLOSED);
    BB_ASSERT(bb_websocket_send_ping(ws, NULL, 0).code == BB_ERR_CONNECTION_CLOSED);
    BB_ASSERT(bb_websocket_send_close(ws, 1000, NULL).code == BB_ERR_CONNECTION_CLOSED);

    /* The state never moves backwards. */
    BB_ASSERT(bb_websocket_get_state(ws) == BB_WS_STATE_CLOSING);

    bb_websocket_destroy(ws);
}

void test_websocket_failed_close_does_not_start_closing(void)
{
    printf("\tTesting an invalid Close leaves the session OPEN...\n");

    bb_async_connection_t *async_conn = create_test_connection();
    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);
    BB_ASSERT(ws != NULL);

    BB_ASSERT(bb_websocket_queue_close(ws, 1005, NULL).code != BB_OK);   /* reserved code */
    BB_ASSERT(bb_websocket_get_state(ws) == BB_WS_STATE_OPEN);
    BB_ASSERT(bb_websocket_queue_text(ws, "still fine").code == BB_OK);

    bb_websocket_destroy(ws);
}

void test_websocket_closing_drops_inbound_messages(void)
{
    printf("\tTesting inbound data messages are dropped once closing begins...\n");

    bb_async_connection_t *async_conn = create_test_connection();
    bb_websocket_t *ws = bb_websocket_create_with_type(async_conn, BB_WEBSOCKET_SERVER);
    BB_ASSERT(ws != NULL);
    ws->handler = state_message_handler;
    g_state_messages = 0;

    bb_ws_frame_t frame = {0};
    frame.fin = 1;
    frame.opcode = BB_WS_TEXT;
    frame.payload = "hi";
    frame.payload_length = 2;

    BB_ASSERT(bb_websocket_process_data_frame(ws, &frame).code == BB_OK);
    BB_ASSERT(g_state_messages == 1);

    BB_ASSERT(bb_websocket_queue_close(ws, 1000, NULL).code == BB_OK);
    BB_ASSERT(bb_websocket_process_data_frame(ws, &frame).code == BB_OK);
    BB_ASSERT(g_state_messages == 1);   /* dropped, not delivered */

    bb_websocket_destroy(ws);
}


/* --- closing handshake, driven by a real runtime over a socketpair --------- */

typedef struct
{
    bb_runtime_t *runtime;
    bb_async_connection_t *async_conn;
    bb_websocket_t *ws;
    bb_socket_t peer;   /* the far end of the connection, held by the test */
    int closed_calls;
    bb_ws_state_t state_in_callback;
} handshake_t;

static void handshake_close_cb(bb_websocket_t *ws, void *userdata)
{
    handshake_t *h = userdata;
    h->closed_calls++;
    h->state_in_callback = bb_websocket_get_state(ws);
}

static void handshake_open(handshake_t *h, uint32_t close_timeout_ms)
{
    bb_socket_t pair[2];
    BB_ASSERT(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
    BB_ASSERT(bb_socket_set_nonblocking(pair[0]) == 0);   /* the server side, like an accepted socket */

    memset(h, 0, sizeof(*h));
    h->peer = pair[1];
    h->runtime = bb_runtime_create();
    BB_ASSERT(h->runtime != NULL);
    bb_runtime_set_running(h->runtime);

    h->async_conn = bb_async_connection_create(h->runtime);
    BB_ASSERT(h->async_conn != NULL);
    h->async_conn->connection = bb_connection_create(pair[0]);
    BB_ASSERT(h->async_conn->connection != NULL);

    h->ws = bb_websocket_create_with_type(h->async_conn, BB_WEBSOCKET_SERVER);
    BB_ASSERT(h->ws != NULL);
    bb_websocket_set_close_callback(h->ws, handshake_close_cb, h);
    bb_websocket_set_close_timeout(h->ws, close_timeout_ms);
    BB_ASSERT(!BB_FAILED(bb_websocket_create_read_task(h->ws)));
}

/* Ticks the runtime until `*counter` reaches `want` or `ms` pass. */
static bool handshake_wait(handshake_t *h, const int *counter, int want, int ms)
{
    int64_t deadline = bb_time_monotonic_ms() + ms;

    while (*counter < want && bb_time_monotonic_ms() < deadline)
    {
        bb_runtime_tick(h->runtime);
    }
    return *counter >= want;
}

static void handshake_finish(handshake_t *h)
{
    bb_websocket_destroy(h->ws);
    bb_runtime_destroy(h->runtime);
    bb_socket_close(h->peer);
}

static void handshake_send_masked_close(handshake_t *h, uint16_t code)
{
    const unsigned char key[4] = {0x01, 0x02, 0x03, 0x04};
    unsigned char f[8] = {0x88, 0x80 | 2, key[0], key[1], key[2], key[3],
                          (unsigned char)((code >> 8) ^ key[0]), (unsigned char)((code & 0xff) ^ key[1])};
    BB_ASSERT(send(h->peer, (const char *)f, sizeof(f), 0) == (int)sizeof(f));
}

void test_websocket_local_close_completes_when_peer_answers(void)
{
    printf("\tTesting a local Close completes the handshake when the peer answers...\n");

    handshake_t h;
    handshake_open(&h, 5000);

    BB_ASSERT(!BB_FAILED(bb_websocket_send_close(h.ws, 1000, "bye")));
    BB_ASSERT(bb_websocket_get_state(h.ws) == BB_WS_STATE_CLOSING);

    /* Our Close reached the peer, and we are still waiting for its answer. */
    unsigned char in[16];
    int n = (int)recv(h.peer, (char *)in, sizeof(in), 0);
    BB_ASSERT(n == 2 + 2 + 3);
    BB_ASSERT(in[0] == 0x88 && in[1] == 5 && in[2] == 0x03 && in[3] == 0xE8);
    BB_ASSERT(!handshake_wait(&h, &h.closed_calls, 1, 100));
    BB_ASSERT(bb_websocket_get_state(h.ws) == BB_WS_STATE_CLOSING);

    /* The peer's Close completes it, long before the 5 s deadline. */
    int64_t start = bb_time_monotonic_ms();
    handshake_send_masked_close(&h, 1000);
    BB_ASSERT(handshake_wait(&h, &h.closed_calls, 1, 2000));
    BB_ASSERT(bb_time_monotonic_ms() - start < 1000);
    BB_ASSERT(h.closed_calls == 1);
    BB_ASSERT(h.state_in_callback == BB_WS_STATE_CLOSED);
    BB_ASSERT(bb_websocket_get_state(h.ws) == BB_WS_STATE_CLOSED);

    /* The server (us) closed the connection: the peer sees EOF, nothing more. */
    BB_ASSERT(recv(h.peer, (char *)in, sizeof(in), 0) == 0);

    handshake_finish(&h);
}

void test_websocket_silent_peer_is_dropped_at_the_deadline(void)
{
    printf("\tTesting a silent peer is dropped when the close timeout expires...\n");

    handshake_t h;
    handshake_open(&h, 80);

    int64_t start = bb_time_monotonic_ms();
    BB_ASSERT(!BB_FAILED(bb_websocket_send_close(h.ws, 1001, NULL)));
    BB_ASSERT(bb_websocket_get_state(h.ws) == BB_WS_STATE_CLOSING);

    BB_ASSERT(handshake_wait(&h, &h.closed_calls, 1, 3000));
    int64_t waited = bb_time_monotonic_ms() - start;
    BB_ASSERT(waited >= 60);     /* it did wait for the peer... */
    BB_ASSERT(waited < 1500);    /* ...but only until the deadline */
    BB_ASSERT(h.closed_calls == 1);
    BB_ASSERT(h.state_in_callback == BB_WS_STATE_CLOSED);

    handshake_finish(&h);
}

void test_websocket_peer_close_is_echoed_then_connection_closes(void)
{
    printf("\tTesting a peer Close is echoed once and the connection is then closed...\n");

    handshake_t h;
    handshake_open(&h, 5000);

    handshake_send_masked_close(&h, 1001);
    BB_ASSERT(handshake_wait(&h, &h.closed_calls, 1, 2000));
    BB_ASSERT(h.closed_calls == 1);

    unsigned char in[16];
    int n = (int)recv(h.peer, (char *)in, sizeof(in), 0);
    BB_ASSERT(n == 4);                                   /* exactly one echoed Close... */
    BB_ASSERT(in[0] == 0x88 && in[1] == 2 && in[2] == 0x03 && in[3] == 0xE9);
    BB_ASSERT(recv(h.peer, (char *)in, sizeof(in), 0) == 0);   /* ...then EOF */

    handshake_finish(&h);
}

void test_websocket_destroy_while_closing_cancels_the_deadline(void)
{
    printf("\tTesting destroying a session mid-handshake leaves no timer behind...\n");

    handshake_t h;
    handshake_open(&h, 30);

    BB_ASSERT(!BB_FAILED(bb_websocket_send_close(h.ws, 1000, NULL)));
    BB_ASSERT(bb_websocket_get_state(h.ws) == BB_WS_STATE_CLOSING);

    bb_websocket_destroy(h.ws);
    h.ws = NULL;

    /* Let the would-be deadline pass; a timer that outlived the session would
     * touch freed memory (ASan). */
    int64_t until = bb_time_monotonic_ms() + 120;
    while (bb_time_monotonic_ms() < until)
    {
        bb_runtime_tick(h.runtime);
    }

    bb_runtime_destroy(h.runtime);
    bb_socket_close(h.peer);
}

void test_websocket_runtime_shutdown_while_closing(void)
{
    printf("\tTesting the runtime shutting down mid-handshake does not leave a dangling timer...\n");

    handshake_t h;
    handshake_open(&h, 5000);

    BB_ASSERT(!BB_FAILED(bb_websocket_send_close(h.ws, 1000, NULL)));

    /* Tasks end with SHUTDOWN; the session's pointer to its timer is cleared by
     * the timer's own cleanup, so destroying the session afterwards is safe. */
    bb_runtime_destroy(h.runtime);
    BB_ASSERT(h.ws->close_timer == NULL);

    bb_websocket_destroy(h.ws);
    bb_socket_close(h.peer);
}

int main(void)
{
    printf("Running WebSocket tests...\n");

    test_websocket_create_destroy();

    test_queue_text_frame();

    test_queue_binary_frame();

    test_queue_ping();

    test_queue_pong();

    test_queue_close();

    test_parse_unmasked_text_frame();

    test_parse_masked_text_frame();

    test_invalid_arguments();

    test_websocket_accept_key();

    test_parse_multiple_frames();

    test_reject_invalid_rfc6455_frames();
    test_outbound_control_and_text_validation();
    test_fragmented_message_reassembly();
    test_fragmentation_sequence_validation();
    test_fragmented_text_utf8_validation();
    test_websocket_state_reporting();
    test_websocket_close_starts_closing();
    test_websocket_failed_close_does_not_start_closing();
    test_websocket_closing_drops_inbound_messages();
    test_websocket_local_close_completes_when_peer_answers();
    test_websocket_silent_peer_is_dropped_at_the_deadline();
    test_websocket_peer_close_is_echoed_then_connection_closes();
    test_websocket_destroy_while_closing_cancels_the_deadline();
    test_websocket_runtime_shutdown_while_closing();

    bb_runtime_destroy(bb_runtime_default());
    printf("All tests passed.\n");

    return 0;
}
