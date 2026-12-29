/* Render an LSL5 SCI1 song's MT-32 track through mt32emu and encode it as
   3DO SDX2 stereo (22050 Hz) for streaming.

   usage: mt32render <ctrl.rom> <pcm.rom> <patch 1.PAT> <song.SND> <out.MUS>

   Output file (big-endian header, 32 bytes):
     "MUS1", u32 dataBytes, u32 loopByte, u32 endByte, u32 rate, u32 resyncFrames, 8 reserved
   followed by SDX2 stereo bytes (L,R interleaved).  endByte = where the song's
   events end (loop jumps from here to loopByte); data after it is release tail. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#define MT32EMU_API_TYPE 1
#include "mt32emu/mt32emu.h"

/* MONO=1 in the environment: mono 16 kHz (16 KB/s, for one-read-at-a-time
   streaming from MUSIC.PAK); otherwise stereo 22050 Hz */
static long RATE = 22050;
static int s_mono;
static long RESYNC = 2048;   /* force an absolute SDX2 byte every N frames */

static mt32emu_context ctx;

static unsigned char *load(const char *p, long *n)
{
    FILE *f = fopen(p, "rb");
    unsigned char *b;
    if (!f) { perror(p); exit(1); }
    fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
    b = malloc(*n);
    if (fread(b, 1, *n, f) != (size_t)*n) exit(1);
    fclose(f);
    return b;
}

static void mt32_sysex(unsigned addr, const unsigned char *data, int len)
{
    unsigned char m[300];
    int i, n = 0, sum = 0;
    m[n++] = 0xF0; m[n++] = 0x41; m[n++] = 0x10; m[n++] = 0x16; m[n++] = 0x12;
    m[n++] = (addr >> 16) & 0x7F; m[n++] = (addr >> 8) & 0x7F; m[n++] = addr & 0x7F;
    for (i = 5; i < 8; i++) sum += m[i];
    for (i = 0; i < len; i++) { m[n++] = data[i]; sum += data[i]; }
    m[n++] = (128 - (sum & 127)) & 127;
    m[n++] = 0xF7;
    mt32emu_play_sysex_now(ctx, m, n);
}

static unsigned char s_reverb[11][3];

static void set_reverb(int r)
{
    if (r < 0 || r > 10) return;
    mt32_sysex(0x100001, s_reverb[r], 3);
}

/* ScummVM-compatible SCI1 MT-32 patch upload */
static void load_patch(const unsigned char *d, long n)
{
    long p;
    int i, j, nt, vol, reverb;
    unsigned flag;
    unsigned char v;
    mt32_sysex(0x200000, d + 20, 20);
    vol = d[60] | (d[61] << 8);
    if (vol > 100) vol = 100;
    v = (unsigned char)vol;
    mt32_sysex(0x100016, &v, 1);
    reverb = d[62];
    p = 74;
    for (j = 0; j < 3; j++) for (i = 0; i < 11; i++) s_reverb[i][j] = d[p++];
    mt32_sysex(0x50000, d + p, 256); p += 256;
    mt32_sysex(0x50200, d + p, 128); p += 128;
    nt = d[p++];
    for (i = 0; i < nt; i++) { mt32_sysex(0x80000 + (i << 9), d + p, 246); p += 246; }
    flag = (p + 1 < n) ? (unsigned)(d[p] << 8 | d[p + 1]) : 0; p += 2;
    if (flag == 0xABCD) {
        mt32_sysex(0x50300, d + p, 256); p += 256;
        mt32_sysex(0x50500, d + p, 128); p += 128;
        flag = (p + 1 < n) ? (unsigned)(d[p] << 8 | d[p + 1]) : 0; p += 2;
    }
    if (flag == 0xDCBA) {
        mt32_sysex(0x30110, d + p, 256); p += 256;
        mt32_sysex(0x100004, d + p, 9); p += 9;
    }
    mt32_sysex(0x200000, d, 20);
    { static const unsigned char mystery[2] = { 1, 0 }; mt32_sysex(0x52000A, mystery, 2); }
    set_reverb(reverb);
}

typedef struct {
    const unsigned char *d;
    long n, p;
    long next;        /* absolute tick of next event */
    int status, done;
} Chan;

static int read_delta(Chan *c)
{
    int t = 0;
    while (c->p < c->n && c->d[c->p] == 0xF8) { t += 240; c->p++; }
    if (c->p >= c->n) { c->done = 1; return 0; }
    t += c->d[c->p++];
    return t;
}

/* --- SDX2 encoder --- */
static int sq(int n) { return n < 0 ? -2 * n * n : 2 * n * n; }

static unsigned char enc1(int target, int *prev, int force_abs)
{
    int best = 0, bestErr = 1 << 30, n, cand[6], k, nc = 0;
    double r;
    /* absolute (even) candidates */
    r = sqrt(fabs((double)target) / 2.0);
    n = (int)r; if (target < 0) n = -n;
    cand[nc++] = n & ~1; cand[nc++] = (n & ~1) + (target < 0 ? -2 : 2);
    if (!force_abs) {
        int dlt = target - *prev;
        r = sqrt(fabs((double)dlt) / 2.0);
        n = (int)r; if (dlt < 0) n = -n;
        cand[nc++] = n | 1; cand[nc++] = (n | 1) + (dlt < 0 ? -2 : 2); cand[nc++] = (n | 1) - (dlt < 0 ? -2 : 2);
    }
    for (k = 0; k < nc; k++) {
        int c = cand[k], val, err;
        if (c < -128 || c > 127) continue;
        val = (c & 1) ? *prev + sq(c) : sq(c);
        if (val < -32768 || val > 32767) continue;
        err = abs(val - target);
        if (err < bestErr) { bestErr = err; best = c; }
    }
    *prev = (best & 1) ? *prev + sq(best) : sq(best);
    return (unsigned char)(signed char)best;
}

int main(int argc, char **argv)
{
    long npatch, nsnd, p, nchan = 0, i;
    unsigned char *patch, *snd;
    const unsigned char *d;
    Chan ch[16];
    long tick = 0, endTick = -1, loopTick = 0, totalFrames, frame = 0, loopFrame, endFrame, tailFrames = RATE * 3 / 2;
    short *pcm;
    long cap = RATE * 60 * 4, done = 0;
    int found = 0, prevL = 0, prevR = 0;
    FILE *out;
    unsigned char *enc;

    if (argc < 6) { fprintf(stderr, "usage\n"); return 1; }
    if (getenv("MONO")) { s_mono = 1; RATE = 16000; RESYNC = 4096; }
    tailFrames = RATE * 3 / 2;
    cap = RATE * 60 * 4;
    patch = load(argv[3], &npatch);
    patch += 2 + patch[1]; npatch -= 2 + 0x0f;
    snd = load(argv[4], &nsnd);
    d = snd + 2 + snd[1]; nsnd -= 2 + snd[1];

    /* find MT-32 track (type 12) */
    p = (d[0] == 0xF0) ? 8 : 0;
    while (p < nsnd && d[p] != 0xFF) {
        int t = d[p++];
        long q = p;
        while (q < nsnd && d[q] != 0xFF) q += 6;
        if (t == 12 && !found) {
            long r;
            found = 1;
            for (r = p; r < q; r += 6) {
                unsigned off = d[r + 2] | (d[r + 3] << 8), sz = d[r + 4] | (d[r + 5] << 8);
                if (off + sz > (unsigned)nsnd || sz < 2 || d[off] == 0xFE || nchan >= 16) continue;
                ch[nchan].d = d + off + 2; ch[nchan].n = sz - 2; ch[nchan].p = 0;
                ch[nchan].status = 0; ch[nchan].done = 0;
                ch[nchan].next = read_delta(&ch[nchan]);
                nchan++;
            }
        }
        p = q + 1;
    }
    if (!found || !nchan) { fprintf(stderr, "%s: no MT-32 track\n", argv[4]); return 2; }

    ctx = mt32emu_create_context((mt32emu_report_handler_i){0}, NULL);
    if (mt32emu_add_rom_file(ctx, argv[1]) < 0 || mt32emu_add_rom_file(ctx, argv[2]) < 0) { fprintf(stderr, "rom\n"); return 1; }
    mt32emu_set_stereo_output_samplerate(ctx, RATE);
    mt32emu_set_samplerate_conversion_quality(ctx, MT32EMU_SRCQ_GOOD);
    if (mt32emu_open_synth(ctx) != MT32EMU_RC_OK) { fprintf(stderr, "open\n"); return 1; }
    load_patch(patch, npatch);
    pcm = malloc(cap * 2 * sizeof(short));
    /* let the synth absorb the patch upload */
    mt32emu_render_bit16s(ctx, pcm, RATE / 2);

    for (;;) {
        int alive = 0;
        long want;
        for (i = 0; i < nchan; i++) {
            Chan *c = &ch[i];
            while (!c->done && c->next <= tick) {
                int b, st, d1 = 0, d2 = 0, chn;
                if (c->p >= c->n) { c->done = 1; break; }
                b = c->d[c->p];
                if (b & 0x80) { st = b; c->p++; c->status = st; } else st = c->status;
                if (st == 0xFC) { c->done = 1; break; }
                if (st == 0xF0) { while (c->p < c->n && c->d[c->p] != 0xF7) c->p++; c->p++; }
                else {
                    switch (st & 0xF0) {
                    case 0xC0: case 0xD0: d1 = c->d[c->p++]; break;
                    default: d1 = c->d[c->p++]; d2 = c->d[c->p++]; break;
                    }
                    chn = st & 0x0F;
                    if (chn == 15) {
                        if ((st & 0xF0) == 0xC0 && d1 == 127) loopTick = tick;
                        if ((st & 0xF0) == 0xB0 && d1 == 0x50) set_reverb(d2);
                    } else if ((st & 0xF0) == 0xB0 && (d1 == 0x4B || d1 == 0x4C || d1 == 0x4E || d1 == 0x60)) {
                        /* SCI-specific controllers: not sent to the device */
                    } else if ((st & 0xF0) == 0xB0 && d1 == 0x50) {
                        set_reverb(d2);
                    } else {
                        mt32emu_play_msg_now(ctx, (unsigned)st | (d1 << 8) | (d2 << 16));
                    }
                }
                c->next += read_delta(c);
            }
            if (!c->done) alive = 1;
        }
        if (!alive) { endTick = tick; break; }
        if (tick > 60L * 60 * 15) { fprintf(stderr, "song too long, cut\n"); endTick = tick; break; }
        /* render one tick (1/60 s) */
        want = (long)((tick + 1) * RATE / 60) - done;
        if (frame + want + tailFrames > cap) { cap *= 2; pcm = realloc(pcm, cap * 2 * sizeof(short)); }
        mt32emu_render_bit16s(ctx, pcm + frame * 2, want);
        frame += want; done += want;
        tick++;
    }
    endFrame = frame;
    if (frame + tailFrames > cap) { cap = frame + tailFrames; pcm = realloc(pcm, cap * 2 * sizeof(short)); }
    mt32emu_render_bit16s(ctx, pcm + frame * 2, tailFrames);
    totalFrames = frame + tailFrames;
    if (s_mono) {   /* drop the silent part of the release tail */
        long last = endFrame;
        for (i = endFrame; i < totalFrames; i++) {
            int v = (pcm[i * 2] + pcm[i * 2 + 1]) / 2;
            if (v > 48 || v < -48) last = i;
        }
        last += RATE / 50;
        if (last < totalFrames) totalFrames = last;
    }
    loopFrame = (long)loopTick * RATE / 60;

    if (s_mono) {
        enc = malloc(totalFrames);
        for (i = 0; i < totalFrames; i++) {
            int force = (i % RESYNC) == 0 || i == loopFrame;
            enc[i] = enc1((pcm[i * 2] + pcm[i * 2 + 1]) / 2, &prevL, force);
        }
    } else {
        enc = malloc(totalFrames * 2);
        for (i = 0; i < totalFrames; i++) {
            int force = (i % RESYNC) == 0 || i == loopFrame;
            enc[i * 2] = enc1(pcm[i * 2], &prevL, force);
            enc[i * 2 + 1] = enc1(pcm[i * 2 + 1], &prevR, force);
        }
    }
    out = fopen(argv[5], "wb");
    {
        unsigned char h[32];
        unsigned long v[5];
        int k;
        memset(h, 0, 32);
        memcpy(h, "MUS1", 4);
        { int bpf = s_mono ? 1 : 2; v[0] = totalFrames * bpf; v[1] = loopFrame * bpf; v[2] = endFrame * bpf; } v[3] = RATE; v[4] = RESYNC;
        for (k = 0; k < 5; k++) {
            h[4 + k * 4] = v[k] >> 24; h[5 + k * 4] = v[k] >> 16; h[6 + k * 4] = v[k] >> 8; h[7 + k * 4] = v[k];
        }
        fwrite(h, 1, 32, out);
    }
    fwrite(enc, 1, totalFrames * (s_mono ? 1 : 2), out);
    {   /* pad to whole 2048-byte CD blocks: the player reads whole blocks asynchronously */
        long sz = 32 + (long)totalFrames * (s_mono ? 1 : 2);
        while (sz % 2048) { fputc(0, out); sz++; }
    }
    fclose(out);
    if (getenv("WAVOUT")) {
        FILE *w = fopen(getenv("WAVOUT"), "wb");
        unsigned int sz = totalFrames * 4, v;
        fwrite("RIFF", 1, 4, w); v = 36 + sz; fwrite(&v, 4, 1, w); fwrite("WAVEfmt ", 1, 8, w);
        v = 16; fwrite(&v, 4, 1, w); v = 1 | (2 << 16); fwrite(&v, 4, 1, w); v = RATE; fwrite(&v, 4, 1, w);
        v = RATE * 4; fwrite(&v, 4, 1, w); v = 4 | (16 << 16); fwrite(&v, 4, 1, w);
        fwrite("data", 1, 4, w); fwrite(&sz, 4, 1, w); fwrite(pcm, 4, totalFrames, w); fclose(w);
    }
    printf("%s: %ld ticks (%.1fs), loop at %.1fs, %ld bytes\n", argv[4], endTick, endTick / 60.0, loopTick / 60.0, totalFrames * (s_mono ? 1L : 2L));
    return 0;
}
