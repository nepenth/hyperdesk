#if !defined(__APPLE__) && !defined(_GNU_SOURCE) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "tr_argon2id.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <stdlib.h> /* arc4random_buf */
#elif defined(__linux__)
#include <sys/random.h>
#endif

/* =========================================================================
 * Utilities: constant-time compare, secure zero, little-endian helpers
 * ========================================================================= */

void tr_argon2id_secure_zero(void *ptr, size_t len) {
    if (!ptr || len == 0) return;
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0;
    }
}

static bool ct_equal(const uint8_t *a, const uint8_t *b, size_t len) {
    volatile uint8_t diff = 0;
    for (size_t i = 0; i < len; ++i) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0;
}

static inline uint32_t load32_le(const uint8_t *p) {
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline void store32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static inline uint64_t load64_le(const uint8_t *p) {
    return ((uint64_t)p[0]) |
           ((uint64_t)p[1] << 8) |
           ((uint64_t)p[2] << 16) |
           ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) |
           ((uint64_t)p[5] << 40) |
           ((uint64_t)p[6] << 48) |
           ((uint64_t)p[7] << 56);
}

static inline void store64_le(uint8_t *p, uint64_t v) {
    p[0] = (uint8_t)(v & 0xffULL);
    p[1] = (uint8_t)((v >> 8) & 0xffULL);
    p[2] = (uint8_t)((v >> 16) & 0xffULL);
    p[3] = (uint8_t)((v >> 24) & 0xffULL);
    p[4] = (uint8_t)((v >> 32) & 0xffULL);
    p[5] = (uint8_t)((v >> 40) & 0xffULL);
    p[6] = (uint8_t)((v >> 48) & 0xffULL);
    p[7] = (uint8_t)((v >> 56) & 0xffULL);
}

static inline uint64_t rotr64(uint64_t x, unsigned n) {
    return (x >> n) | (x << (64U - n));
}

static bool csprng_fill(uint8_t *buf, size_t len) {
    if (!buf || len == 0) return false;
#if defined(__APPLE__)
    arc4random_buf(buf, len);
    return true;
#else
    size_t got = 0;
#if defined(__linux__)
    while (got < len) {
        ssize_t r = getrandom(buf + got, len - got, 0);
        if (r > 0) {
            got += (size_t)r;
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        break;
    }
    if (got == len) return true;
#endif
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    while (got < len) {
        ssize_t r = read(fd, buf + got, len - got);
        if (r > 0) {
            got += (size_t)r;
        } else if (r < 0 && errno == EINTR) {
            continue;
        } else {
            close(fd);
            return false;
        }
    }
    close(fd);
    return true;
#endif
}

/* =========================================================================
 * RFC 7693 BLAKE2b (unkeyed, 1..64 byte digest)
 * ========================================================================= */

static const uint64_t BLAKE2B_IV[8] = {
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL,
    0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
    0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL
};

static const uint8_t BLAKE2B_SIGMA[12][16] = {
    {  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15 },
    { 14, 10,  4,  8,  9, 15, 13,  6,  1, 12,  0,  2, 11,  7,  5,  3 },
    { 11,  8, 12,  0,  5,  2, 15, 13, 10, 14,  3,  6,  7,  1,  9,  4 },
    {  7,  9,  3,  1, 13, 12, 11, 14,  2,  6,  5, 10,  4,  0, 15,  8 },
    {  9,  0,  5,  7,  2,  4, 10, 15, 14,  1, 11, 12,  6,  8,  3, 13 },
    {  2, 12,  6, 10,  0, 11,  8,  3,  4, 13,  7,  5, 15, 14,  1,  9 },
    { 12,  5,  1, 15, 14, 13,  4, 10,  0,  7,  6,  3,  9,  2,  8, 11 },
    { 13, 11,  7, 14, 12,  1,  3,  9,  5,  0, 15,  4,  8,  6,  2, 10 },
    {  6, 15, 14,  9, 11,  3,  0,  8, 12,  2, 13,  7,  1,  4, 10,  5 },
    { 10,  2,  8,  4,  7,  6,  1,  5, 15, 11,  9, 14,  3, 12, 13,  0 },
    {  0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15 },
    { 14, 10,  4,  8,  9, 15, 13,  6,  1, 12,  0,  2, 11,  7,  5,  3 }
};

typedef struct {
    uint64_t h[8];
    uint64_t t[2];
    uint8_t buf[128];
    size_t buflen;
    size_t outlen;
} blake2b_ctx_t;

#define B2B_G(v, a, b, c, d, x, y) do { \
    v[a] = v[a] + v[b] + (x); \
    v[d] = rotr64(v[d] ^ v[a], 32); \
    v[c] = v[c] + v[d]; \
    v[b] = rotr64(v[b] ^ v[c], 24); \
    v[a] = v[a] + v[b] + (y); \
    v[d] = rotr64(v[d] ^ v[a], 16); \
    v[c] = v[c] + v[d]; \
    v[b] = rotr64(v[b] ^ v[c], 63); \
} while (0)

static void blake2b_compress(blake2b_ctx_t *ctx, const uint8_t block[128], bool last) {
    uint64_t m[16];
    uint64_t v[16];
    for (int i = 0; i < 16; ++i) {
        m[i] = load64_le(block + i * 8);
    }
    for (int i = 0; i < 8; ++i) {
        v[i] = ctx->h[i];
        v[i + 8] = BLAKE2B_IV[i];
    }
    v[12] ^= ctx->t[0];
    v[13] ^= ctx->t[1];
    if (last) {
        v[14] = ~v[14];
    }
    for (int r = 0; r < 12; ++r) {
        const uint8_t *s = BLAKE2B_SIGMA[r];
        B2B_G(v, 0, 4,  8, 12, m[s[ 0]], m[s[ 1]]);
        B2B_G(v, 1, 5,  9, 13, m[s[ 2]], m[s[ 3]]);
        B2B_G(v, 2, 6, 10, 14, m[s[ 4]], m[s[ 5]]);
        B2B_G(v, 3, 7, 11, 15, m[s[ 6]], m[s[ 7]]);
        B2B_G(v, 0, 5, 10, 15, m[s[ 8]], m[s[ 9]]);
        B2B_G(v, 1, 6, 11, 12, m[s[10]], m[s[11]]);
        B2B_G(v, 2, 7,  8, 13, m[s[12]], m[s[13]]);
        B2B_G(v, 3, 4,  9, 14, m[s[14]], m[s[15]]);
    }
    for (int i = 0; i < 8; ++i) {
        ctx->h[i] ^= v[i] ^ v[i + 8];
    }
}

static void blake2b_init(blake2b_ctx_t *ctx, size_t outlen) {
    memset(ctx, 0, sizeof(*ctx));
    for (int i = 0; i < 8; ++i) {
        ctx->h[i] = BLAKE2B_IV[i];
    }
    ctx->h[0] ^= 0x01010000ULL ^ (uint64_t)outlen;
    ctx->outlen = outlen;
}

static void blake2b_update(blake2b_ctx_t *ctx, const uint8_t *data, size_t len) {
    if (!data || len == 0) return;
    while (len > 0) {
        if (ctx->buflen == 128) {
            ctx->t[0] += 128;
            if (ctx->t[0] < 128) ctx->t[1]++;
            blake2b_compress(ctx, ctx->buf, false);
            ctx->buflen = 0;
        }
        size_t take = 128 - ctx->buflen;
        if (take > len) take = len;
        memcpy(ctx->buf + ctx->buflen, data, take);
        ctx->buflen += take;
        data += take;
        len -= take;
    }
}

static void blake2b_update_u32(blake2b_ctx_t *ctx, uint32_t v) {
    uint8_t b[4];
    store32_le(b, v);
    blake2b_update(ctx, b, 4);
}

static void blake2b_final(blake2b_ctx_t *ctx, uint8_t *out) {
    ctx->t[0] += ctx->buflen;
    if (ctx->t[0] < ctx->buflen) ctx->t[1]++;
    if (ctx->buflen < 128) {
        memset(ctx->buf + ctx->buflen, 0, 128 - ctx->buflen);
    }
    blake2b_compress(ctx, ctx->buf, true);
    uint8_t full[64];
    for (int i = 0; i < 8; ++i) {
        store64_le(full + i * 8, ctx->h[i]);
    }
    memcpy(out, full, ctx->outlen);
    tr_argon2id_secure_zero(full, sizeof(full));
    tr_argon2id_secure_zero(ctx, sizeof(*ctx));
}

/* RFC 9106 Section 3.3 variable-length hash H' */
static void blake2b_long(uint8_t *out, size_t outlen, const uint8_t *in, size_t inlen) {
    uint8_t len_le[4];
    store32_le(len_le, (uint32_t)outlen);

    if (outlen <= 64) {
        blake2b_ctx_t ctx;
        blake2b_init(&ctx, outlen);
        blake2b_update(&ctx, len_le, 4);
        blake2b_update(&ctx, in, inlen);
        blake2b_final(&ctx, out);
        return;
    }

    uint8_t v[64];
    blake2b_ctx_t ctx;
    blake2b_init(&ctx, 64);
    blake2b_update(&ctx, len_le, 4);
    blake2b_update(&ctx, in, inlen);
    blake2b_final(&ctx, v);

    memcpy(out, v, 32);
    out += 32;
    size_t rem = outlen - 32;

    while (rem > 64) {
        blake2b_init(&ctx, 64);
        blake2b_update(&ctx, v, 64);
        blake2b_final(&ctx, v);
        memcpy(out, v, 32);
        out += 32;
        rem -= 32;
    }

    blake2b_init(&ctx, rem);
    blake2b_update(&ctx, v, 64);
    blake2b_final(&ctx, out);
    tr_argon2id_secure_zero(v, sizeof(v));
}

/* =========================================================================
 * RFC 9106 Argon2id (version 0x13, type 2)
 * ========================================================================= */

#define ARGON2_SYNC_POINTS   4U
#define ARGON2_VERSION       0x13U
#define ARGON2_TYPE_ID       2U
#define ARGON2_QWORDS_BLOCK  128U

typedef struct {
    uint64_t v[ARGON2_QWORDS_BLOCK];
} argon2_block_t;

static inline uint64_t f_bla_mka(uint64_t x, uint64_t y) {
    uint64_t m = (uint64_t)(uint32_t)x * (uint64_t)(uint32_t)y;
    return x + y + 2ULL * m;
}

#define ARGON2_G(a, b, c, d) do { \
    a = f_bla_mka(a, b); \
    d = rotr64(d ^ a, 32); \
    c = f_bla_mka(c, d); \
    b = rotr64(b ^ c, 24); \
    a = f_bla_mka(a, b); \
    d = rotr64(d ^ a, 16); \
    c = f_bla_mka(c, d); \
    b = rotr64(b ^ c, 63); \
} while (0)

#define ARGON2_ROUND(v0, v1, v2, v3, v4, v5, v6, v7, v8, v9, v10, v11, v12, v13, v14, v15) do { \
    ARGON2_G(v0, v4,  v8, v12); \
    ARGON2_G(v1, v5,  v9, v13); \
    ARGON2_G(v2, v6, v10, v14); \
    ARGON2_G(v3, v7, v11, v15); \
    ARGON2_G(v0, v5, v10, v15); \
    ARGON2_G(v1, v6, v11, v12); \
    ARGON2_G(v2, v7,  v8, v13); \
    ARGON2_G(v3, v4,  v9, v14); \
} while (0)

static void fill_block(const argon2_block_t *prev, const argon2_block_t *ref,
                       argon2_block_t *next, bool with_xor) {
    argon2_block_t r, z;
    for (unsigned i = 0; i < ARGON2_QWORDS_BLOCK; ++i) {
        r.v[i] = ref->v[i] ^ prev->v[i];
    }
    z = r;

    /* Apply P row-wise on 8x16 matrix */
    for (unsigned i = 0; i < 8; ++i) {
        uint64_t *row = &z.v[16U * i];
        ARGON2_ROUND(row[0], row[1], row[2], row[3], row[4], row[5], row[6], row[7],
                     row[8], row[9], row[10], row[11], row[12], row[13], row[14], row[15]);
    }
    /* Apply P column-wise on 8x16 matrix (groups of 2 qwords) */
    for (unsigned i = 0; i < 8; ++i) {
        unsigned c = 2U * i;
        ARGON2_ROUND(
            z.v[c + 0],   z.v[c + 1],   z.v[c + 16],  z.v[c + 17],
            z.v[c + 32],  z.v[c + 33],  z.v[c + 48],  z.v[c + 49],
            z.v[c + 64],  z.v[c + 65],  z.v[c + 80],  z.v[c + 81],
            z.v[c + 96],  z.v[c + 97],  z.v[c + 112], z.v[c + 113]);
    }

    if (with_xor) {
        for (unsigned i = 0; i < ARGON2_QWORDS_BLOCK; ++i) {
            next->v[i] ^= r.v[i] ^ z.v[i];
        }
    } else {
        for (unsigned i = 0; i < ARGON2_QWORDS_BLOCK; ++i) {
            next->v[i] = r.v[i] ^ z.v[i];
        }
    }
}

static void next_addresses(argon2_block_t *addr_block, argon2_block_t *input_block,
                           const argon2_block_t *zero_block) {
    input_block->v[6]++;
    fill_block(zero_block, input_block, addr_block, false);
    fill_block(zero_block, addr_block, addr_block, false);
}

static uint32_t index_alpha(uint32_t pass, uint32_t slice, uint32_t index,
                            uint32_t lane_length, uint32_t segment_length,
                            uint32_t pseudo_rand, bool same_lane) {
    uint32_t reference_area_size;
    if (pass == 0) {
        if (slice == 0) {
            reference_area_size = index - 1U;
        } else if (same_lane) {
            reference_area_size = slice * segment_length + index - 1U;
        } else {
            reference_area_size = slice * segment_length - ((index == 0) ? 1U : 0U);
        }
    } else {
        if (same_lane) {
            reference_area_size = lane_length - segment_length + index - 1U;
        } else {
            reference_area_size = lane_length - segment_length - ((index == 0) ? 1U : 0U);
        }
    }

    uint64_t rel = pseudo_rand;
    rel = (rel * rel) >> 32;
    rel = (uint64_t)reference_area_size - 1ULL - (((uint64_t)reference_area_size * rel) >> 32);

    uint32_t start_pos = 0;
    if (pass != 0) {
        start_pos = (slice == ARGON2_SYNC_POINTS - 1U) ? 0U : (slice + 1U) * segment_length;
    }
    return (uint32_t)(((uint64_t)start_pos + rel) % (uint64_t)lane_length);
}

static void load_block_le(argon2_block_t *blk, const uint8_t bytes[1024]) {
    for (unsigned i = 0; i < ARGON2_QWORDS_BLOCK; ++i) {
        blk->v[i] = load64_le(bytes + i * 8U);
    }
}

static void store_block_le(uint8_t bytes[1024], const argon2_block_t *blk) {
    for (unsigned i = 0; i < ARGON2_QWORDS_BLOCK; ++i) {
        store64_le(bytes + i * 8U, blk->v[i]);
    }
}

bool tr_argon2id_raw(
    const uint8_t *pwd, size_t pwd_len,
    const uint8_t *salt, size_t salt_len,
    const uint8_t *secret, size_t secret_len,
    const uint8_t *ad, size_t ad_len,
    uint32_t t_cost, uint32_t m_cost_kib, uint32_t lanes,
    uint8_t *out_tag, size_t tag_len) {
    if (!out_tag || tag_len < 4 || tag_len > 1024) return false;
    if (lanes == 0 || lanes > 64 || t_cost == 0) return false;
    if (!salt || salt_len < 8 || salt_len > 1024) return false;
    if (!pwd && pwd_len > 0) return false;
    if (m_cost_kib < 8U * lanes) return false;
    if (m_cost_kib > 262144U) return false; /* 256 MiB safety cap */

    uint32_t segment_length = m_cost_kib / (lanes * ARGON2_SYNC_POINTS);
    if (segment_length < 2U) segment_length = 2U;
    uint32_t lane_length = segment_length * ARGON2_SYNC_POINTS;
    uint32_t memory_blocks = lane_length * lanes;

    /* 1. Initial hash H0 (64 bytes) */
    uint8_t h0[64];
    blake2b_ctx_t ctx;
    blake2b_init(&ctx, 64);
    blake2b_update_u32(&ctx, lanes);
    blake2b_update_u32(&ctx, (uint32_t)tag_len);
    blake2b_update_u32(&ctx, m_cost_kib);
    blake2b_update_u32(&ctx, t_cost);
    blake2b_update_u32(&ctx, ARGON2_VERSION);
    blake2b_update_u32(&ctx, ARGON2_TYPE_ID);
    blake2b_update_u32(&ctx, (uint32_t)pwd_len);
    if (pwd_len > 0) blake2b_update(&ctx, pwd, pwd_len);
    blake2b_update_u32(&ctx, (uint32_t)salt_len);
    blake2b_update(&ctx, salt, salt_len);
    blake2b_update_u32(&ctx, (uint32_t)secret_len);
    if (secret && secret_len > 0) blake2b_update(&ctx, secret, secret_len);
    blake2b_update_u32(&ctx, (uint32_t)ad_len);
    if (ad && ad_len > 0) blake2b_update(&ctx, ad, ad_len);
    blake2b_final(&ctx, h0);

    argon2_block_t *mem = (argon2_block_t *)calloc(memory_blocks, sizeof(argon2_block_t));
    if (!mem) {
        tr_argon2id_secure_zero(h0, sizeof(h0));
        return false;
    }

    /* 2. Fill first two blocks of each lane */
    uint8_t blockhash[72];
    uint8_t raw_blk[1024];
    memcpy(blockhash, h0, 64);
    for (uint32_t l = 0; l < lanes; ++l) {
        store32_le(blockhash + 68, l);
        store32_le(blockhash + 64, 0);
        blake2b_long(raw_blk, sizeof(raw_blk), blockhash, sizeof(blockhash));
        load_block_le(&mem[l * lane_length + 0], raw_blk);

        store32_le(blockhash + 64, 1);
        blake2b_long(raw_blk, sizeof(raw_blk), blockhash, sizeof(blockhash));
        load_block_le(&mem[l * lane_length + 1], raw_blk);
    }
    tr_argon2id_secure_zero(h0, sizeof(h0));
    tr_argon2id_secure_zero(blockhash, sizeof(blockhash));

    /* 3. Iterate passes, slices, lanes, and indices */
    argon2_block_t zero_block;
    memset(&zero_block, 0, sizeof(zero_block));
    argon2_block_t addr_block, input_block;

    for (uint32_t pass = 0; pass < t_cost; ++pass) {
        for (uint32_t slice = 0; slice < ARGON2_SYNC_POINTS; ++slice) {
            bool data_independent = (pass == 0 && slice < ARGON2_SYNC_POINTS / 2U);
            for (uint32_t lane = 0; lane < lanes; ++lane) {
                uint32_t starting_index = (pass == 0 && slice == 0) ? 2U : 0U;
                if (data_independent) {
                    memset(&input_block, 0, sizeof(input_block));
                    input_block.v[0] = pass;
                    input_block.v[1] = lane;
                    input_block.v[2] = slice;
                    input_block.v[3] = memory_blocks;
                    input_block.v[4] = t_cost;
                    input_block.v[5] = ARGON2_TYPE_ID;
                    if (pass == 0 && slice == 0) {
                        next_addresses(&addr_block, &input_block, &zero_block);
                    }
                }

                uint32_t curr_offset = lane * lane_length + slice * segment_length + starting_index;
                uint32_t prev_offset = (curr_offset % lane_length == 0)
                                       ? (curr_offset + lane_length - 1U)
                                       : (curr_offset - 1U);

                for (uint32_t i = starting_index; i < segment_length; ++i, ++curr_offset, ++prev_offset) {
                    if (curr_offset % lane_length == 1U) {
                        prev_offset = curr_offset - 1U;
                    }
                    uint64_t pseudo_rand;
                    if (data_independent) {
                        if (i % ARGON2_QWORDS_BLOCK == 0) {
                            next_addresses(&addr_block, &input_block, &zero_block);
                        }
                        pseudo_rand = addr_block.v[i % ARGON2_QWORDS_BLOCK];
                    } else {
                        pseudo_rand = mem[prev_offset].v[0];
                    }

                    uint32_t ref_lane = (uint32_t)((pseudo_rand >> 32) % lanes);
                    if (pass == 0 && slice == 0) {
                        ref_lane = lane;
                    }
                    uint32_t ref_index = index_alpha(
                        pass, slice, i, lane_length, segment_length,
                        (uint32_t)(pseudo_rand & 0xffffffffULL),
                        ref_lane == lane);

                    argon2_block_t *ref_block = &mem[ref_lane * lane_length + ref_index];
                    argon2_block_t *curr_block = &mem[curr_offset];
                    fill_block(&mem[prev_offset], ref_block, curr_block, pass != 0);
                }
            }
        }
    }

    /* 4. Final XOR across last block of every lane, then H'(C) */
    argon2_block_t final_block = mem[lane_length - 1U];
    for (uint32_t l = 1; l < lanes; ++l) {
        const argon2_block_t *last = &mem[l * lane_length + (lane_length - 1U)];
        for (unsigned i = 0; i < ARGON2_QWORDS_BLOCK; ++i) {
            final_block.v[i] ^= last->v[i];
        }
    }
    store_block_le(raw_blk, &final_block);
    blake2b_long(out_tag, tag_len, raw_blk, sizeof(raw_blk));

    tr_argon2id_secure_zero(mem, (size_t)memory_blocks * sizeof(argon2_block_t));
    free(mem);
    tr_argon2id_secure_zero(&final_block, sizeof(final_block));
    tr_argon2id_secure_zero(&addr_block, sizeof(addr_block));
    tr_argon2id_secure_zero(&input_block, sizeof(input_block));
    tr_argon2id_secure_zero(raw_blk, sizeof(raw_blk));
    return true;
}

/* =========================================================================
 * PHC string encoding / decoding (RFC 9106 / standard Base64 without '=')
 * ========================================================================= */

static const char B64_ENC[65] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t b64_encode_nopad(const uint8_t *in, size_t in_len, char *out, size_t out_cap) {
    size_t needed = ((in_len * 4U) + 2U) / 3U;
    if (!out || out_cap <= needed) return 0;
    size_t o = 0;
    for (size_t i = 0; i < in_len; i += 3) {
        uint32_t v = ((uint32_t)in[i]) << 16;
        size_t rem = in_len - i;
        if (rem > 1) v |= ((uint32_t)in[i + 1]) << 8;
        if (rem > 2) v |= (uint32_t)in[i + 2];
        out[o++] = B64_ENC[(v >> 18) & 0x3fU];
        out[o++] = B64_ENC[(v >> 12) & 0x3fU];
        if (rem > 1) out[o++] = B64_ENC[(v >> 6) & 0x3fU];
        if (rem > 2) out[o++] = B64_ENC[v & 0x3fU];
    }
    out[o] = '\0';
    return o;
}

static int b64_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static bool b64_decode_nopad(const char *in, size_t in_len,
                             uint8_t *out, size_t out_cap, size_t *out_len) {
    if (!in || !out || !out_len || in_len == 0) return false;
    if (in_len % 4U == 1U) return false;
    size_t o = 0;
    size_t i = 0;
    while (i < in_len) {
        int a = b64_val((unsigned char)in[i++]);
        int b = b64_val((unsigned char)in[i++]);
        if (a < 0 || b < 0) return false;
        if (o >= out_cap) return false;
        out[o++] = (uint8_t)((a << 2) | (b >> 4));
        if (i < in_len) {
            int c = b64_val((unsigned char)in[i++]);
            if (c < 0) return false;
            if (o >= out_cap) return false;
            out[o++] = (uint8_t)(((b & 0x0f) << 4) | (c >> 2));
            if (i < in_len) {
                int d = b64_val((unsigned char)in[i++]);
                if (d < 0) return false;
                if (o >= out_cap) return false;
                out[o++] = (uint8_t)(((c & 0x03) << 6) | d);
            } else if ((c & 0x03) != 0) {
                return false;
            }
        } else if ((b & 0x0f) != 0) {
            return false;
        }
    }
    *out_len = o;
    return true;
}

static bool parse_u32_range(const char *s, size_t len, uint32_t min_v, uint32_t max_v, uint32_t *out) {
    if (!s || len == 0 || len > 10) return false;
    uint64_t v = 0;
    for (size_t i = 0; i < len; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10ULL + (uint64_t)(s[i] - '0');
        if (v > max_v) return false;
    }
    if (v < min_v) return false;
    *out = (uint32_t)v;
    return true;
}

typedef struct {
    uint32_t m_cost;
    uint32_t t_cost;
    uint32_t lanes;
    uint8_t salt[64];
    size_t salt_len;
    uint8_t tag[64];
    size_t tag_len;
} parsed_phc_t;

static bool parse_phc(const char *encoded, parsed_phc_t *out) {
    if (!encoded || !out) return false;
    memset(out, 0, sizeof(*out));
    const char *prefix = "$argon2id$v=19$";
    size_t plen = strlen(prefix);
    if (strncmp(encoded, prefix, plen) != 0) return false;

    const char *p = encoded + plen;
    const char *d1 = strchr(p, '$');
    if (!d1) return false;
    const char *d2 = strchr(d1 + 1, '$');
    if (!d2 || strchr(d2 + 1, '$') != NULL) return false;

    /* Parse params: m=<m>,t=<t>,p=<p> */
    const char *params = p;
    size_t params_len = (size_t)(d1 - p);
    if (params_len < 11 || params_len > 48) return false;
    char pbuf[64];
    memcpy(pbuf, params, params_len);
    pbuf[params_len] = '\0';

    char *c1 = strchr(pbuf, ',');
    if (!c1) return false;
    char *c2 = strchr(c1 + 1, ',');
    if (!c2 || strchr(c2 + 1, ',') != NULL) return false;
    if (strncmp(pbuf, "m=", 2) != 0 || strncmp(c1 + 1, "t=", 2) != 0 || strncmp(c2 + 1, "p=", 2) != 0) {
        return false;
    }

    if (!parse_u32_range(pbuf + 2, (size_t)(c1 - (pbuf + 2)), 8U, 262144U, &out->m_cost)) return false;
    if (!parse_u32_range(c1 + 3, (size_t)(c2 - (c1 + 3)), 1U, 16U, &out->t_cost)) return false;
    if (!parse_u32_range(c2 + 3, strlen(c2 + 3), 1U, 8U, &out->lanes)) return false;
    if (out->m_cost < 8U * out->lanes) return false;

    if (!b64_decode_nopad(d1 + 1, (size_t)(d2 - (d1 + 1)),
                          out->salt, sizeof(out->salt), &out->salt_len)) {
        return false;
    }
    if (out->salt_len < 8 || out->salt_len > 64) return false;

    if (!b64_decode_nopad(d2 + 1, strlen(d2 + 1),
                          out->tag, sizeof(out->tag), &out->tag_len)) {
        return false;
    }
    if (out->tag_len < 16 || out->tag_len > 64) return false;
    return true;
}

bool tr_argon2id_is_valid_encoded(const char *encoded_hash) {
    parsed_phc_t parsed;
    bool ok = parse_phc(encoded_hash, &parsed);
    tr_argon2id_secure_zero(&parsed, sizeof(parsed));
    return ok;
}

bool tr_argon2id_hash_with_salt(
    const char *password, size_t password_len,
    const uint8_t *salt, size_t salt_len,
    uint32_t t_cost, uint32_t m_cost_kib, uint32_t lanes,
    char *encoded_out, size_t encoded_cap) {
    if (!password || !salt || !encoded_out || encoded_cap < 96) return false;
    if (password_len == 0 || password_len > TR_PASSWORD_MAX_LEN) return false;
    if (salt_len < 8 || salt_len > 64) return false;

    uint8_t tag[TR_ARGON2ID_TAG_LEN];
    if (!tr_argon2id_raw((const uint8_t *)password, password_len,
                         salt, salt_len,
                         NULL, 0, NULL, 0,
                         t_cost, m_cost_kib, lanes,
                         tag, sizeof(tag))) {
        return false;
    }

    char salt_b64[96];
    char tag_b64[96];
    if (b64_encode_nopad(salt, salt_len, salt_b64, sizeof(salt_b64)) == 0 ||
        b64_encode_nopad(tag, sizeof(tag), tag_b64, sizeof(tag_b64)) == 0) {
        tr_argon2id_secure_zero(tag, sizeof(tag));
        return false;
    }
    tr_argon2id_secure_zero(tag, sizeof(tag));

    int n = snprintf(encoded_out, encoded_cap, "$argon2id$v=19$m=%u,t=%u,p=%u$%s$%s",
                     m_cost_kib, t_cost, lanes, salt_b64, tag_b64);
    tr_argon2id_secure_zero(tag_b64, sizeof(tag_b64));
    if (n <= 0 || (size_t)n >= encoded_cap) {
        encoded_out[0] = '\0';
        return false;
    }
    return true;
}

bool tr_argon2id_hash_password(
    const char *password, size_t password_len,
    char *encoded_out, size_t encoded_cap) {
    if (!password || password_len < TR_PASSWORD_MIN_LEN || password_len > TR_PASSWORD_MAX_LEN) {
        return false;
    }
    uint8_t salt[TR_ARGON2ID_SALT_LEN];
    if (!csprng_fill(salt, sizeof(salt))) return false;
    bool ok = tr_argon2id_hash_with_salt(
        password, password_len,
        salt, sizeof(salt),
        TR_ARGON2ID_DEFAULT_T_COST,
        TR_ARGON2ID_DEFAULT_M_COST,
        TR_ARGON2ID_DEFAULT_LANES,
        encoded_out, encoded_cap);
    tr_argon2id_secure_zero(salt, sizeof(salt));
    return ok;
}

bool tr_argon2id_verify(
    const char *encoded_hash,
    const char *password, size_t password_len) {
    if (!encoded_hash || !password || password_len == 0 || password_len > TR_PASSWORD_MAX_LEN) {
        return false;
    }
    parsed_phc_t parsed;
    if (!parse_phc(encoded_hash, &parsed)) return false;

    uint8_t derived[64];
    bool ok = tr_argon2id_raw(
        (const uint8_t *)password, password_len,
        parsed.salt, parsed.salt_len,
        NULL, 0, NULL, 0,
        parsed.t_cost, parsed.m_cost, parsed.lanes,
        derived, parsed.tag_len);
    bool match = ok && ct_equal(derived, parsed.tag, parsed.tag_len);
    tr_argon2id_secure_zero(derived, sizeof(derived));
    tr_argon2id_secure_zero(&parsed, sizeof(parsed));
    return match;
}

/* =========================================================================
 * Session cookie derivation (BLAKE2b-128 domain-separated over token + hash)
 * ========================================================================= */

bool tr_auth_derive_session_cookie(
    const char *token,
    const char *password_hash,
    char *out_cookie,
    size_t out_cap) {
    if (!token || !token[0] || !out_cookie || out_cap < 33) return false;
    if (!password_hash || !password_hash[0]) {
        size_t tlen = strlen(token);
        if (tlen >= out_cap) return false;
        memcpy(out_cookie, token, tlen + 1);
        return true;
    }

    static const char domain[] = "hyperdesk-session-v1";
    size_t tlen = strlen(token);
    size_t hlen = strlen(password_hash);
    uint8_t digest[16];
    blake2b_ctx_t ctx;
    blake2b_init(&ctx, sizeof(digest));
    blake2b_update(&ctx, (const uint8_t *)domain, sizeof(domain));
    blake2b_update_u32(&ctx, (uint32_t)tlen);
    blake2b_update(&ctx, (const uint8_t *)token, tlen);
    blake2b_update_u32(&ctx, (uint32_t)hlen);
    blake2b_update(&ctx, (const uint8_t *)password_hash, hlen);
    blake2b_final(&ctx, digest);

    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(digest); ++i) {
        out_cookie[i * 2] = hex[(digest[i] >> 4) & 0x0f];
        out_cookie[i * 2 + 1] = hex[digest[i] & 0x0f];
    }
    out_cookie[sizeof(digest) * 2] = '\0';
    tr_argon2id_secure_zero(digest, sizeof(digest));
    return true;
}
