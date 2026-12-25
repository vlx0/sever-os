#include "platform.h"

/* Ed25519 signature verification (RFC 8032) with SHA-512, written for Sever.
   Field elements use five 51-bit limbs; points use extended coordinates. */

typedef struct { uint64_t v[5]; } fe;
typedef struct { fe X, Y, Z, T; } ge;

#define MASK51 UINT64_C(0x7ffffffffffff)

static uint64_t load64(const uint8_t *p) {
    uint64_t value = 0;
    for (int i = 7; i >= 0; --i) value = (value << 8) | p[i];
    return value;
}

static void store64(uint8_t *p, uint64_t value) {
    for (int i = 0; i < 8; ++i) { p[i] = (uint8_t)value; value >>= 8; }
}

static uint64_t load64_be(const uint8_t *p) {
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) value = (value << 8) | p[i];
    return value;
}

static uint64_t rotr(uint64_t value, unsigned bits) {
    return (value >> bits) | (value << (64 - bits));
}

/* ---------- SHA-512 ---------- */

static const uint64_t sha_k[80] = {
    UINT64_C(0x428a2f98d728ae22), UINT64_C(0x7137449123ef65cd), UINT64_C(0xb5c0fbcfec4d3b2f), UINT64_C(0xe9b5dba58189dbbc),
    UINT64_C(0x3956c25bf348b538), UINT64_C(0x59f111f1b605d019), UINT64_C(0x923f82a4af194f9b), UINT64_C(0xab1c5ed5da6d8118),
    UINT64_C(0xd807aa98a3030242), UINT64_C(0x12835b0145706fbe), UINT64_C(0x243185be4ee4b28c), UINT64_C(0x550c7dc3d5ffb4e2),
    UINT64_C(0x72be5d74f27b896f), UINT64_C(0x80deb1fe3b1696b1), UINT64_C(0x9bdc06a725c71235), UINT64_C(0xc19bf174cf692694),
    UINT64_C(0xe49b69c19ef14ad2), UINT64_C(0xefbe4786384f25e3), UINT64_C(0x0fc19dc68b8cd5b5), UINT64_C(0x240ca1cc77ac9c65),
    UINT64_C(0x2de92c6f592b0275), UINT64_C(0x4a7484aa6ea6e483), UINT64_C(0x5cb0a9dcbd41fbd4), UINT64_C(0x76f988da831153b5),
    UINT64_C(0x983e5152ee66dfab), UINT64_C(0xa831c66d2db43210), UINT64_C(0xb00327c898fb213f), UINT64_C(0xbf597fc7beef0ee4),
    UINT64_C(0xc6e00bf33da88fc2), UINT64_C(0xd5a79147930aa725), UINT64_C(0x06ca6351e003826f), UINT64_C(0x142929670a0e6e70),
    UINT64_C(0x27b70a8546d22ffc), UINT64_C(0x2e1b21385c26c926), UINT64_C(0x4d2c6dfc5ac42aed), UINT64_C(0x53380d139d95b3df),
    UINT64_C(0x650a73548baf63de), UINT64_C(0x766a0abb3c77b2a8), UINT64_C(0x81c2c92e47edaee6), UINT64_C(0x92722c851482353b),
    UINT64_C(0xa2bfe8a14cf10364), UINT64_C(0xa81a664bbc423001), UINT64_C(0xc24b8b70d0f89791), UINT64_C(0xc76c51a30654be30),
    UINT64_C(0xd192e819d6ef5218), UINT64_C(0xd69906245565a910), UINT64_C(0xf40e35855771202a), UINT64_C(0x106aa07032bbd1b8),
    UINT64_C(0x19a4c116b8d2d0c8), UINT64_C(0x1e376c085141ab53), UINT64_C(0x2748774cdf8eeb99), UINT64_C(0x34b0bcb5e19b48a8),
    UINT64_C(0x391c0cb3c5c95a63), UINT64_C(0x4ed8aa4ae3418acb), UINT64_C(0x5b9cca4f7763e373), UINT64_C(0x682e6ff3d6b2b8a3),
    UINT64_C(0x748f82ee5defb2fc), UINT64_C(0x78a5636f43172f60), UINT64_C(0x84c87814a1f0ab72), UINT64_C(0x8cc702081a6439ec),
    UINT64_C(0x90befffa23631e28), UINT64_C(0xa4506cebde82bde9), UINT64_C(0xbef9a3f7b2c67915), UINT64_C(0xc67178f2e372532b),
    UINT64_C(0xca273eceea26619c), UINT64_C(0xd186b8c721c0c207), UINT64_C(0xeada7dd6cde0eb1e), UINT64_C(0xf57d4f7fee6ed178),
    UINT64_C(0x06f067aa72176fba), UINT64_C(0x0a637dc5a2c898a6), UINT64_C(0x113f9804bef90dae), UINT64_C(0x1b710b35131c471b),
    UINT64_C(0x28db77f523047d84), UINT64_C(0x32caab7b40c72493), UINT64_C(0x3c9ebe0a15c9bebc), UINT64_C(0x431d67c49c100d4c),
    UINT64_C(0x4cc5d4becb3e42b6), UINT64_C(0x597f299cfc657e2a), UINT64_C(0x5fcb6fab3ad6faec), UINT64_C(0x6c44198c4a475817)
};

struct sha512 {
    uint64_t h[8];
    uint64_t bytes;
    uint8_t buffer[128];
    unsigned used;
};

static void sha512_block(struct sha512 *c, const uint8_t *p) {
    uint64_t w[80];
    for (int i = 0; i < 16; ++i) w[i] = load64_be(p + i * 8);
    for (int i = 16; i < 80; ++i) {
        uint64_t s0 = rotr(w[i-15], 1) ^ rotr(w[i-15], 8) ^ (w[i-15] >> 7);
        uint64_t s1 = rotr(w[i-2], 19) ^ rotr(w[i-2], 61) ^ (w[i-2] >> 6);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint64_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3];
    uint64_t e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 80; ++i) {
        uint64_t s1 = rotr(e, 14) ^ rotr(e, 18) ^ rotr(e, 41);
        uint64_t ch = (e & f) ^ (~e & g);
        uint64_t t1 = h + s1 + ch + sha_k[i] + w[i];
        uint64_t s0 = rotr(a, 28) ^ rotr(a, 34) ^ rotr(a, 39);
        uint64_t maj = (a & b) ^ (a & cc) ^ (b & cc);
        uint64_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

static void sha512_init(struct sha512 *c) {
    c->h[0] = UINT64_C(0x6a09e667f3bcc908); c->h[1] = UINT64_C(0xbb67ae8584caa73b);
    c->h[2] = UINT64_C(0x3c6ef372fe94f82b); c->h[3] = UINT64_C(0xa54ff53a5f1d36f1);
    c->h[4] = UINT64_C(0x510e527fade682d1); c->h[5] = UINT64_C(0x9b05688c2b3e6c1f);
    c->h[6] = UINT64_C(0x1f83d9abfb41bd6b); c->h[7] = UINT64_C(0x5be0cd19137e2179);
    c->bytes = 0;
    c->used = 0;
}

static void sha512_update(struct sha512 *c, const uint8_t *data, size_t length) {
    c->bytes += length;
    while (length) {
        unsigned room = 128 - c->used;
        unsigned take = length < room ? (unsigned)length : room;
        for (unsigned i = 0; i < take; ++i) c->buffer[c->used + i] = data[i];
        c->used += take;
        data += take;
        length -= take;
        if (c->used == 128) { sha512_block(c, c->buffer); c->used = 0; }
    }
}

static void sha512_final(struct sha512 *c, uint8_t out[64]) {
    uint64_t bits = c->bytes * 8;
    uint8_t pad = 0x80;
    sha512_update(c, &pad, 1);
    uint8_t zero = 0;
    while (c->used != 112) sha512_update(c, &zero, 1);
    uint8_t length[16];
    for (int i = 0; i < 8; ++i) length[i] = 0;
    for (int i = 0; i < 8; ++i) length[8 + i] = (uint8_t)(bits >> (56 - 8 * i));
    sha512_update(c, length, 16);
    for (int i = 0; i < 8; ++i) {
        uint64_t word = c->h[i];
        for (int j = 0; j < 8; ++j) out[i * 8 + j] = (uint8_t)(word >> (56 - 8 * j));
    }
}

/* ---------- field arithmetic mod 2^255 - 19 ---------- */

static void fe_zero(fe *r) { for (int i = 0; i < 5; ++i) r->v[i] = 0; }
static void fe_one(fe *r) { fe_zero(r); r->v[0] = 1; }
static void fe_copy(fe *r, const fe *a) { for (int i = 0; i < 5; ++i) r->v[i] = a->v[i]; }

static void fe_carry(fe *r) {
    uint64_t carry = 0;
    for (int i = 0; i < 5; ++i) {
        r->v[i] += carry;
        carry = r->v[i] >> 51;
        r->v[i] &= MASK51;
    }
    r->v[0] += carry * 19;
    carry = r->v[0] >> 51;
    r->v[0] &= MASK51;
    r->v[1] += carry;
}

static void fe_add(fe *r, const fe *a, const fe *b) {
    for (int i = 0; i < 5; ++i) r->v[i] = a->v[i] + b->v[i];
    fe_carry(r);
}

static void fe_sub(fe *r, const fe *a, const fe *b) {
    r->v[0] = a->v[0] + (UINT64_C(1) << 52) - 38 - b->v[0];
    for (int i = 1; i < 5; ++i) r->v[i] = a->v[i] + (UINT64_C(1) << 52) - 2 - b->v[i];
    fe_carry(r);
}

static void fe_mul(fe *r, const fe *a, const fe *b) {
    uint64_t a0 = a->v[0], a1 = a->v[1], a2 = a->v[2], a3 = a->v[3], a4 = a->v[4];
    uint64_t b0 = b->v[0], b1 = b->v[1], b2 = b->v[2], b3 = b->v[3], b4 = b->v[4];
    uint64_t b1_19 = b1 * 19, b2_19 = b2 * 19, b3_19 = b3 * 19, b4_19 = b4 * 19;
    __uint128_t t0 = (__uint128_t)a0 * b0 + (__uint128_t)a1 * b4_19 + (__uint128_t)a2 * b3_19 +
                     (__uint128_t)a3 * b2_19 + (__uint128_t)a4 * b1_19;
    __uint128_t t1 = (__uint128_t)a0 * b1 + (__uint128_t)a1 * b0 + (__uint128_t)a2 * b4_19 +
                     (__uint128_t)a3 * b3_19 + (__uint128_t)a4 * b2_19;
    __uint128_t t2 = (__uint128_t)a0 * b2 + (__uint128_t)a1 * b1 + (__uint128_t)a2 * b0 +
                     (__uint128_t)a3 * b4_19 + (__uint128_t)a4 * b3_19;
    __uint128_t t3 = (__uint128_t)a0 * b3 + (__uint128_t)a1 * b2 + (__uint128_t)a2 * b1 +
                     (__uint128_t)a3 * b0 + (__uint128_t)a4 * b4_19;
    __uint128_t t4 = (__uint128_t)a0 * b4 + (__uint128_t)a1 * b3 + (__uint128_t)a2 * b2 +
                     (__uint128_t)a3 * b1 + (__uint128_t)a4 * b0;
    uint64_t carry;
    carry = (uint64_t)(t0 >> 51); t1 += carry; r->v[0] = (uint64_t)t0 & MASK51;
    carry = (uint64_t)(t1 >> 51); t2 += carry; r->v[1] = (uint64_t)t1 & MASK51;
    carry = (uint64_t)(t2 >> 51); t3 += carry; r->v[2] = (uint64_t)t2 & MASK51;
    carry = (uint64_t)(t3 >> 51); t4 += carry; r->v[3] = (uint64_t)t3 & MASK51;
    carry = (uint64_t)(t4 >> 51); r->v[4] = (uint64_t)t4 & MASK51;
    r->v[0] += carry * 19;
    carry = r->v[0] >> 51; r->v[0] &= MASK51; r->v[1] += carry;
}

static void fe_sq(fe *r, const fe *a) { fe_mul(r, a, a); }

static void fe_frombytes(fe *r, const uint8_t s[32]) {
    uint64_t h0 = load64(s), h1 = load64(s + 8), h2 = load64(s + 16), h3 = load64(s + 24);
    r->v[0] = h0 & MASK51;
    r->v[1] = ((h0 >> 51) | (h1 << 13)) & MASK51;
    r->v[2] = ((h1 >> 38) | (h2 << 26)) & MASK51;
    r->v[3] = ((h2 >> 25) | (h3 << 39)) & MASK51;
    r->v[4] = (h3 >> 12) & MASK51;
}

static void fe_tobytes(uint8_t out[32], const fe *a) {
    fe t = *a;
    fe_carry(&t);
    fe_carry(&t);
    uint64_t q = (t.v[0] + 19) >> 51;
    q = (t.v[1] + q) >> 51;
    q = (t.v[2] + q) >> 51;
    q = (t.v[3] + q) >> 51;
    q = (t.v[4] + q) >> 51;
    t.v[0] += 19 * q;
    uint64_t carry = 0;
    for (int i = 0; i < 5; ++i) {
        t.v[i] += carry;
        carry = t.v[i] >> 51;
        t.v[i] &= MASK51;
    }
    store64(out, t.v[0] | (t.v[1] << 51));
    store64(out + 8, (t.v[1] >> 13) | (t.v[2] << 38));
    store64(out + 16, (t.v[2] >> 26) | (t.v[3] << 25));
    store64(out + 24, (t.v[3] >> 39) | (t.v[4] << 12));
}

static int fe_isnonzero(const fe *a) {
    uint8_t s[32];
    fe_tobytes(s, a);
    uint8_t any = 0;
    for (int i = 0; i < 32; ++i) any |= s[i];
    return any != 0;
}

static int fe_isnegative(const fe *a) {
    uint8_t s[32];
    fe_tobytes(s, a);
    return s[0] & 1;
}

static void fe_invert(fe *r, const fe *a) {
    fe t;
    fe_copy(&t, a);
    fe_one(r);
    for (int i = 254; i >= 0; --i) {
        fe_sq(r, r);
        if (i != 4 && i != 2) fe_mul(r, r, &t);
    }
}

static void fe_pow22523(fe *r, const fe *a) {
    fe t;
    fe_copy(&t, a);
    fe_one(r);
    for (int i = 251; i >= 0; --i) {
        fe_sq(r, r);
        if (i != 1) fe_mul(r, r, &t);
    }
}

static fe fe_d, fe_2d, fe_sqrtm1;
static int constants_ready;

static void init_constants(void) {
    if (constants_ready) return;
    fe num, den, inv, zero;
    fe_zero(&num); num.v[0] = 121665;
    fe_zero(&den); den.v[0] = 121666;
    fe_invert(&inv, &den);
    fe_mul(&fe_d, &num, &inv);
    fe_zero(&zero);
    fe_sub(&fe_d, &zero, &fe_d);
    fe_add(&fe_2d, &fe_d, &fe_d);
    fe two;
    fe_zero(&two); two.v[0] = 2;
    fe_one(&fe_sqrtm1);
    for (int i = 252; i >= 0; --i) {
        fe_sq(&fe_sqrtm1, &fe_sqrtm1);
        if (i != 2) fe_mul(&fe_sqrtm1, &fe_sqrtm1, &two);
    }
    constants_ready = 1;
}

static int fe_sqrt_ratio(fe *r, const fe *u, const fe *v) {
    fe v2, v3, v6, v7, uv3, uv7, t, x, check;
    fe_sq(&v2, v);
    fe_mul(&v3, &v2, v);
    fe_sq(&v6, &v3);
    fe_mul(&v7, &v6, v);
    fe_mul(&uv3, u, &v3);
    fe_mul(&uv7, u, &v7);
    fe_pow22523(&t, &uv7);
    fe_mul(&x, &uv3, &t);
    fe_sq(&check, &x);
    fe_mul(&check, &check, v);
    fe_sub(&t, &check, u);
    if (fe_isnonzero(&t)) {
        fe_add(&t, &check, u);
        if (fe_isnonzero(&t)) return 0;
        fe_mul(&x, &x, &fe_sqrtm1);
    }
    fe_copy(r, &x);
    return 1;
}

/* ---------- curve points ---------- */

static void ge_copy(ge *r, const ge *a) { *r = *a; }

static void ge_add(ge *r, const ge *p, const ge *q) {
    fe a, b, c, d, e, f, g, h, t;
    fe_sub(&t, &p->Y, &p->X); fe_sub(&a, &q->Y, &q->X); fe_mul(&a, &t, &a);
    fe_add(&t, &p->Y, &p->X); fe_add(&b, &q->Y, &q->X); fe_mul(&b, &t, &b);
    fe_mul(&c, &p->T, &fe_2d); fe_mul(&c, &c, &q->T);
    fe_mul(&d, &p->Z, &q->Z); fe_add(&d, &d, &d);
    fe_sub(&e, &b, &a);
    fe_sub(&f, &d, &c);
    fe_add(&g, &d, &c);
    fe_add(&h, &b, &a);
    ge out;
    fe_mul(&out.X, &e, &f);
    fe_mul(&out.Y, &g, &h);
    fe_mul(&out.T, &e, &h);
    fe_mul(&out.Z, &f, &g);
    *r = out;
}

static void ge_double(ge *r, const ge *p) {
    fe a, b, c, e, f, g, h, t, zero;
    fe_zero(&zero);
    fe_sq(&a, &p->X);
    fe_sq(&b, &p->Y);
    fe_sq(&c, &p->Z); fe_add(&c, &c, &c);
    fe_add(&t, &p->X, &p->Y); fe_sq(&t, &t);
    fe_add(&h, &a, &b);
    fe_sub(&e, &t, &h);
    fe_sub(&g, &b, &a);
    fe_sub(&f, &g, &c);
    fe_sub(&h, &zero, &h);
    ge out;
    fe_mul(&out.X, &e, &f);
    fe_mul(&out.Y, &g, &h);
    fe_mul(&out.T, &e, &h);
    fe_mul(&out.Z, &f, &g);
    *r = out;
}

static void ge_scalarmult(ge *r, const uint8_t scalar[32], const ge *base) {
    ge acc, cur;
    fe_zero(&acc.X); fe_one(&acc.Y); fe_one(&acc.Z); fe_zero(&acc.T);
    ge_copy(&cur, base);
    for (int i = 0; i < 256; ++i) {
        if ((scalar[i >> 3] >> (i & 7)) & 1) ge_add(&acc, &acc, &cur);
        ge_double(&cur, &cur);
    }
    ge_copy(r, &acc);
}

static int ge_frombytes(ge *r, const uint8_t s[32]) {
    fe y, y2, u, v, x, one, zero;
    fe_frombytes(&y, s);
    fe_one(&one);
    fe_zero(&zero);
    fe_sq(&y2, &y);
    fe_sub(&u, &y2, &one);
    fe_mul(&v, &fe_d, &y2);
    fe_add(&v, &v, &one);
    if (!fe_sqrt_ratio(&x, &u, &v)) return 0;
    int sign = s[31] >> 7;
    if (!fe_isnonzero(&x) && sign) return 0;
    if (fe_isnegative(&x) != sign) fe_sub(&x, &zero, &x);
    fe_copy(&r->X, &x);
    fe_copy(&r->Y, &y);
    fe_one(&r->Z);
    fe_mul(&r->T, &x, &y);
    return 1;
}

static int ge_equal(const ge *p, const ge *q) {
    fe a, b;
    fe_mul(&a, &p->X, &q->Z); fe_mul(&b, &q->X, &p->Z); fe_sub(&a, &a, &b);
    if (fe_isnonzero(&a)) return 0;
    fe_mul(&a, &p->Y, &q->Z); fe_mul(&b, &q->Y, &p->Z); fe_sub(&a, &a, &b);
    return !fe_isnonzero(&a);
}

/* ---------- scalars mod L ---------- */

static const uint64_t sc_l[4] = {
    UINT64_C(0x5812631a5cf5d3ed), UINT64_C(0x14def9dea2f79cd6),
    0, UINT64_C(0x1000000000000000)
};

static int sc_less_than_l(const uint8_t s[32]) {
    for (int i = 3; i >= 0; --i) {
        uint64_t limb = load64(s + i * 8);
        if (limb < sc_l[i]) return 1;
        if (limb > sc_l[i]) return 0;
    }
    return 0;
}

static void sc_reduce(uint8_t out[32], const uint8_t in[64]) {
    uint64_t r[4] = {0, 0, 0, 0};
    for (int i = 511; i >= 0; --i) {
        uint64_t carry = (in[i >> 3] >> (i & 7)) & 1;
        for (int j = 0; j < 4; ++j) {
            uint64_t next = r[j] >> 63;
            r[j] = (r[j] << 1) | carry;
            carry = next;
        }
        int ge = 1;
        for (int j = 3; j >= 0; --j) {
            if (r[j] > sc_l[j]) { ge = 1; break; }
            if (r[j] < sc_l[j]) { ge = 0; break; }
        }
        if (ge) {
            uint64_t borrow = 0;
            for (int j = 0; j < 4; ++j) {
                uint64_t sub = sc_l[j] + borrow;
                borrow = r[j] < sub ? 1 : 0;
                r[j] -= sub;
            }
        }
    }
    for (int j = 0; j < 4; ++j) store64(out + j * 8, r[j]);
}

/* ---------- verification ---------- */

int ed25519_verify_parts(const uint8_t signature[64], const struct ed25519_part *parts,
                         unsigned count, const uint8_t public_key[32]) {
    init_constants();
    if (!sc_less_than_l(signature + 32)) return 0;
    ge a, r, sb, ha, sum, base;
    if (!ge_frombytes(&a, public_key)) return 0;
    if (!ge_frombytes(&r, signature)) return 0;
    static const uint8_t base_bytes[32] = {
        0x58, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66,
        0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66
    };
    if (!ge_frombytes(&base, base_bytes)) return 0;
    struct sha512 hash;
    sha512_init(&hash);
    sha512_update(&hash, signature, 32);
    sha512_update(&hash, public_key, 32);
    for (unsigned i = 0; i < count; ++i) sha512_update(&hash, parts[i].data, parts[i].length);
    uint8_t digest[64], scalar[32];
    sha512_final(&hash, digest);
    sc_reduce(scalar, digest);
    ge_scalarmult(&sb, signature + 32, &base);
    ge_scalarmult(&ha, scalar, &a);
    ge_add(&sum, &r, &ha);
    return ge_equal(&sb, &sum);
}

int ed25519_verify3(const uint8_t signature[64], const uint8_t *part1, size_t len1,
                    const uint8_t *part2, size_t len2, const uint8_t *part3, size_t len3,
                    const uint8_t public_key[32]) {
    struct ed25519_part parts[3] = {{part1, len1}, {part2, len2}, {part3, len3}};
    return ed25519_verify_parts(signature, parts, 3, public_key);
}

int ed25519_verify2(const uint8_t signature[64], const uint8_t *part1, size_t len1,
                    const uint8_t *part2, size_t len2, const uint8_t public_key[32]) {
    return ed25519_verify3(signature, part1, len1, part2, len2, NULL, 0, public_key);
}

int ed25519_verify(const uint8_t signature[64], const uint8_t *message, size_t length,
                   const uint8_t public_key[32]) {
    return ed25519_verify2(signature, message, length, NULL, 0, public_key);
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static int from_hex(uint8_t *out, unsigned length, const char *hex) {
    for (unsigned i = 0; i < length; ++i) {
        int hi = hex_nibble(hex[2 * i]), lo = hex_nibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return 0;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return hex[2 * length] == 0;
}

int ed25519_selftest(void) {
    static const char *const vectors[3][4] = {
        {"d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
         "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b", ""},
        {"3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
         "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00", ""},
        {"fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
         "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a", ""},
    };
    for (int i = 0; i < 3; ++i) {
        uint8_t key[32], sig[64], msg[8];
        if (!from_hex(key, 32, vectors[i][0]) || !from_hex(sig, 64, vectors[i][2])) return 0;
        unsigned length = 0;
        for (const char *p = vectors[i][1]; p[0] && p[1]; p += 2) {
            int hi = hex_nibble(p[0]), lo = hex_nibble(p[1]);
            if (hi < 0 || lo < 0 || length == sizeof(msg)) return 0;
            msg[length++] = (uint8_t)((hi << 4) | lo);
        }
        if (!ed25519_verify(sig, msg, length, key)) return 0;
        sig[0] ^= 1;
        if (ed25519_verify(sig, msg, length, key)) return 0;
        if (length) {
            msg[0] ^= 1;
            sig[0] ^= 1;
            if (ed25519_verify(sig, msg, length, key)) return 0;
        }
    }
    return 1;
}
