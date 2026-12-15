#define _POSIX_C_SOURCE 200809L
#include "tr_argon2id.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void hex_encode(const uint8_t *in, size_t len, char *out) {
    static const char h[] = "0123456789abcdef";
    for (size_t i = 0; i < len; ++i) {
        out[i * 2] = h[(in[i] >> 4) & 0xf];
        out[i * 2 + 1] = h[in[i] & 0xf];
    }
    out[len * 2] = '\0';
}

static void test_rfc9106_vector(void) {
    uint8_t pwd[32];
    uint8_t salt[16];
    uint8_t secret[8];
    uint8_t ad[12];
    memset(pwd, 0x01, sizeof(pwd));
    memset(salt, 0x02, sizeof(salt));
    memset(secret, 0x03, sizeof(secret));
    memset(ad, 0x04, sizeof(ad));

    uint8_t tag[32] = {0};
    CHECK(tr_argon2id_raw(pwd, sizeof(pwd), salt, sizeof(salt),
                          secret, sizeof(secret), ad, sizeof(ad),
                          3, 32, 4, tag, sizeof(tag)));
    char hex[65];
    hex_encode(tag, sizeof(tag), hex);
    const char *expected =
        "0d640df58d78766c08c037a34a8b53c9d01ef0452d75b65eb52520e96b01e659";
    if (strcmp(hex, expected) != 0) {
        fprintf(stderr, "RFC 9106 vector mismatch!\n got: %s\n exp: %s\n", hex, expected);
        exit(1);
    }
}

static void test_openssl_cross_vector(void) {
    const char *pwd = "password";
    const char *salt = "somesalt";
    uint8_t tag[32] = {0};
    CHECK(tr_argon2id_raw((const uint8_t *)pwd, strlen(pwd),
                          (const uint8_t *)salt, strlen(salt),
                          NULL, 0, NULL, 0,
                          3, 32, 4, tag, sizeof(tag)));
    char hex[65];
    hex_encode(tag, sizeof(tag), hex);
    const char *expected =
        "bb0cc80a3e671149526915418c6eefe761bb19d5d2d567a017703e0cea6ab05c";
    if (strcmp(hex, expected) != 0) {
        fprintf(stderr, "OpenSSL cross vector mismatch!\n got: %s\n exp: %s\n", hex, expected);
        exit(1);
    }
}

static void test_phc_hash_and_verify(void) {
    char encoded[TR_ARGON2ID_ENCODED_MAX] = {0};
    /* Too short rejected */
    CHECK(!tr_argon2id_hash_password("short", 5, encoded, sizeof(encoded)));

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    CHECK(tr_argon2id_hash_password("correct horse battery staple", 28, encoded, sizeof(encoded)));
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = (double)(t1.tv_sec - t0.tv_sec) * 1000.0 +
                (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
    printf("Argon2id (64 MiB, t=3, p=1) hashed in %.1f ms: %s\n", ms, encoded);

    CHECK(strncmp(encoded, "$argon2id$v=19$m=65536,t=3,p=1$", 31) == 0);
    CHECK(tr_argon2id_is_valid_encoded(encoded));
    CHECK(tr_argon2id_verify(encoded, "correct horse battery staple", 28));
    CHECK(!tr_argon2id_verify(encoded, "correct horse battery staplE", 28));
    CHECK(!tr_argon2id_verify(encoded, "correct horse battery staple ", 29));
    CHECK(!tr_argon2id_verify(encoded, "", 0));

    /* Malformed PHC strings rejected */
    CHECK(!tr_argon2id_is_valid_encoded(""));
    CHECK(!tr_argon2id_is_valid_encoded("$argon2i$v=19$m=65536,t=3,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));
    CHECK(!tr_argon2id_is_valid_encoded("$argon2id$v=19$m=9999999,t=3,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));
    CHECK(!tr_argon2id_verify("$argon2id$v=19$m=65536,t=99,p=1$AAAAAAAAAAAAAAAAAAAAAA$AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", "abcdef", 6));

    /* Two hashes of same password use different random salts */
    char encoded2[TR_ARGON2ID_ENCODED_MAX] = {0};
    CHECK(tr_argon2id_hash_password("correct horse battery staple", 28, encoded2, sizeof(encoded2)));
    CHECK(strcmp(encoded, encoded2) != 0);
    CHECK(tr_argon2id_verify(encoded2, "correct horse battery staple", 28));
}

static void test_session_cookie_derivation(void) {
    char c1[65] = {0}, c2[65] = {0}, c3[65] = {0}, c4[65] = {0};
    CHECK(tr_auth_derive_session_cookie("abcdef0123456789abcdef0123456789", "", c1, sizeof(c1)));
    CHECK(strcmp(c1, "abcdef0123456789abcdef0123456789") == 0);

    CHECK(tr_auth_derive_session_cookie("abcdef0123456789abcdef0123456789", "$argon2id$v=19$m=65536,t=3,p=1$salt1$tag1", c2, sizeof(c2)));
    CHECK(strlen(c2) == 32);
    CHECK(strcmp(c2, c1) != 0);

    /* Changing password hash changes cookie */
    CHECK(tr_auth_derive_session_cookie("abcdef0123456789abcdef0123456789", "$argon2id$v=19$m=65536,t=3,p=1$salt2$tag2", c3, sizeof(c3)));
    CHECK(strcmp(c2, c3) != 0);

    /* Changing token changes cookie */
    CHECK(tr_auth_derive_session_cookie("00000000000000000000000000000000", "$argon2id$v=19$m=65536,t=3,p=1$salt1$tag1", c4, sizeof(c4)));
    CHECK(strcmp(c2, c4) != 0);
}

int main(void) {
    test_rfc9106_vector();
    test_openssl_cross_vector();
    test_phc_hash_and_verify();
    test_session_cookie_derivation();
    printf("test_argon2id: ALL PASSED\n");
    return 0;
}
