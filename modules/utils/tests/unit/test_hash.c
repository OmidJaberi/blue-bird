#include "blue-bird/utils/hash.h"

#include <blue-bird/error/assert.h>
#include <stdio.h>
#include <string.h>

static void digest_to_hex(const unsigned char digest[20], char hex[41])
{
    static const char chars[] = "0123456789abcdef";

    for (int i = 0; i < 20; ++i)
    {
        hex[i * 2] = chars[(digest[i] >> 4) & 0x0F];
        hex[i * 2 + 1] = chars[digest[i] & 0x0F];
    }

    hex[40] = '\0';
}

static void digest_to_hex_256(const unsigned char digest[32], char hex[65])
{
    static const char chars[] = "0123456789abcdef";

    for (int i = 0; i < 32; ++i)
    {
        hex[i * 2] = chars[(digest[i] >> 4) & 0x0F];
        hex[i * 2 + 1] = chars[digest[i] & 0x0F];
    }

    hex[64] = '\0';
}

void test_sha1_empty(void)
{
    printf("\tTesting SHA1 empty string...\n");

    unsigned char digest[20];
    char hex[41];

    bb_sha1("", 0, digest);

    digest_to_hex(digest, hex);

    BB_ASSERT(strcmp(hex, "da39a3ee5e6b4b0d3255bfef95601890afd80709") == 0);
}

void test_sha1_abc(void)
{
    printf("\tTesting SHA1 abc...\n");

    unsigned char digest[20];
    char hex[41];

    bb_sha1("abc", 3, digest);

    digest_to_hex(digest, hex);

    BB_ASSERT(strcmp(hex, "a9993e364706816aba3e25717850c26c9cd0d89d") == 0);
}

void test_sha1_long_vector(void)
{
    printf("\tTesting SHA1 long vector...\n");

    const char *msg = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";

    unsigned char digest[20];
    char hex[41];

    bb_sha1(msg, strlen(msg), digest);

    digest_to_hex(digest, hex);

    BB_ASSERT(strcmp(hex, "84983e441c3bd26ebaae4aa1f95129e5e54670f1") == 0);
}

void test_sha256_empty(void)
{
    printf("\tTesting SHA256 empty string...\n");

    unsigned char digest[32];
    char hex[65];

    bb_sha256("", 0, digest);

    digest_to_hex_256(digest, hex);

    BB_ASSERT(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
}

void test_sha256_abc(void)
{
    printf("\tTesting SHA256 abc...\n");

    unsigned char digest[32];
    char hex[65];

    bb_sha256("abc", 3, digest);

    digest_to_hex_256(digest, hex);

    BB_ASSERT(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
}

void test_sha256_long_vector(void)
{
    printf("\tTesting SHA256 long vector...\n");

    const char *msg = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";

    unsigned char digest[32];
    char hex[65];

    bb_sha256(msg, strlen(msg), digest);

    digest_to_hex_256(digest, hex);

    BB_ASSERT(strcmp(hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") == 0);
}

void test_hmac_sha256(void)
{
    printf("\tTesting HMAC-SHA256...\n");

    const char *msg = "The quick brown fox jumps over the lazy dog";

    unsigned char digest[32];
    char hex[65];

    bb_hmac_sha256("key", 3, msg, strlen(msg), digest);

    digest_to_hex_256(digest, hex);

    BB_ASSERT(strcmp(hex, "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8") == 0);
}

static void check_sha256(const unsigned char digest[32], const char *expected)
{
    char hex[65];
    digest_to_hex_256(digest, hex);
    BB_ASSERT(strcmp(hex, expected) == 0);
}

void test_padding_boundaries(void)
{
    printf("\tTesting SHA1/SHA256 padding boundaries...\n");

    static const struct { size_t len; const char *sha1; const char *sha256; } cases[] = {
        {55, "c1c8bbdc22796e28c0e15163d20899b65621d65a",
             "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318"},
        {56, "c2db330f6083854c99d4b5bfb6e8f29f201be699",
             "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a"},
        {63, "03f09f5b158a7a8cdad920bddc29b81c18a551f5",
             "7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34"},
        {64, "0098ba824b5c16427bd7a1122a5a442a25ec644d",
             "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"},
        {65, "11655326c708d70319be2610e8a57d9a5b959d3b",
             "635361c48bb9eab14198e76ea8ab7f1a41685d6ad62aa9146d301d4f17eb0ae0"},
    };

    char msg[65];
    memset(msg, 'a', sizeof(msg));

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
    {
        unsigned char d1[20], d256[32];
        char hex[41];

        bb_sha1(msg, cases[i].len, d1);
        digest_to_hex(d1, hex);
        BB_ASSERT(strcmp(hex, cases[i].sha1) == 0);

        bb_sha256(msg, cases[i].len, d256);
        check_sha256(d256, cases[i].sha256);
    }
}

void test_sha256_streaming(void)
{
    printf("\tTesting SHA256 streaming...\n");

    unsigned char data[1000], expected[32], actual[32];

    /* Includes zero bytes, so this also covers binary input. */
    for (size_t i = 0; i < sizeof(data); ++i)
        data[i] = (unsigned char)(i % 251);

    bb_sha256(data, sizeof(data), expected);
    check_sha256(expected, "4e4c294b331f7a2099a379bec34b9f9fc03dc46ab465d998f4d683da53487e6d");

    static const size_t chunks[] = {1, 7, 63, 64, 65, 200};

    for (size_t c = 0; c < sizeof(chunks) / sizeof(chunks[0]); ++c)
    {
        bb_sha256_ctx ctx;
        bb_sha256_init(&ctx);

        for (size_t off = 0; off < sizeof(data); off += chunks[c])
        {
            size_t left = sizeof(data) - off;
            bb_sha256_update(&ctx, data + off, left < chunks[c] ? left : chunks[c]);
            bb_sha256_update(&ctx, data, 0); /* must be a no-op */
        }

        bb_sha256_final(&ctx, actual);
        BB_ASSERT(memcmp(actual, expected, 32) == 0);
    }
}

void test_hmac_sha256_key_lengths(void)
{
    printf("\tTesting HMAC-SHA256 key lengths...\n");

    unsigned char key[131], digest[32];

    bb_hmac_sha256("", 0, "", 0, digest);
    check_sha256(digest, "b613679a0814d9ec772f95d778c35fc5ff1697c493715653c6c712144292c5ad");

    memset(key, 'k', sizeof(key));
    bb_hmac_sha256(key, 64, "msg", 3, digest);
    check_sha256(digest, "d62ad25bb128e96ab6ef43464aaf2bb91b5b85f013381e9ba6be747e8d0911b2");
    bb_hmac_sha256(key, 65, "msg", 3, digest);
    check_sha256(digest, "c65585780e821bd312cfaa440c33cb28d6af6b323d4977ae83934834ce589e38");

    /* RFC 4231 test case 6 */
    const char *msg = "Test Using Larger Than Block-Size Key - Hash Key First";
    memset(key, 0xaa, sizeof(key));
    bb_hmac_sha256(key, sizeof(key), msg, strlen(msg), digest);
    check_sha256(digest, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
}

void test_hmac_sha256_context_reuse(void)
{
    printf("\tTesting HMAC-SHA256 streaming and context copy...\n");

    const char *msg = "The quick brown fox jumps over the lazy dog";
    unsigned char digest[32];

    bb_hmac_sha256_ctx base;
    bb_hmac_sha256_init(&base, "key", 3);

    /* PBKDF2 relies on copies of a primed context being independent. */
    for (int i = 0; i < 2; ++i)
    {
        bb_hmac_sha256_ctx ctx = base;
        bb_hmac_sha256_update(&ctx, msg, 10);
        bb_hmac_sha256_update(&ctx, msg + 10, strlen(msg) - 10);
        bb_hmac_sha256_final(&ctx, digest);
        check_sha256(digest, "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8");
    }
}

void test_sha1_all_tail_lengths(void)
{
    printf("\tTesting SHA1 lengths 0 to 200...\n");

    char msg[200];
    unsigned char digests[201 * 20], digest[20];
    char hex[41];

    memset(msg, 'a', sizeof(msg));

    for (size_t len = 0; len <= sizeof(msg); ++len)
        bb_sha1(msg, len, digests + len * 20);

    /* One digest over all 201 results keeps the expected value short. */
    bb_sha1(digests, sizeof(digests), digest);
    digest_to_hex(digest, hex);
    BB_ASSERT(strcmp(hex, "f6f332e8f89c35ee3df74d34ef8fda777d9647b9") == 0);
}

void test_sha1_large_binary(void)
{
    printf("\tTesting SHA1 one million bytes and NULL empty input...\n");

    static char msg[1000000];
    unsigned char digest[20];
    char hex[41];

    memset(msg, 'a', sizeof(msg));
    bb_sha1(msg, sizeof(msg), digest);
    digest_to_hex(digest, hex);
    BB_ASSERT(strcmp(hex, "34aa973cd4c4daa4f61eeb2bdbad27316534016f") == 0);

    const unsigned char binary[] = {0x00, 0xff, 0x00, 0x80};
    bb_sha1(binary, sizeof(binary), digest);
    digest_to_hex(digest, hex);
    BB_ASSERT(strcmp(hex, "ddcb9cf56a8e44a126f45a73254b6971c137369d") == 0);

    bb_sha1(NULL, 0, digest);
    digest_to_hex(digest, hex);
    BB_ASSERT(strcmp(hex, "da39a3ee5e6b4b0d3255bfef95601890afd80709") == 0);
}

int main(void)
{
    printf("Running Hash tests...\n");

    test_sha1_empty();

    test_sha1_abc();

    test_sha1_long_vector();

    test_sha256_empty();

    test_sha256_abc();

    test_sha256_long_vector();

    test_hmac_sha256();

    test_padding_boundaries();

    test_sha256_streaming();

    test_hmac_sha256_key_lengths();

    test_hmac_sha256_context_reuse();

    test_sha1_all_tail_lengths();

    test_sha1_large_binary();

    printf("All tests passed.\n");

    return 0;
}
