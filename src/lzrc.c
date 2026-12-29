/* lzrc: LZ77 (4 KB window) + adaptive binary range coder.  See lzrc.h. */
#include <string.h>
#include "lzrc.h"

#define WBITS    12
#define WSIZE    (1 << WBITS)
#define MINM     3
#define MAXM     (MINM + 255)
#define HBITS    12
#define CHAIN    48

/* ---- model: all probabilities are P(bit = 1) in 12 bits ---- */
typedef struct {
    u16 isMatch[2];          /* context: last item was a literal / a match */
    u16 lit[4][256];         /* bit tree, context: top 2 bits of previous byte */
    u16 len[256];            /* bit tree of length - MINM */
    u16 dhi[64], dlo[64];    /* bit trees of (distance - 1) >> 6 and & 63 */
} Model;

static void model_init(Model *m)
{
    u16 *p = (u16 *)m;
    u32 i, n = sizeof(Model) / sizeof(u16);
    for (i = 0; i < n; i++) p[i] = 2048;
}

#define ADAPT(p, bit) ((bit) ? (*(p) += (u16)((4096 - *(p)) >> 4)) : (*(p) -= (u16)(*(p) >> 4)))

/* ---- encoder ---- */
typedef struct {
    u32 x1, x2;
    u8 *out, *end;
    int full;
} Enc;

static void enc_bit(Enc *e, u16 *p, int bit)
{
    u32 xmid = e->x1 + ((e->x2 - e->x1) >> 12) * *p;
    if (bit) e->x2 = xmid; else e->x1 = xmid + 1;
    ADAPT(p, bit);
    while (!((e->x1 ^ e->x2) & 0xFF000000UL)) {
        if (e->out < e->end) *e->out++ = (u8)(e->x2 >> 24); else e->full = 1;
        e->x1 <<= 8;
        e->x2 = (e->x2 << 8) | 255;
    }
}

static void enc_tree(Enc *e, u16 *probs, int bits, u32 v)
{
    u32 node = 1;
    int i;
    for (i = bits - 1; i >= 0; i--) {
        int b = (int)((v >> i) & 1);
        enc_bit(e, &probs[node], b);
        node = (node << 1) | (u32)b;
    }
}

/* ---- decoder ---- */
typedef struct {
    u32 x1, x2, x;
    const u8 *in, *end;
} Dec;

static int dec_bit(Dec *d, u16 *p)
{
    u32 xmid = d->x1 + ((d->x2 - d->x1) >> 12) * *p;
    int bit = d->x <= xmid;
    if (bit) d->x2 = xmid; else d->x1 = xmid + 1;
    ADAPT(p, bit);
    while (!((d->x1 ^ d->x2) & 0xFF000000UL)) {
        d->x1 <<= 8;
        d->x2 = (d->x2 << 8) | 255;
        d->x = (d->x << 8) | (d->in < d->end ? *d->in++ : 0);
    }
    return bit;
}

static u32 dec_tree(Dec *d, u16 *probs, int bits)
{
    u32 node = 1;
    int i;
    for (i = 0; i < bits; i++) node = (node << 1) | (u32)dec_bit(d, &probs[node]);
    return node - (1UL << bits);
}

/* ---- match finder ---- */
typedef struct {
    u16 head[1 << HBITS];
    u16 prev[WSIZE];         /* previous position with the same hash, by pos % WSIZE */
} Finder;

#define NOPOS 0xFFFF

static u32 hash3(const u8 *p)
{
    return ((u32)p[0] * 506832829UL + (u32)p[1] * 2654435761UL + p[2]) >> 7 & ((1 << HBITS) - 1);
}

/* positions are kept as pos & 0xFFFF (0xFFFF = none); find_match rebuilds
   the full position and checks it is inside the window */
static void finder_insert(Finder *f, const u8 *src, u32 pos, u32 n)
{
    u32 h;
    if (pos + MINM > n) return;
    h = hash3(src + pos);
    f->prev[pos & (WSIZE - 1)] = f->head[h];
    f->head[h] = (u16)pos;
}

static u32 find_match(Finder *f, const u8 *src, u32 pos, u32 n, u32 *dist)
{
    u32 best = 0, h, cand, limit = n - pos, k;
    int chain = CHAIN;
    if (limit < MINM) return 0;
    if (limit > MAXM) limit = MAXM;
    h = hash3(src + pos);
    cand = f->head[h];
    while (cand != NOPOS && chain-- > 0) {
        u32 cpos = (pos & ~0xFFFFUL) | cand, d;
        if (cpos >= pos) {
            if (cpos < 0x10000UL) break;
            cpos -= 0x10000UL;
        }
        d = pos - cpos;
        if (d > WSIZE || d == 0) break;
        if (src[cpos + best] == src[pos + best]) {
            for (k = 0; k < limit && src[cpos + k] == src[pos + k]; k++) {}
            if (k > best) { best = k; *dist = d; if (k == limit) break; }
        }
        cand = f->prev[cpos & (WSIZE - 1)];
    }
    return best >= MINM ? best : 0;
}

static void put_lit(Enc *e, Model *m, const u8 *src, u32 pos, int *last)
{
    u8 prevb = pos ? src[pos - 1] : 0;
    enc_bit(e, &m->isMatch[*last], 0);
    enc_tree(e, m->lit[prevb >> 6], 8, src[pos]);
    *last = 0;
}

static void put_match(Enc *e, Model *m, u32 len, u32 dist, int *last)
{
    enc_bit(e, &m->isMatch[*last], 1);
    enc_tree(e, m->len, 8, len - MINM);
    enc_tree(e, m->dhi, 6, (dist - 1) >> 6);
    enc_tree(e, m->dlo, 6, (dist - 1) & 63);
    *last = 1;
}

u32 lzrc_pack(const u8 *src, u32 n, u8 *dst, u32 cap)
{
    Model *m;
    Finder *f;
    Enc e;
    u32 pos = 0, ins = 0, i;
    int last = 0;
    m = (Model *)plat_alloc(sizeof(Model));
    f = (Finder *)plat_alloc(sizeof(Finder));
    if (!m || !f) { if (m) plat_free(m); if (f) plat_free(f); return 0; }
    model_init(m);
    memset(f->head, 0xFF, sizeof(f->head));
    memset(f->prev, 0xFF, sizeof(f->prev));
    e.x1 = 0; e.x2 = 0xFFFFFFFFUL; e.out = dst; e.end = dst + cap; e.full = 0;
    while (pos < n && !e.full) {
        u32 dist = 0, len;
        while (ins < pos) finder_insert(f, src, ins++, n);
        len = find_match(f, src, pos, n, &dist);
        if (len && len < MAXM && pos + 1 < n) {      /* one step of lazy matching */
            u32 d2 = 0, l2;
            finder_insert(f, src, ins++, n);
            l2 = find_match(f, src, pos + 1, n, &d2);
            if (l2 > len + 1) { put_lit(&e, m, src, pos, &last); pos++; continue; }
        }
        if (len) { put_match(&e, m, len, dist, &last); pos += len; }
        else { put_lit(&e, m, src, pos, &last); pos++; }
    }
    for (i = 0; i < 4; i++) {                        /* flush: x1's top bytes */
        if (e.out < e.end) *e.out++ = (u8)(e.x1 >> 24); else e.full = 1;
        e.x1 <<= 8;
    }
    plat_free(f);
    plat_free(m);
    return e.full ? 0 : (u32)(e.out - dst);
}

int lzrc_unpack(const u8 *src, u32 n, u8 *dst, u32 rawLen)
{
    Model *m;
    Dec d;
    u32 pos = 0, i;
    int last = 0;
    m = (Model *)plat_alloc(sizeof(Model));
    if (!m) return 0;
    model_init(m);
    d.x1 = 0; d.x2 = 0xFFFFFFFFUL; d.x = 0; d.in = src; d.end = src + n;
    for (i = 0; i < 4; i++) d.x = (d.x << 8) | (d.in < d.end ? *d.in++ : 0);
    while (pos < rawLen) {
        if (dec_bit(&d, &m->isMatch[last])) {
            /* separate statements: the order of decoding must not be left to
               the compiler (Norcroft evaluates a | b right to left) */
            u32 len = dec_tree(&d, m->len, 8) + MINM;
            u32 dist = dec_tree(&d, m->dhi, 6) << 6;
            dist = (dist | dec_tree(&d, m->dlo, 6)) + 1;
            if (dist > pos || pos + len > rawLen) { plat_free(m); return 0; }
            for (i = 0; i < len; i++, pos++) dst[pos] = dst[pos - dist];
            last = 1;
        } else {
            u8 prevb = pos ? dst[pos - 1] : 0;
            dst[pos++] = (u8)dec_tree(&d, m->lit[prevb >> 6], 8);
            last = 0;
        }
    }
    plat_free(m);
    return d.in <= d.end;
}
