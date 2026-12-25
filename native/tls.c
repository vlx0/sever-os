#include "platform.h"
#include "tls_ca.h"

/* TLS 1.2 client with RSA key exchange and AES-128-GCM-SHA256, written for
   Sever: SHA-256, HMAC, the TLS PRF, AES-128-GCM, RSA public operations and
   a minimal X.509 path check against the built-in test root. */

/* ---------- SHA-256 ---------- */

struct sha256 {
    uint32_t h[8];
    uint64_t bytes;
    uint8_t buffer[64];
    unsigned used;
};

static const uint32_t sha256_k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(struct sha256 *c, const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | p[i * 4 + 3];
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3];
    uint32_t e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + s1 + ch + sha256_k[i] + w[i];
        uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & cc) ^ (b & cc);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

static void sha256_init(struct sha256 *c) {
    c->h[0] = 0x6a09e667; c->h[1] = 0xbb67ae85; c->h[2] = 0x3c6ef372; c->h[3] = 0xa54ff53a;
    c->h[4] = 0x510e527f; c->h[5] = 0x9b05688c; c->h[6] = 0x1f83d9ab; c->h[7] = 0x5be0cd19;
    c->bytes = 0;
    c->used = 0;
}

static void sha256_update(struct sha256 *c, const uint8_t *data, size_t length) {
    c->bytes += length;
    while (length) {
        unsigned room = 64 - c->used;
        unsigned take = length < room ? (unsigned)length : room;
        for (unsigned i = 0; i < take; ++i) c->buffer[c->used + i] = data[i];
        c->used += take;
        data += take;
        length -= take;
        if (c->used == 64) { sha256_block(c, c->buffer); c->used = 0; }
    }
}

static void sha256_final(struct sha256 *c, uint8_t out[32]) {
    uint64_t bits = c->bytes * 8;
    uint8_t pad = 0x80;
    sha256_update(c, &pad, 1);
    uint8_t zero = 0;
    while (c->used != 56) sha256_update(c, &zero, 1);
    uint8_t length[8];
    for (int i = 0; i < 8; ++i) length[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_update(c, length, 8);
    for (int i = 0; i < 8; ++i) {
        uint32_t word = c->h[i];
        for (int j = 0; j < 4; ++j) out[i * 4 + j] = (uint8_t)(word >> (24 - 8 * j));
    }
}

static void sha256_all(const uint8_t *data, size_t length, uint8_t out[32]) {
    struct sha256 c;
    sha256_init(&c);
    sha256_update(&c, data, length);
    sha256_final(&c, out);
}

/* ---------- HMAC and the TLS 1.2 PRF ---------- */

static void hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t length,
                        uint8_t out[32]) {
    uint8_t k[64], inner[32], pad[64];
    for (unsigned i = 0; i < 64; ++i) k[i] = 0;
    if (key_len > 64) sha256_all(key, key_len, k);
    else for (size_t i = 0; i < key_len; ++i) k[i] = key[i];
    struct sha256 c;
    for (unsigned i = 0; i < 64; ++i) pad[i] = (uint8_t)(k[i] ^ 0x36);
    sha256_init(&c);
    sha256_update(&c, pad, 64);
    sha256_update(&c, data, length);
    sha256_final(&c, inner);
    for (unsigned i = 0; i < 64; ++i) pad[i] = (uint8_t)(k[i] ^ 0x5c);
    sha256_init(&c);
    sha256_update(&c, pad, 64);
    sha256_update(&c, inner, 32);
    sha256_final(&c, out);
}

static void tls_prf(const uint8_t *secret, size_t secret_len, const char *label,
                    const uint8_t *seed, size_t seed_len, uint8_t *out, size_t out_len) {
    uint8_t buffer[128], a[32], block[32];
    size_t label_len = 0;
    while (label[label_len]) ++label_len;
    for (size_t i = 0; i < label_len; ++i) buffer[i] = (uint8_t)label[i];
    for (size_t i = 0; i < seed_len; ++i) buffer[label_len + i] = seed[i];
    size_t base = label_len + seed_len;
    hmac_sha256(secret, secret_len, buffer, base, a);
    size_t done = 0;
    while (done < out_len) {
        uint8_t input[160];
        for (unsigned i = 0; i < 32; ++i) input[i] = a[i];
        for (size_t i = 0; i < base; ++i) input[32 + i] = buffer[i];
        hmac_sha256(secret, secret_len, input, 32 + base, block);
        for (unsigned i = 0; i < 32 && done < out_len; ++i) out[done++] = block[i];
        hmac_sha256(secret, secret_len, a, 32, a);
    }
}

/* ---------- AES-128 ---------- */

static const uint8_t aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static uint8_t aes_xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }

static void aes128_expand(const uint8_t key[16], uint8_t round[176]) {
    static const uint8_t rcon[10] = {0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36};
    for (unsigned i = 0; i < 16; ++i) round[i] = key[i];
    unsigned generated = 16;
    unsigned r = 0;
    while (generated < 176) {
        uint8_t t[4];
        for (unsigned i = 0; i < 4; ++i) t[i] = round[generated - 4 + i];
        if (generated % 16 == 0) {
            uint8_t first = t[0];
            t[0] = (uint8_t)(aes_sbox[t[1]] ^ rcon[r++]);
            t[1] = aes_sbox[t[2]];
            t[2] = aes_sbox[t[3]];
            t[3] = aes_sbox[first];
        }
        for (unsigned i = 0; i < 4; ++i) {
            round[generated] = (uint8_t)(round[generated - 16] ^ t[i]);
            ++generated;
        }
    }
}

static void aes128_encrypt(const uint8_t round[176], const uint8_t in[16], uint8_t out[16]) {
    uint8_t s[16];
    for (unsigned i = 0; i < 16; ++i) s[i] = (uint8_t)(in[i] ^ round[i]);
    for (unsigned r = 1; r <= 10; ++r) {
        for (unsigned i = 0; i < 16; ++i) s[i] = aes_sbox[s[i]];
        uint8_t t[16];
        t[0] = s[0]; t[1] = s[5]; t[2] = s[10]; t[3] = s[15];
        t[4] = s[4]; t[5] = s[9]; t[6] = s[14]; t[7] = s[3];
        t[8] = s[8]; t[9] = s[13]; t[10] = s[2]; t[11] = s[7];
        t[12] = s[12]; t[13] = s[1]; t[14] = s[6]; t[15] = s[11];
        if (r < 10) {
            for (unsigned c = 0; c < 4; ++c) {
                uint8_t *col = t + c * 4;
                uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                uint8_t all = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
                col[0] = (uint8_t)(a0 ^ all ^ aes_xtime((uint8_t)(a0 ^ a1)));
                col[1] = (uint8_t)(a1 ^ all ^ aes_xtime((uint8_t)(a1 ^ a2)));
                col[2] = (uint8_t)(a2 ^ all ^ aes_xtime((uint8_t)(a2 ^ a3)));
                col[3] = (uint8_t)(a3 ^ all ^ aes_xtime((uint8_t)(a3 ^ a0)));
            }
            for (unsigned i = 0; i < 16; ++i) s[i] = (uint8_t)(t[i] ^ round[r * 16 + i]);
        } else {
            for (unsigned i = 0; i < 16; ++i) out[i] = (uint8_t)(t[i] ^ round[160 + i]);
        }
    }
}

/* ---------- GCM ---------- */

static void ghash_mul(uint8_t x[16], const uint8_t h[16]) {
    uint8_t z[16], v[16];
    for (unsigned i = 0; i < 16; ++i) { z[i] = 0; v[i] = h[i]; }
    for (unsigned i = 0; i < 128; ++i) {
        if ((x[i / 8] >> (7 - (i % 8))) & 1)
            for (unsigned j = 0; j < 16; ++j) z[j] ^= v[j];
        uint8_t carry = v[15] & 1;
        for (int j = 15; j > 0; --j) v[j] = (uint8_t)((v[j] >> 1) | (v[j - 1] << 7));
        v[0] >>= 1;
        if (carry) v[0] ^= 0xe1;
    }
    for (unsigned i = 0; i < 16; ++i) x[i] = z[i];
}

static void ghash_update(uint8_t x[16], const uint8_t h[16], const uint8_t *data, size_t length) {
    while (length) {
        uint8_t block[16];
        unsigned take = length < 16 ? (unsigned)length : 16;
        for (unsigned i = 0; i < 16; ++i) block[i] = i < take ? data[i] : 0;
        for (unsigned i = 0; i < 16; ++i) x[i] ^= block[i];
        ghash_mul(x, h);
        data += take;
        length -= take;
    }
}

static void gcm_tag(const uint8_t round[176], const uint8_t h[16], const uint8_t iv[12],
                    const uint8_t *aad, size_t aad_len, const uint8_t *cipher, size_t length,
                    uint8_t tag[16]) {
    uint8_t x[16];
    for (unsigned i = 0; i < 16; ++i) x[i] = 0;
    ghash_update(x, h, aad, aad_len);
    ghash_update(x, h, cipher, length);
    uint8_t lengths[16];
    uint64_t aad_bits = (uint64_t)aad_len * 8, cipher_bits = (uint64_t)length * 8;
    for (int i = 0; i < 8; ++i) {
        lengths[i] = (uint8_t)(aad_bits >> (56 - 8 * i));
        lengths[8 + i] = (uint8_t)(cipher_bits >> (56 - 8 * i));
    }
    for (unsigned i = 0; i < 16; ++i) x[i] ^= lengths[i];
    ghash_mul(x, h);
    uint8_t j0[16];
    for (unsigned i = 0; i < 12; ++i) j0[i] = iv[i];
    j0[12] = 0; j0[13] = 0; j0[14] = 0; j0[15] = 1;
    uint8_t e[16];
    aes128_encrypt(round, j0, e);
    for (unsigned i = 0; i < 16; ++i) tag[i] = (uint8_t)(x[i] ^ e[i]);
}

static void gcm_stream(const uint8_t round[176], const uint8_t iv[12], const uint8_t *in,
                       size_t length, uint8_t *out) {
    uint8_t counter[16];
    for (unsigned i = 0; i < 12; ++i) counter[i] = iv[i];
    counter[12] = 0; counter[13] = 0; counter[14] = 0; counter[15] = 1;
    for (size_t offset = 0; offset < length; offset += 16) {
        uint32_t c = ((uint32_t)counter[12] << 24) | ((uint32_t)counter[13] << 16) |
                     ((uint32_t)counter[14] << 8) | counter[15];
        c += 1;
        counter[12] = (uint8_t)(c >> 24); counter[13] = (uint8_t)(c >> 16);
        counter[14] = (uint8_t)(c >> 8); counter[15] = (uint8_t)c;
        uint8_t stream[16];
        aes128_encrypt(round, counter, stream);
        size_t take = length - offset < 16 ? length - offset : 16;
        for (size_t i = 0; i < take; ++i) out[offset + i] = (uint8_t)(in[offset + i] ^ stream[i]);
    }
}

static void gcm_crypt(const uint8_t key[16], const uint8_t iv[12], const uint8_t *aad, size_t aad_len,
                      const uint8_t *in, size_t length, uint8_t *out, uint8_t tag[16]) {
    uint8_t round[176], h[16], zero[16];
    aes128_expand(key, round);
    for (unsigned i = 0; i < 16; ++i) zero[i] = 0;
    aes128_encrypt(round, zero, h);
    gcm_stream(round, iv, in, length, out);
    gcm_tag(round, h, iv, aad, aad_len, out, length, tag);
}

static int gcm_decrypt(const uint8_t key[16], const uint8_t iv[12], const uint8_t *aad, size_t aad_len,
                       const uint8_t *cipher, size_t length, uint8_t *plain, const uint8_t tag[16]) {
    uint8_t round[176], h[16], zero[16], expected[16];
    aes128_expand(key, round);
    for (unsigned i = 0; i < 16; ++i) zero[i] = 0;
    aes128_encrypt(round, zero, h);
    gcm_tag(round, h, iv, aad, aad_len, cipher, length, expected);
    uint8_t diff = 0;
    for (unsigned i = 0; i < 16; ++i) diff |= (uint8_t)(expected[i] ^ tag[i]);
    if (diff) return -1;
    gcm_stream(round, iv, cipher, length, plain);
    return 0;
}

/* ---------- RSA public operations ---------- */

enum { BN_LIMBS = 64 };
struct bn { uint32_t w[BN_LIMBS]; };

static int bn_cmp(const struct bn *a, const struct bn *b) {
    for (int i = BN_LIMBS - 1; i >= 0; --i)
        if (a->w[i] != b->w[i]) return a->w[i] > b->w[i] ? 1 : -1;
    return 0;
}

static void bn_sub(struct bn *r, const struct bn *a, const struct bn *b) {
    uint64_t borrow = 0;
    for (unsigned i = 0; i < BN_LIMBS; ++i) {
        uint64_t diff = (uint64_t)a->w[i] - b->w[i] - borrow;
        r->w[i] = (uint32_t)diff;
        borrow = (diff >> 63) & 1;
    }
}

static void bn_from_bytes(struct bn *r, const uint8_t *bytes, unsigned length) {
    for (unsigned i = 0; i < BN_LIMBS; ++i) r->w[i] = 0;
    for (unsigned i = 0; i < length && i < BN_LIMBS * 4; ++i) {
        unsigned pos = length - 1 - i;
        r->w[i / 4] |= (uint32_t)bytes[pos] << ((i % 4) * 8);
    }
}

static void bn_to_bytes(const struct bn *a, uint8_t *out, unsigned length) {
    for (unsigned i = 0; i < length; ++i) {
        unsigned pos = length - 1 - i;
        out[pos] = (uint8_t)(a->w[i / 4] >> ((i % 4) * 8));
    }
}

static uint32_t mont_inverse(uint32_t m0) {
    uint32_t inv = 1;
    for (int i = 0; i < 5; ++i) inv *= 2 - m0 * inv;
    return (uint32_t)(0 - inv);
}

static void mont_mul(struct bn *r, const struct bn *a, const struct bn *b, const struct bn *m,
                     uint32_t n0inv) {
    uint32_t t[BN_LIMBS + 2];
    for (unsigned i = 0; i < BN_LIMBS + 2; ++i) t[i] = 0;
    for (unsigned i = 0; i < BN_LIMBS; ++i) {
        uint64_t carry = 0;
        for (unsigned j = 0; j < BN_LIMBS; ++j) {
            uint64_t sum = (uint64_t)t[j] + (uint64_t)a->w[i] * b->w[j] + carry;
            t[j] = (uint32_t)sum;
            carry = sum >> 32;
        }
        uint64_t sum = (uint64_t)t[BN_LIMBS] + carry;
        t[BN_LIMBS] = (uint32_t)sum;
        t[BN_LIMBS + 1] = (uint32_t)(sum >> 32);
        uint32_t u = t[0] * n0inv;
        carry = ((uint64_t)t[0] + (uint64_t)u * m->w[0]) >> 32;
        for (unsigned j = 1; j < BN_LIMBS; ++j) {
            uint64_t s = (uint64_t)t[j] + (uint64_t)u * m->w[j] + carry;
            t[j - 1] = (uint32_t)s;
            carry = s >> 32;
        }
        sum = (uint64_t)t[BN_LIMBS] + carry;
        t[BN_LIMBS - 1] = (uint32_t)sum;
        t[BN_LIMBS] = t[BN_LIMBS + 1] + (uint32_t)(sum >> 32);
    }
    struct bn result;
    for (unsigned i = 0; i < BN_LIMBS; ++i) result.w[i] = t[i];
    if (t[BN_LIMBS] || bn_cmp(&result, m) >= 0) bn_sub(&result, &result, m);
    *r = result;
}

static void bn_modexp(struct bn *r, const struct bn *base, uint32_t exponent, const struct bn *m) {
    uint32_t n0inv = mont_inverse(m->w[0]);
    struct bn one, r2, b, acc;
    for (unsigned i = 0; i < BN_LIMBS; ++i) { one.w[i] = 0; r2.w[i] = 0; }
    one.w[0] = 1;
    r2.w[0] = 1;
    for (unsigned i = 0; i < BN_LIMBS * 64; ++i) {
        uint32_t carry = 0;
        for (unsigned j = 0; j < BN_LIMBS; ++j) {
            uint32_t next = r2.w[j] >> 31;
            r2.w[j] = (r2.w[j] << 1) | carry;
            carry = next;
        }
        if (carry || bn_cmp(&r2, m) >= 0) bn_sub(&r2, &r2, m);
    }
    mont_mul(&b, base, &r2, m, n0inv);
    mont_mul(&acc, &one, &r2, m, n0inv);
    while (exponent) {
        if (exponent & 1) mont_mul(&acc, &acc, &b, m, n0inv);
        exponent >>= 1;
        if (exponent) mont_mul(&b, &b, &b, m, n0inv);
    }
    mont_mul(r, &acc, &one, m, n0inv);
}

/* PKCS#1 v1.5 signature check with SHA-256 DigestInfo. */
static int rsa_verify_sha256(const uint8_t *signature, unsigned sig_len, const uint8_t *message,
                             unsigned message_len, const uint8_t *modulus, unsigned mod_len,
                             uint32_t exponent) {
    if (sig_len != mod_len || mod_len > BN_LIMBS * 4) return 0;
    struct bn m, s, result;
    bn_from_bytes(&m, modulus, mod_len);
    bn_from_bytes(&s, signature, sig_len);
    if (bn_cmp(&s, &m) >= 0) return 0;
    bn_modexp(&result, &s, exponent, &m);
    uint8_t out[BN_LIMBS * 4];
    bn_to_bytes(&result, out, mod_len);
    static const uint8_t prefix[19] = {0x30,0x31,0x30,0x0d,0x06,0x09,0x60,0x86,0x48,0x01,0x65,
                                       0x03,0x04,0x02,0x01,0x05,0x00,0x04,0x20};
    uint8_t digest[32];
    sha256_all(message, message_len, digest);
    unsigned pos = 0;
    if (out[pos++] != 0x00 || out[pos++] != 0x01) return 0;
    while (pos < mod_len && out[pos] == 0xff) ++pos;
    if (pos < 10 || pos >= mod_len || out[pos++] != 0x00) return 0;
    if (mod_len - pos != sizeof(prefix) + 32) return 0;
    for (unsigned i = 0; i < sizeof(prefix); ++i) if (out[pos + i] != prefix[i]) return 0;
    uint8_t diff = 0;
    for (unsigned i = 0; i < 32; ++i) diff |= (uint8_t)(out[pos + sizeof(prefix) + i] ^ digest[i]);
    return diff == 0;
}

/* PKCS#1 v1.5 type 2 encryption with the server's public key. */
static int rsa_encrypt(const uint8_t *message, unsigned message_len, const uint8_t *modulus,
                       unsigned mod_len, uint32_t exponent, uint8_t *out) {
    if (mod_len > BN_LIMBS * 4 || message_len + 11 > mod_len) return 0;
    uint8_t block[BN_LIMBS * 4];
    unsigned pos = 0;
    block[pos++] = 0x00;
    block[pos++] = 0x02;
    unsigned pad = mod_len - message_len - 3;
    for (unsigned i = 0; i < pad; ++i) {
        uint8_t byte = 0;
        while (!byte) byte = (uint8_t)security_random();
        block[pos++] = byte;
    }
    block[pos++] = 0x00;
    for (unsigned i = 0; i < message_len; ++i) block[pos++] = message[i];
    struct bn m, e, result;
    bn_from_bytes(&m, block, mod_len);
    bn_from_bytes(&e, modulus, mod_len);
    bn_modexp(&result, &m, exponent, &e);
    bn_to_bytes(&result, out, mod_len);
    return 1;
}

/* ---------- X.509 ---------- */

struct der {
    const uint8_t *p;
    unsigned len;
};

static int der_next(struct der *d, uint8_t *tag, struct der *content) {
    if (d->len < 2) return 0;
    uint8_t t = d->p[0];
    unsigned length = d->p[1];
    unsigned header = 2;
    if (length & 0x80) {
        unsigned count = length & 0x7f;
        if (count == 0 || count > 4 || d->len < 2 + count) return 0;
        length = 0;
        for (unsigned i = 0; i < count; ++i) length = (length << 8) | d->p[2 + i];
        header += count;
    }
    if (d->len < header + length) return 0;
    *tag = t;
    content->p = d->p + header;
    content->len = length;
    d->p += header + length;
    d->len -= header + length;
    return 1;
}

static int der_expect(struct der *d, uint8_t want, struct der *content) {
    uint8_t tag;
    if (!der_next(d, &tag, content)) return 0;
    return tag == want;
}

static unsigned der_oid(const struct der *d, const uint8_t *oid, unsigned oid_len) {
    if (d->len != oid_len) return 0;
    for (unsigned i = 0; i < oid_len; ++i) if (d->p[i] != oid[i]) return 0;
    return 1;
}

static int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

static int parse_time(const struct der *d, int64_t *out) {
    unsigned year, month, day, hour, minute, second;
    const uint8_t *p = d->p;
    if (d->len == 13 && p[12] == 'Z') {
        year = (unsigned)(p[0] - '0') * 10 + (unsigned)(p[1] - '0');
        year += year < 50 ? 2000 : 1900;
        month = (unsigned)(p[2] - '0') * 10 + (unsigned)(p[3] - '0');
        day = (unsigned)(p[4] - '0') * 10 + (unsigned)(p[5] - '0');
        hour = (unsigned)(p[6] - '0') * 10 + (unsigned)(p[7] - '0');
        minute = (unsigned)(p[8] - '0') * 10 + (unsigned)(p[9] - '0');
        second = (unsigned)(p[10] - '0') * 10 + (unsigned)(p[11] - '0');
    } else if (d->len == 15 && p[14] == 'Z') {
        year = 0;
        for (int i = 0; i < 4; ++i) year = year * 10 + (unsigned)(p[i] - '0');
        month = (unsigned)(p[4] - '0') * 10 + (unsigned)(p[5] - '0');
        day = (unsigned)(p[6] - '0') * 10 + (unsigned)(p[7] - '0');
        hour = (unsigned)(p[8] - '0') * 10 + (unsigned)(p[9] - '0');
        minute = (unsigned)(p[10] - '0') * 10 + (unsigned)(p[11] - '0');
        second = (unsigned)(p[12] - '0') * 10 + (unsigned)(p[13] - '0');
    } else return 0;
    if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) return 0;
    *out = days_from_civil((int)year, month, day) * 86400 + (int64_t)hour * 3600 +
           (int64_t)minute * 60 + second;
    return 1;
}

static int hostname_matches(const char *pattern, unsigned pattern_len, const char *host) {
    unsigned host_len = 0;
    while (host[host_len]) ++host_len;
    if (pattern_len >= 2 && pattern[0] == '*' && pattern[1] == '.') {
        unsigned suffix = pattern_len - 1;
        if (host_len <= suffix) return 0;
        for (unsigned i = 0; i < suffix; ++i)
            if (host[host_len - suffix + i] != pattern[1 + i]) return 0;
        for (unsigned i = 0; i < host_len - suffix; ++i) if (host[i] == '.') return 0;
        return 1;
    }
    if (pattern_len != host_len) return 0;
    for (unsigned i = 0; i < host_len; ++i) if (pattern[i] != host[i]) return 0;
    return 1;
}

struct certificate {
    const uint8_t *tbs;
    unsigned tbs_len;
    const uint8_t *signature;
    unsigned signature_len;
    const uint8_t *modulus;
    unsigned modulus_len;
    uint32_t exponent;
    int64_t not_before, not_after;
    int has_san;
    const uint8_t *san;
    unsigned san_len;
};

static int parse_certificate(const uint8_t *der, unsigned length, struct certificate *out) {
    struct der top = {der, length}, seq, tbs, sigalg, sig;
    if (!der_expect(&top, 0x30, &seq)) return 0;
    const uint8_t *tbs_start = seq.p;
    if (!der_expect(&seq, 0x30, &tbs)) return 0;
    out->tbs = tbs_start;
    out->tbs_len = (unsigned)(seq.p - tbs_start);
    if (!der_expect(&seq, 0x30, &sigalg)) return 0;
    if (!der_expect(&seq, 0x03, &sig)) return 0;
    if (sig.len < 2 || sig.p[0] != 0) return 0;
    out->signature = sig.p + 1;
    out->signature_len = sig.len - 1;
    struct der body = tbs, item;
    uint8_t tag;
    if (!der_next(&body, &tag, &item)) return 0;
    if (tag == 0xa0) { if (!der_next(&body, &tag, &item)) return 0; } /* version */
    if (tag != 0x02) return 0; /* serial */
    if (!der_next(&body, &tag, &item) || tag != 0x30) return 0; /* signature */
    if (!der_next(&body, &tag, &item) || tag != 0x30) return 0; /* issuer */
    struct der validity;
    if (!der_next(&body, &tag, &validity) || tag != 0x30) return 0;
    struct der time;
    if (!der_next(&validity, &tag, &time) || (tag != 0x17 && tag != 0x18)) return 0;
    if (!parse_time(&time, &out->not_before)) return 0;
    if (!der_next(&validity, &tag, &time) || (tag != 0x17 && tag != 0x18)) return 0;
    if (!parse_time(&time, &out->not_after)) return 0;
    if (!der_next(&body, &tag, &item) || tag != 0x30) return 0; /* subject */
    struct der spki, algorithm, key;
    if (!der_next(&body, &tag, &spki) || tag != 0x30) return 0;
    if (!der_expect(&spki, 0x30, &algorithm)) return 0;
    if (!der_expect(&spki, 0x03, &key) || key.len < 2 || key.p[0] != 0) return 0;
    struct der keyseq = {key.p + 1, key.len - 1}, modulus, exponent;
    if (!der_expect(&keyseq, 0x30, &item)) return 0;
    if (!der_expect(&item, 0x02, &modulus) || !der_expect(&item, 0x02, &exponent)) return 0;
    while (modulus.len > 1 && modulus.p[0] == 0) { modulus.p++; modulus.len--; }
    if (modulus.len < 128 || modulus.len > 256 || exponent.len == 0 || exponent.len > 4) return 0;
    out->modulus = modulus.p;
    out->modulus_len = modulus.len;
    out->exponent = 0;
    for (unsigned i = 0; i < exponent.len; ++i) out->exponent = (out->exponent << 8) | exponent.p[i];
    out->has_san = 0;
    while (body.len) {
        if (!der_next(&body, &tag, &item)) break;
        if (tag != 0xa3) continue;
        struct der exts;
        if (!der_expect(&item, 0x30, &exts)) continue;
        while (exts.len) {
            struct der ext, oid, value;
            if (!der_expect(&exts, 0x30, &ext)) break;
            if (!der_expect(&ext, 0x06, &oid)) break;
            uint8_t inner_tag;
            struct der inner;
            if (!der_next(&ext, &inner_tag, &inner)) break;
            if (inner_tag == 0x01) { if (!der_next(&ext, &inner_tag, &inner)) break; }
            if (inner_tag != 0x04) break;
            static const uint8_t san_oid[3] = {0x55, 0x1d, 0x11};
            if (der_oid(&oid, san_oid, 3)) {
                out->has_san = 1;
                out->san = inner.p;
                out->san_len = inner.len;
            }
            value = inner;
            (void)value;
        }
    }
    return 1;
}

static int san_matches(const struct certificate *cert, const char *host, uint32_t ip) {
    if (!cert->has_san) return 0;
    struct der seq = {cert->san, cert->san_len}, names;
    if (!der_expect(&seq, 0x30, &names)) return 0;
    while (names.len) {
        uint8_t tag;
        struct der name;
        if (!der_next(&names, &tag, &name)) break;
        if (tag == 0x82 && hostname_matches((const char *)name.p, name.len, host)) return 1;
        if (tag == 0x87 && name.len == 4) {
            uint32_t value = ((uint32_t)name.p[0] << 24) | ((uint32_t)name.p[1] << 16) |
                             ((uint32_t)name.p[2] << 8) | name.p[3];
            if (value == ip) return 1;
        }
    }
    return 0;
}

/* ---------- TLS 1.2 client ---------- */

struct tls_state {
    int active, established;
    uint8_t client_random[32], server_random[32];
    uint8_t master[48];
    uint8_t client_key[16], server_key[16], client_iv[4], server_iv[4];
    uint64_t client_seq, server_seq;
    struct sha256 handshake_hash;
    uint8_t record[5 + 8 + 16384 + 16];
    uint8_t rx[16384];
    uint8_t plain[16384];
    unsigned plain_len, plain_pos;
    struct certificate server_cert;
};
static struct tls_state tls;

static int tcp_write_all(const uint8_t *data, unsigned length) {
    return tcp_write(data, length) == 0 ? 0 : -1;
}

static int tcp_read_all(uint8_t *buffer, unsigned length, uint32_t timeout) {
    unsigned done = 0;
    while (done < length) {
        int count = tcp_read(buffer + done, length - done, timeout);
        if (count <= 0) return -1;
        done += (unsigned)count;
    }
    return 0;
}

static int tls_send_record(uint8_t type, const uint8_t *data, unsigned length) {
    uint8_t header[5];
    header[0] = type; header[1] = 0x03; header[2] = 0x03;
    header[3] = (uint8_t)(length >> 8); header[4] = (uint8_t)length;
    if (tcp_write_all(header, 5) != 0) return -1;
    if (length && tcp_write_all(data, length) != 0) return -1;
    return 0;
}

static int tls_send_encrypted(uint8_t type, const uint8_t *data, unsigned length) {
    uint8_t *record = tls.record;
    unsigned total = 8 + length + 16;
    record[0] = type; record[1] = 0x03; record[2] = 0x03;
    record[3] = (uint8_t)(total >> 8); record[4] = (uint8_t)total;
    uint8_t nonce[12], aad[13], tag[16];
    for (unsigned i = 0; i < 4; ++i) nonce[i] = tls.client_iv[i];
    for (unsigned i = 0; i < 8; ++i) {
        nonce[4 + i] = (uint8_t)(tls.client_seq >> (56 - 8 * i));
        record[5 + i] = nonce[4 + i];
        aad[i] = (uint8_t)(tls.client_seq >> (56 - 8 * i));
    }
    aad[8] = type; aad[9] = 0x03; aad[10] = 0x03;
    aad[11] = (uint8_t)(length >> 8); aad[12] = (uint8_t)length;
    gcm_crypt(tls.client_key, nonce, aad, 13, data, length, record + 13, tag);
    for (unsigned i = 0; i < 16; ++i) record[13 + length + i] = tag[i];
    tls.client_seq++;
    return tcp_write_all(record, 5 + total);
}

static int tls_read_record(uint8_t *type, uint8_t *payload, unsigned *length, unsigned capacity) {
    uint8_t header[5];
    if (tcp_read_all(header, 5, 300) != 0) return -1;
    unsigned size = ((unsigned)header[3] << 8) | header[4];
    if (size > capacity) return -1;
    if (tcp_read_all(payload, size, 300) != 0) return -1;
    *type = header[0];
    *length = size;
    return 0;
}

static int tls_decrypt_record(uint8_t type, const uint8_t *payload, unsigned length, uint8_t *out,
                              unsigned *out_len) {
    if (length < 8 + 16) return -1;
    unsigned plain_len = length - 8 - 16;
    uint8_t nonce[12], aad[13], tag[16];
    for (unsigned i = 0; i < 4; ++i) nonce[i] = tls.server_iv[i];
    for (unsigned i = 0; i < 8; ++i) {
        nonce[4 + i] = payload[i];
        aad[i] = (uint8_t)(tls.server_seq >> (56 - 8 * i));
    }
    aad[8] = type; aad[9] = 0x03; aad[10] = 0x03;
    aad[11] = (uint8_t)(plain_len >> 8); aad[12] = (uint8_t)plain_len;
    for (unsigned i = 0; i < 16; ++i) tag[i] = payload[8 + plain_len + i];
    tls.server_seq++;
    if (gcm_decrypt(tls.server_key, nonce, aad, 13, payload + 8, plain_len, out, tag) != 0) return -1;
    *out_len = plain_len;
    return 0;
}

static void handshake_add(const uint8_t *data, unsigned length) {
    sha256_update(&tls.handshake_hash, data, length);
}

static unsigned put_handshake(uint8_t *out, uint8_t type, const uint8_t *body, unsigned length) {
    out[0] = type;
    out[1] = (uint8_t)(length >> 16); out[2] = (uint8_t)(length >> 8); out[3] = (uint8_t)length;
    for (unsigned i = 0; i < length; ++i) out[4 + i] = body[i];
    return 4 + length;
}

static unsigned put16(uint8_t *p, unsigned value) {
    p[0] = (uint8_t)(value >> 8); p[1] = (uint8_t)value;
    return 2;
}

static int tls_handshake(const char *host, uint32_t ip) {
    uint8_t body[512], message[1024];
    unsigned n = 0;
    body[n++] = 0x03; body[n++] = 0x03;
    for (unsigned i = 0; i < 32; ++i) tls.client_random[i] = (uint8_t)security_random();
    for (unsigned i = 0; i < 32; ++i) body[n++] = tls.client_random[i];
    body[n++] = 0; /* session id */
    n += put16(body + n, 2);
    body[n++] = 0x00; body[n++] = 0x9c; /* TLS_RSA_WITH_AES_128_GCM_SHA256 */
    body[n++] = 1; body[n++] = 0; /* compression */
    unsigned ext_len_pos = n;
    n += 2;
    unsigned ext_start = n;
    unsigned host_len = 0;
    while (host[host_len]) ++host_len;
    n += put16(body + n, 0); /* server_name */
    n += put16(body + n, 5 + host_len);
    n += put16(body + n, 3 + host_len);
    body[n++] = 0;
    n += put16(body + n, host_len);
    for (unsigned i = 0; i < host_len; ++i) body[n++] = (uint8_t)host[i];
    n += put16(body + n, 0x000d); /* signature_algorithms */
    n += put16(body + n, 4);
    n += put16(body + n, 2);
    body[n++] = 0x04; body[n++] = 0x01; /* rsa_pkcs1_sha256 */
    n += put16(body + n, 0xff01); /* renegotiation_info */
    n += put16(body + n, 1);
    body[n++] = 0;
    put16(body + ext_len_pos, n - ext_start);
    unsigned message_len = put_handshake(message, 1, body, n);
    sha256_init(&tls.handshake_hash);
    handshake_add(message, message_len);
    if (tls_send_record(22, message, message_len) != 0) return -1;

    int got_cert = 0, got_done = 0, got_hello = 0;
    uint8_t type;
    uint8_t *payload = tls.rx;
    unsigned length;
    while (!got_done) {
        if (tls_read_record(&type, payload, &length, sizeof(tls.rx)) != 0) return -1;
        if (type == 21) return -1; /* alert */
        if (type != 22) continue;
        handshake_add(payload, length);
        unsigned pos = 0;
        while (pos + 4 <= length) {
            uint8_t kind = payload[pos];
            unsigned size = ((unsigned)payload[pos + 1] << 16) | ((unsigned)payload[pos + 2] << 8) |
                            payload[pos + 3];
            if (pos + 4 + size > length) return -1;
            const uint8_t *content = payload + pos + 4;
            if (kind == 2) { /* ServerHello */
                if (size < 38) return -1;
                for (unsigned i = 0; i < 32; ++i) tls.server_random[i] = content[2 + i];
                unsigned sid = content[34];
                unsigned p = 35 + sid;
                if (p + 3 > size) return -1;
                unsigned suite = ((unsigned)content[p] << 8) | content[p + 1];
                if (suite != 0x009c) return -1;
                got_hello = 1;
            } else if (kind == 11) { /* Certificate */
                if (size < 6) return -1;
                unsigned list = ((unsigned)content[0] << 16) | ((unsigned)content[1] << 8) | content[2];
                if (list + 3 > size) return -1;
                unsigned cert_len = ((unsigned)content[3] << 16) | ((unsigned)content[4] << 8) | content[5];
                if (6 + cert_len > size) return -1;
                if (!parse_certificate(content + 6, cert_len, &tls.server_cert)) return -1;
                got_cert = 1;
            } else if (kind == 14) { /* ServerHelloDone */
                got_done = 1;
            }
            pos += 4 + size;
        }
    }
    if (!got_hello || !got_cert) return -1;
    struct certificate *cert = &tls.server_cert;
    if (!rsa_verify_sha256(cert->signature, cert->signature_len, cert->tbs, cert->tbs_len,
                           tls_ca_modulus, sizeof(tls_ca_modulus), tls_ca_exponent)) return -1;
    uint32_t epoch = rtc_epoch_seconds();
    if (epoch == UINT32_MAX) return -1;
    int64_t now = (int64_t)epoch + (int64_t)uptime_seconds();
    if (now < cert->not_before || now > cert->not_after) return -1;
    if (!san_matches(cert, host, ip)) return -1;

    uint8_t premaster[48];
    premaster[0] = 0x03; premaster[1] = 0x03;
    for (unsigned i = 2; i < 48; ++i) premaster[i] = (uint8_t)security_random();
    uint8_t encrypted[256];
    if (!rsa_encrypt(premaster, 48, cert->modulus, cert->modulus_len, cert->exponent, encrypted)) return -1;
    uint8_t cke[2 + 256];
    put16(cke, cert->modulus_len);
    for (unsigned i = 0; i < cert->modulus_len; ++i) cke[2 + i] = encrypted[i];
    message_len = put_handshake(message, 16, cke, 2 + cert->modulus_len);
    handshake_add(message, message_len);
    if (tls_send_record(22, message, message_len) != 0) return -1;

    uint8_t seed[64];
    for (unsigned i = 0; i < 32; ++i) { seed[i] = tls.client_random[i]; seed[32 + i] = tls.server_random[i]; }
    tls_prf(premaster, 48, "master secret", seed, 64, tls.master, 48);
    for (unsigned i = 0; i < 32; ++i) { seed[i] = tls.server_random[i]; seed[32 + i] = tls.client_random[i]; }
    uint8_t key_block[40];
    tls_prf(tls.master, 48, "key expansion", seed, 64, key_block, 40);
    for (unsigned i = 0; i < 16; ++i) {
        tls.client_key[i] = key_block[i];
        tls.server_key[i] = key_block[16 + i];
    }
    for (unsigned i = 0; i < 4; ++i) {
        tls.client_iv[i] = key_block[32 + i];
        tls.server_iv[i] = key_block[36 + i];
    }
    tls.client_seq = 0;
    tls.server_seq = 0;

    uint8_t ccs = 1;
    if (tls_send_record(20, &ccs, 1) != 0) return -1;
    uint8_t digest[32], verify[12];
    struct sha256 transcript = tls.handshake_hash;
    sha256_final(&transcript, digest);
    tls_prf(tls.master, 48, "client finished", digest, 32, verify, 12);
    uint8_t finished[16];
    finished[0] = 20; finished[1] = 0; finished[2] = 0; finished[3] = 12;
    for (unsigned i = 0; i < 12; ++i) finished[4 + i] = verify[i];
    handshake_add(finished, 16);
    if (tls_send_encrypted(22, finished, 16) != 0) return -1;

    int got_ccs = 0, got_finished = 0;
    while (!got_finished) {
        if (tls_read_record(&type, payload, &length, sizeof(tls.rx)) != 0) return -1;
        if (type == 21) return -1;
        if (type == 20) { got_ccs = 1; continue; }
        if (type != 22) continue;
        unsigned plain_len = 0;
        if (tls_decrypt_record(type, payload, length, tls.plain, &plain_len) != 0) return -1;
        if (plain_len < 16 || tls.plain[0] != 20) return -1;
        sha256_final(&tls.handshake_hash, digest);
        tls_prf(tls.master, 48, "server finished", digest, 32, verify, 12);
        uint8_t diff = 0;
        for (unsigned i = 0; i < 12; ++i) diff |= (uint8_t)(tls.plain[4 + i] ^ verify[i]);
        if (diff) return -1;
        got_finished = 1;
    }
    if (!got_ccs) return -1;
    tls.established = 1;
    return 0;
}

int tls_connect(uint32_t ip, uint16_t port, const char *host) {
    for (unsigned i = 0; i < sizeof(tls); ++i) ((uint8_t *)&tls)[i] = 0;
    if (tcp_connect(ip, port) != 0) return -1;
    tls.active = 1;
    if (tls_handshake(host, ip) != 0) {
        tcp_close();
        tls.active = 0;
        return -1;
    }
    return 0;
}

int tls_write(const uint8_t *data, unsigned length) {
    if (!tls.established) return -1;
    unsigned sent = 0;
    while (sent < length) {
        unsigned chunk = length - sent;
        if (chunk > 16384) chunk = 16384;
        if (tls_send_encrypted(23, data + sent, chunk) != 0) return -1;
        sent += chunk;
    }
    return 0;
}

int tls_read(uint8_t *buffer, unsigned capacity) {
    if (!tls.established) return -1;
    while (tls.plain_pos >= tls.plain_len) {
        uint8_t type;
        uint8_t *payload = tls.rx;
        unsigned length;
        if (tls_read_record(&type, payload, &length, sizeof(tls.rx)) != 0) return -1;
        if (type == 21) return -1;
        if (type == 20) continue;
        if (type == 22) continue;
        if (type != 23) continue;
        unsigned plain_len = 0;
        if (tls_decrypt_record(type, payload, length, tls.plain, &plain_len) != 0) return -1;
        tls.plain_len = plain_len;
        tls.plain_pos = 0;
    }
    unsigned take = tls.plain_len - tls.plain_pos;
    if (take > capacity) take = capacity;
    for (unsigned i = 0; i < take; ++i) buffer[i] = tls.plain[tls.plain_pos + i];
    tls.plain_pos += take;
    return (int)take;
}

void tls_close(void) {
    if (tls.active) tcp_close();
    tls.active = 0;
    tls.established = 0;
}

/* ---------- self-test ---------- */

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static int from_hex(const char *hex, uint8_t *out, unsigned length) {
    for (unsigned i = 0; i < length; ++i) {
        int hi = hex_digit(hex[2 * i]), lo = hex_digit(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return 0;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return 1;
}

void tls_selftest(void (*show)(const char *)) {
    unsigned passed = 0, failed = 0;
    int results[5] = {0, 0, 0, 0, 0};
    uint8_t digest[32];
    sha256_all((const uint8_t *)"abc", 3, digest);
    static const char sha_abc[] = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    uint8_t expect[32];
    from_hex(sha_abc, expect, 32);
    int ok = 1;
    for (unsigned i = 0; i < 32; ++i) if (digest[i] != expect[i]) ok = 0;
    results[0] = ok;
    if (ok) ++passed; else ++failed;
    static const char key_hex[] = "0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b";
    static const char hmac_hex[] = "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7";
    uint8_t key[20], mac[32], hmac_expect[32];
    from_hex(key_hex, key, 20);
    from_hex(hmac_hex, hmac_expect, 32);
    hmac_sha256(key, 20, (const uint8_t *)"Hi There", 8, mac);
    ok = 1;
    for (unsigned i = 0; i < 32; ++i) if (mac[i] != hmac_expect[i]) ok = 0;
    results[1] = ok;
    if (ok) ++passed; else ++failed;
    static const char aes_key_hex[] = "000102030405060708090a0b0c0d0e0f";
    static const char aes_plain_hex[] = "00112233445566778899aabbccddeeff";
    static const char aes_cipher_hex[] = "69c4e0d86a7b0430d8cdb78070b4c55a";
    uint8_t aes_key[16], aes_plain[16], aes_cipher[16], aes_out[16], aes_round[176];
    from_hex(aes_key_hex, aes_key, 16);
    from_hex(aes_plain_hex, aes_plain, 16);
    from_hex(aes_cipher_hex, aes_cipher, 16);
    aes128_expand(aes_key, aes_round);
    aes128_encrypt(aes_round, aes_plain, aes_out);
    ok = 1;
    for (unsigned i = 0; i < 16; ++i) if (aes_out[i] != aes_cipher[i]) ok = 0;
    results[2] = ok;
    if (ok) ++passed; else ++failed;
    static const char gcm_key_hex[] = "00000000000000000000000000000000";
    static const char gcm_iv_hex[] = "000000000000000000000000";
    static const char gcm_plain_hex[] = "00000000000000000000000000000000";
    static const char gcm_cipher_hex[] = "0388dace60b6a392f328c2b971b2fe78";
    static const char gcm_tag_hex[] = "ab6e47d42cec13bdf53a67b21257bddf";
    uint8_t gcm_key[16], gcm_iv[12], gcm_plain[16], gcm_cipher[16], gcm_tag[16], gcm_out[16], gcm_out_tag[16];
    from_hex(gcm_key_hex, gcm_key, 16);
    from_hex(gcm_iv_hex, gcm_iv, 12);
    from_hex(gcm_plain_hex, gcm_plain, 16);
    from_hex(gcm_cipher_hex, gcm_cipher, 16);
    from_hex(gcm_tag_hex, gcm_tag, 16);
    gcm_crypt(gcm_key, gcm_iv, NULL, 0, gcm_plain, 16, gcm_out, gcm_out_tag);
    ok = 1;
    for (unsigned i = 0; i < 16; ++i) if (gcm_out[i] != gcm_cipher[i] || gcm_out_tag[i] != gcm_tag[i]) ok = 0;
    results[3] = ok;
    if (ok) ++passed; else ++failed;
    /* RSA public operation: 3^65537 mod 3233 = 3^65537 mod 3233 (textbook check). */
    static const uint8_t small_mod[2] = {0x0c, 0xa1}; /* 3233 */
    struct bn m, base, result;
    bn_from_bytes(&m, small_mod, 2);
    uint8_t three[1] = {3};
    bn_from_bytes(&base, three, 1);
    bn_modexp(&result, &base, 65537, &m);
    /* 3^65537 mod 3233: 3^5=243, 3^65537 = 3^(65536+1) = (3^65536)*3; 3^16 mod 3233 = 43046721 mod 3233 = 43046721 - 13315*3233 = ... check via repeated squaring below */
    uint32_t expect_rsa = 3;
    for (int i = 0; i < 16; ++i) expect_rsa = (uint32_t)(((uint64_t)expect_rsa * expect_rsa) % 3233);
    expect_rsa = (uint32_t)(((uint64_t)expect_rsa * 3) % 3233);
    results[4] = result.w[0] == expect_rsa && result.w[1] == 0;
    if (results[4]) ++passed; else ++failed;
    show(failed ? "TLS: FAIL" : "TLS: OK");
    serial_text("SEVER NATIVE: TLS sha=");
    serial_hex((uint64_t)results[0]);
    serial_text(" hmac=");
    serial_hex((uint64_t)results[1]);
    serial_text(" aes=");
    serial_hex((uint64_t)results[2]);
    serial_text(" gcm=");
    serial_hex((uint64_t)results[3]);
    serial_text(" rsa=");
    serial_hex((uint64_t)results[4]);
    serial_text("\r\n");
    serial_text("SEVER NATIVE: TLS passed=");
    serial_hex(passed);
    serial_text(" failed=");
    serial_hex(failed);
    serial_text("\r\n");
}
