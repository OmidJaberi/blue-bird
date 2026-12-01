
#include "blue-bird/utils/uuid.h"

#include <blue-bird/error/assert.h>
#include <stdio.h>
#include <string.h>

/* ---------- Helpers ---------- */

static int is_hex_char(char c)
{
    return (c >= '0' && c <= '9') ||
           (c >= 'a' && c <= 'f');
}

static void test_uuid_string_hexadecimal(const char *uuid)
{
    for (size_t i = 0; i < BB_UUID_STR_LEN; i++)
    {
        if (i == 8 || i == 13 || i == 18 || i == 23)
        {
            BB_ASSERT(uuid[i] == '-');
        }
        else
        {
            BB_ASSERT(is_hex_char(uuid[i]));
        }
    }
}

/* ---------- UUID v4 ---------- */

static void test_uuid_v4_generation(void)
{
    uint8_t uuid[16];

    int rc = bb_uuid_v4(uuid);
    BB_ASSERT(rc == 0);

    /* Version must be 4 */
    BB_ASSERT((uuid[6] & 0xF0) == 0x40);

    /* Variant must be 10xxxxxx */
    BB_ASSERT((uuid[8] & 0xC0) == 0x80);
}

static void test_uuid_v4_string_bits(void)
{
    bb_uuid_t uuid;

    int rc = bb_uuid_v4_string(uuid);
    BB_ASSERT(rc == 0);

    /* Version must be 4 */
    BB_ASSERT(uuid[14] == '4');

    /* Variant must be 10xx, represented by 8, 9, a, or b */
    BB_ASSERT(uuid[19] == '8' ||
              uuid[19] == '9' ||
              uuid[19] == 'a' ||
              uuid[19] == 'b');
}

/* ---------- UUID serialization ---------- */

static void test_uuid_string_format(void)
{
    bb_uuid_t uuid;

    int rc = bb_uuid_v4_string(uuid);
    BB_ASSERT(rc == 0);

    BB_ASSERT(strlen(uuid) == BB_UUID_STR_LEN);
    BB_ASSERT(uuid[BB_UUID_STR_LEN] == '\0');

    /* Check hyphen positions and hexadecimal characters */
    test_uuid_string_hexadecimal(uuid);
}

static void test_uuid_to_string_known_value(void)
{
    const uint8_t input[16] = {
        0x00, 0x01, 0x02, 0x03,
        0x04, 0x05, 0x46, 0x07,
        0x88, 0x09, 0x0A, 0x0B,
        0x0C, 0x0D, 0x0E, 0x0F
    };

    const char expected[] =
        "00010203-0405-4607-8809-0a0b0c0d0e0f";

    bb_uuid_t output;

    int rc = bb_uuid_to_string(input, output);

    BB_ASSERT(rc == 0);
    BB_ASSERT(strcmp(output, expected) == 0);
    BB_ASSERT(strlen(output) == BB_UUID_STR_LEN);
}

/* ---------- UUID uniqueness ---------- */

static void test_uuid_uniqueness(void)
{
    bb_uuid_t a;
    bb_uuid_t b;

    BB_ASSERT(bb_uuid_v4_string(a) == 0);
    BB_ASSERT(bb_uuid_v4_string(b) == 0);

    /* Extremely unlikely to collide */
    BB_ASSERT(strcmp(a, b) != 0);
}

/* ---------- Invalid arguments ---------- */

static void test_uuid_null_arguments(void)
{
    uint8_t uuid[16] = {0};
    bb_uuid_t output;

    /* UUID generation */
    BB_ASSERT(bb_uuid_v4(NULL) != 0);

    /* UUID serialization */
    BB_ASSERT(bb_uuid_to_string(NULL, output) != 0);
    BB_ASSERT(bb_uuid_to_string(uuid, NULL) != 0);

    /* UUID generation and serialization */
    BB_ASSERT(bb_uuid_v4_string(NULL) != 0);
}

/* ---------- Main ---------- */

int main(void)
{
    test_uuid_v4_generation();
    test_uuid_v4_string_bits();

    test_uuid_string_format();
    test_uuid_to_string_known_value();

    test_uuid_uniqueness();

    test_uuid_null_arguments();

    printf("All UUID util tests passed.\n");
    return 0;
}
