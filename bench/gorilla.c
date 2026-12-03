/* Gorilla (Pelkonen et al., VLDB 2015) reference codec: XOR for float64 values, delta-of-delta for int64 timestamps.
 * Bit-exact, MSB-first. Decoder reads up to 8 bytes past a position, so callers must pad the input by 16 bytes. */
#include <stdint.h>
#include <string.h>
#include <stddef.h>

typedef struct { uint8_t *buf; size_t pos; uint64_t acc; int n; } W;
typedef struct { const uint8_t *buf; size_t bit; } R;

static void put(W *w, uint64_t v, int n) {
    if (n == 0) return;
    if (n > 32) { put(w, v >> 32, n - 32); v &= 0xffffffffu; n = 32; }
    w->acc = (w->acc << n) | v;
    w->n += n;
    while (w->n >= 8) { w->buf[w->pos++] = (uint8_t)(w->acc >> (w->n - 8)); w->n -= 8; }
    w->acc &= (((uint64_t)1) << w->n) - 1;
}

static void flush(W *w) {
    if (w->n) { w->buf[w->pos++] = (uint8_t)(w->acc << (8 - w->n)); w->n = 0; w->acc = 0; }
}

static inline uint64_t get(R *r, int n) {
    if (n == 0) return 0;
    if (n > 32) { uint64_t hi = get(r, n - 32); uint64_t lo = get(r, 32); return (hi << 32) | lo; }
    uint64_t w; memcpy(&w, r->buf + (r->bit >> 3), 8);
    w = __builtin_bswap64(w);
    uint64_t v = (w << (r->bit & 7)) >> (64 - n);
    r->bit += n;
    return v;
}

size_t enc_xor(const uint64_t *in, size_t n, uint8_t *out) {
    W w = {out, 0, 0, 0};
    if (!n) return 0;
    uint64_t prev = in[0];
    put(&w, prev, 64);
    int plz = -1, ptz = 0;
    for (size_t i = 1; i < n; i++) {
        uint64_t x = in[i] ^ prev;
        prev = in[i];
        if (x == 0) { put(&w, 0, 1); continue; }
        int lz = __builtin_clzll(x), tz = __builtin_ctzll(x);
        if (lz > 31) lz = 31;
        if (plz >= 0 && lz >= plz && tz >= ptz) {
            put(&w, 2, 2);                 /* '10': reuse the previous block */
            put(&w, x >> ptz, 64 - plz - ptz);
        } else {
            put(&w, 3, 2);                 /* '11': new block */
            put(&w, (uint64_t)lz, 5);
            int sig = 64 - lz - tz;
            put(&w, (uint64_t)(sig - 1), 6);
            put(&w, x >> tz, sig);
            plz = lz; ptz = tz;
        }
    }
    flush(&w);
    return w.pos;
}

void dec_xor(const uint8_t *in, size_t n, uint64_t *out) {
    if (!n) return;
    R r = {in, 0};
    uint64_t prev = get(&r, 64);
    out[0] = prev;
    int plz = 0, ptz = 0;
    for (size_t i = 1; i < n; i++) {
        if (get(&r, 1) == 0) { out[i] = prev; continue; }
        if (get(&r, 1) == 0) {
            prev ^= get(&r, 64 - plz - ptz) << ptz;
        } else {
            int lz = (int)get(&r, 5);
            int sig = (int)get(&r, 6) + 1;
            int tz = 64 - lz - sig;
            prev ^= get(&r, sig) << tz;
            plz = lz; ptz = tz;
        }
        out[i] = prev;
    }
}

size_t enc_ts(const int64_t *in, size_t n, uint8_t *out) {
    W w = {out, 0, 0, 0};
    if (!n) return 0;
    put(&w, (uint64_t)in[0], 64);
    if (n == 1) { flush(&w); return w.pos; }
    uint64_t prevd = (uint64_t)in[1] - (uint64_t)in[0];
    put(&w, prevd, 64);
    for (size_t i = 2; i < n; i++) {
        uint64_t d = (uint64_t)in[i] - (uint64_t)in[i - 1];
        int64_t dod = (int64_t)(d - prevd);
        prevd = d;
        if (dod == 0) put(&w, 0, 1);
        else if (dod >= -63 && dod <= 64) { put(&w, 2, 2); put(&w, (uint64_t)(dod + 63), 7); }
        else if (dod >= -255 && dod <= 256) { put(&w, 6, 3); put(&w, (uint64_t)(dod + 255), 9); }
        else if (dod >= -2047 && dod <= 2048) { put(&w, 14, 4); put(&w, (uint64_t)(dod + 2047), 12); }
        else { put(&w, 15, 4); put(&w, (uint64_t)dod, 64); }
    }
    flush(&w);
    return w.pos;
}

void dec_ts(const uint8_t *in, size_t n, int64_t *out) {
    if (!n) return;
    R r = {in, 0};
    uint64_t cur = get(&r, 64);
    out[0] = (int64_t)cur;
    if (n == 1) return;
    uint64_t prevd = get(&r, 64);
    cur += prevd;
    out[1] = (int64_t)cur;
    for (size_t i = 2; i < n; i++) {
        int64_t dod;
        if (get(&r, 1) == 0) dod = 0;
        else if (get(&r, 1) == 0) dod = (int64_t)get(&r, 7) - 63;
        else if (get(&r, 1) == 0) dod = (int64_t)get(&r, 9) - 255;
        else if (get(&r, 1) == 0) dod = (int64_t)get(&r, 12) - 2047;
        else dod = (int64_t)get(&r, 64);
        prevd += (uint64_t)dod;
        cur += prevd;
        out[i] = (int64_t)cur;
    }
}
