#include "blue-bird/utils/time.h"

#include <stdio.h>
#include <string.h>
#include <blue-bird/error/assert.h>
#include <blue-bird/utils/platform.h>


void test_now_sec(void)
{
    printf("Testing now seconds...\n");
    int64_t t1 = bb_time_now_sec();
    int64_t t2 = bb_time_now_sec();

    BB_ASSERT(t1 > 0);
    BB_ASSERT(t2 >= t1);
}

void test_now_ms(void)
{
    printf("Testing now milliseconds...\n");
    int64_t t1 = bb_time_now_ms();
    int64_t t2 = bb_time_now_ms();

    BB_ASSERT(t1 > 0);
    BB_ASSERT(t2 >= t1);
}

void test_now_consistency(void)
{
    printf("Testing seconds/milliseconds consistency...\n");
    int64_t sec = bb_time_now_sec();
    int64_t ms = bb_time_now_ms();

    /* These are separate clock reads, so allow a one-second boundary. */
    BB_ASSERT(ms / 1000 >= sec - 1);
    BB_ASSERT(ms / 1000 <= sec + 1);
}

void test_monotonic_increases(void)
{
    printf("Testing monotonic increases...\n");
    int64_t t1 = bb_time_monotonic_ms();

    /* sleep 10ms */
#if defined(_WIN32)
    Sleep(10);
#else
    usleep(10000);
#endif

    int64_t t2 = bb_time_monotonic_ms();

    BB_ASSERT(t2 > t1);
}

void test_rfc1123_format(void)
{
    printf("Testing rfc1123 format...\n");
    char buf[64];

    /* Known timestamp: 06 Nov 1994 08:49:37 GMT */
    int64_t ts = 784111777;

    int rc = bb_time_format_rfc1123(ts, buf, sizeof(buf));
    BB_ASSERT(rc == 0);

    BB_ASSERT(strcmp(buf, "Sun, 06 Nov 1994 08:49:37 GMT") == 0);
}

void test_rfc1123_epoch(void)
{
    printf("Testing rfc1123 epoch formatting...\n");
    char buf[30]; /* 29 characters plus the null terminator. */

    int rc = bb_time_format_rfc1123(0, buf, sizeof(buf));
    BB_ASSERT(rc == 0);
    BB_ASSERT(strcmp(buf, "Thu, 01 Jan 1970 00:00:00 GMT") == 0);
}

void test_rfc1123_exact_buffer_size(void)
{
    printf("Testing rfc1123 exact buffer size...\n");
    char buf[30]; /* Minimum successful size: 29 + '\\0'. */

    int rc = bb_time_format_rfc1123(784111777, buf, sizeof(buf));
    BB_ASSERT(rc == 0);
    BB_ASSERT(strcmp(buf, "Sun, 06 Nov 1994 08:49:37 GMT") == 0);
}

void test_iso8601_format(void)
{
    printf("Testing iso8601 format...\n");
    char buf[64];

    int64_t ts = 784111777;

    int rc = bb_time_format_iso8601(ts, buf, sizeof(buf));
    BB_ASSERT(rc == 0);

    BB_ASSERT(strcmp(buf, "1994-11-06T08:49:37Z") == 0);
}

void test_iso8601_epoch(void)
{
    printf("Testing iso8601 epoch formatting...\n");
    char buf[21]; /* 20 characters plus the null terminator. */

    int rc = bb_time_format_iso8601(0, buf, sizeof(buf));
    BB_ASSERT(rc == 0);
    BB_ASSERT(strcmp(buf, "1970-01-01T00:00:00Z") == 0);
}

void test_iso8601_buffer_too_small(void)
{
    printf("Testing iso8601 buffer too small...\n");
    char buf[20];

    int rc = bb_time_format_iso8601(784111777, buf, sizeof(buf));
    BB_ASSERT(rc != 0);
}

void test_rfc1123_buffer_too_small(void)
{
    printf("Testing rfc1123 buffer too small...\n");
    char buf[8];

    int rc = bb_time_format_rfc1123(784111777, buf, sizeof(buf));

    BB_ASSERT(rc != 0);
}

void test_rfc1123_parse(void)
{
    printf("Testing rfc1123 parsing...\n");
    const char *str = "Sun, 06 Nov 1994 08:49:37 GMT";
    int64_t ts = 0;

    int rc = bb_time_parse_rfc1123(str, &ts);

    BB_ASSERT(rc == 0);
    BB_ASSERT(ts == 784111777);
}

void test_rfc1123_parse_invalid_month(void)
{
    printf("Testing rfc1123 parsing with invalid month...\n");
    const char *str = "Sun, 06 Foo 1994 08:49:37 GMT";
    int64_t ts = 0;

    int rc = bb_time_parse_rfc1123(str, &ts);
    BB_ASSERT(rc != 0);
}

void test_rfc1123_parse_invalid_input(void)
{
    printf("Testing rfc1123 parsing with invalid input...\n");
    int64_t ts = 0;

    int rc = bb_time_parse_rfc1123("not a date", &ts);
    BB_ASSERT(rc != 0);
}

int main(void)
{
    test_now_sec();
    test_now_ms();
    test_now_consistency();
    test_monotonic_increases();

    test_rfc1123_format();
    test_rfc1123_epoch();
    test_rfc1123_exact_buffer_size();
    test_rfc1123_buffer_too_small();

    test_iso8601_format();
    test_iso8601_epoch();
    test_iso8601_buffer_too_small();

    test_rfc1123_parse();
    test_rfc1123_parse_invalid_month();
    test_rfc1123_parse_invalid_input();

    printf("All time util tests passed.\n");
    return 0;
}
