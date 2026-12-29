/* 3DO audio for the LSL5 port.
   mixer8x2.dsp:  Input0/2/6 = three music streams (dcsqxdvarmono.dsp, mono 16 kHz SDX2, fed by
                  SoundSpoolers from MUSIC.PAK), Input4/5 = two varmono8.dsp voices for the
                  game's digital sound effects.

   Music streaming on a real drive: every read that doesn't continue the last
   one costs a seek (hundreds of ms).  So all music is in one file, there is
   only ever ONE music read in flight (big, block-aligned, for the stream with
   the least queued), no block is read twice, and the game loop never waits
   for a music read. */
#include "types.h"
#include "audio.h"
#include "soundspooler.h"
#include "kernel.h"
#include "mem.h"
#include "stdio.h"
#include "io.h"
#include "item.h"
#include "filefunctions.h"
#include "filesystem.h"
#include "string.h"
#include "../src/sci.h"

#define MUS_GAIN  0x2200
#define SFX_GAIN  0x1A00
#define NIN       8
#define NBUF      5
#define BUFSZ     12288
#define RD_MIN    (2 * BUFSZ)      /* smallest read worth a seek */
#define RD_MAX    (3 * BUFSZ)
#define NVOICE    2

static int s_ok;
u32 g_adbg[4];
static Item s_mixer;
static Item s_gainL[NIN], s_gainR[NIN];

typedef struct {
    Item ins, freq;
    SoundSpooler *sspl;
    char *buf[NBUF];
    int busy[NBUF];
    int fillIdx;                 /* buffer being filled (-1 none) */
    s32 fillGot;
    u32 base;                    /* song's first byte in MUSIC.PAK */
    u32 pos, loopB, endB, totalB;
    int loop, on, paused, started, eof, gen, num, hcWant;
} MusStream;
#define BLK 2048
#define STAGESZ (RD_MAX + 2 * BLK)
static MusStream s_st[MUSIC_STREAMS];
/* mixer inputs: streams on Input0/2/6 (4/5 are sfx) */
#define ST_IN(st) ((st) < 2 ? (st) * 2 : 6)

/* MUSIC.PAK: one file, one IOReq, one read at a time */
typedef struct { u32 num, block, totalB, loopB, endB; } PakEnt;
static PakEnt *s_pak;
static int s_pakN;
static u32 s_pakRate;
static Item s_file = -1, s_io = -1;
static char *s_stage;
static int s_rdSt = -1, s_rdGen;  /* stream the read in flight is for */
static u32 s_rdSkip, s_rdLen;     /* bytes to skip / use in the stage buffer */

static Item s_sfxIns[NVOICE], s_sfxFreq[NVOICE], s_sfxSmp[NVOICE], s_sfxAtt[NVOICE];
static u8 *s_sfxMem[NVOICE];
static u32 s_sfxMemLen[NVOICE];

/* user data = stream * 16 + buffer + 1 */
static s32 buf_func(SoundSpooler *sspl, SoundBufferNode *sbn, s32 msg)
{
    int u = (int)(long)ssplGetUserData(sspl, sbn) - 1, st = u >> 4, idx = u & 15;
    if (u >= 0 && st < MUSIC_STREAMS && idx < NBUF && (msg == SSPL_SBMSG_COMPLETE || msg == SSPL_SBMSG_ABORT))
        s_st[st].busy[idx] = 0;
    return 0;
}

static void pak_open(void);

static void set_gain(int input, int l, int r)
{
    if (s_gainL[input] > 0) TweakKnob(s_gainL[input], l);
    if (s_gainR[input] > 0) TweakKnob(s_gainR[input], r);
}

void plat_audio_init(void)
{
    int i;
    char name[16];
    if (OpenAudioFolio() < 0) return;
    s_mixer = LoadInstrument("mixer8x2.dsp", 0, 100);
    if (s_mixer < 0) return;
    for (i = 0; i < NIN; i++) {
        sprintf(name, "LeftGain%d", i);  s_gainL[i] = GrabKnob(s_mixer, name);
        sprintf(name, "RightGain%d", i); s_gainR[i] = GrabKnob(s_mixer, name);
    }
    for (i = 0; i < NIN; i++) set_gain(i, 0, 0);
    StartInstrument(s_mixer, NULL);

    for (i = 0; i < MUSIC_STREAMS; i++) {
        MusStream *m = &s_st[i];
        int b;
        m->ins = LoadInstrument("dcsqxdvarmono.dsp", 0, 100);
        if (m->ins < 0) continue;
        sprintf(name, "Input%d", ST_IN(i)); ConnectInstruments(m->ins, "Output", s_mixer, name);
        m->freq = GrabKnob(m->ins, "Frequency");
#ifdef AUTOTEST
        printf("music ins %d: ins %ld freq %ld\n", i, (long)m->ins, (long)m->freq);
#endif
        m->sspl = ssplCreateSoundSpooler(NBUF, m->ins);
        if (m->sspl) ssplSetSoundBufferFunc(m->sspl, buf_func);
        for (b = 0; b < NBUF; b++) m->buf[b] = (char *)AllocMem(BUFSZ, MEMTYPE_AUDIO);
        m->fillIdx = -1;
    }
    pak_open();
    for (i = 0; i < NVOICE; i++) {
        s_sfxIns[i] = LoadInstrument("varmono8.dsp", 0, 100);
        if (s_sfxIns[i] < 0) continue;
        sprintf(name, "Input%d", 4 + i);
        ConnectInstruments(s_sfxIns[i], "Output", s_mixer, name);
        s_sfxFreq[i] = GrabKnob(s_sfxIns[i], "Frequency");
    }
    s_ok = 1;
}

/* ---------------- sound effects ---------------- */

static void sfx_free(int v)
{
    if (s_sfxIns[v] > 0) StopInstrument(s_sfxIns[v], NULL);
    if (s_sfxAtt[v] > 0) DetachSample(s_sfxAtt[v]);
    if (s_sfxSmp[v] > 0) UnloadSample(s_sfxSmp[v]);
    if (s_sfxMem[v]) FreeMem(s_sfxMem[v], (s32)s_sfxMemLen[v]);
    s_sfxAtt[v] = 0; s_sfxSmp[v] = 0; s_sfxMem[v] = NULL; s_sfxMemLen[v] = 0;
}

int plat_sfx_play(int v, const u8 *pcm, u32 len, int rate, int vol, int loop)
{
    u32 i;
    s32 f;
    if (!s_ok || v < 0 || v >= NVOICE || s_sfxIns[v] <= 0 || !len) return 0;
    sfx_free(v);
    s_sfxMem[v] = (u8 *)AllocMem((s32)len, MEMTYPE_AUDIO);
    if (!s_sfxMem[v]) return 0;
    s_sfxMemLen[v] = len;
    for (i = 0; i < len; i++) s_sfxMem[v][i] = (u8)(pcm[i] ^ 0x80);   /* unsigned -> signed */
    if (loop)
        s_sfxSmp[v] = CreateSampleVA(AF_TAG_ADDRESS, s_sfxMem[v], AF_TAG_FRAMES, len, AF_TAG_CHANNELS, 1,
                                     AF_TAG_WIDTH, 1, AF_TAG_SUSTAINBEGIN, 0, AF_TAG_SUSTAINEND, len, TAG_END);
    else
        s_sfxSmp[v] = CreateSampleVA(AF_TAG_ADDRESS, s_sfxMem[v], AF_TAG_FRAMES, len, AF_TAG_CHANNELS, 1,
                                     AF_TAG_WIDTH, 1, TAG_END);
    if (s_sfxSmp[v] < 0) { s_sfxSmp[v] = 0; sfx_free(v); return 0; }
    s_sfxAtt[v] = AttachSample(s_sfxIns[v], s_sfxSmp[v], NULL);
    if (s_sfxAtt[v] < 0) { s_sfxAtt[v] = 0; sfx_free(v); return 0; }
    f = (s32)rate * 0x8000L / 44100L;
    if (f > 0xFFFF) f = 0xFFFF;
    if (s_sfxFreq[v] > 0) TweakKnob(s_sfxFreq[v], f);
    set_gain(4 + v, SFX_GAIN * vol / 127, SFX_GAIN * vol / 127);
    StartInstrument(s_sfxIns[v], NULL);
    return 1;
}

void plat_sfx_stop(int v)
{
    if (!s_ok || v < 0 || v >= NVOICE) return;
    sfx_free(v);
}

void plat_sfx_volume(int v, int vol)
{
    if (!s_ok || v < 0 || v >= NVOICE) return;
    set_gain(4 + v, SFX_GAIN * vol / 127, SFX_GAIN * vol / 127);
}

/* ---------------- music streams ---------------- */

static u32 rd32(const u8 *p) { return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3]; }

static void pak_open(void)
{
    FILE *f;
    u8 h[16];
    int i;
    f = fopen("$boot/lsl5data/MUSIC.PAK", "r");
    if (!f) return;
    if (fread(h, 1, 16, f) == 16 && !memcmp(h, "MPAK", 4)) {
        s_pakN = (int)rd32(h + 4);
        s_pakRate = rd32(h + 8);
        s_pak = (PakEnt *)AllocMem(s_pakN * (s32)sizeof(PakEnt), MEMTYPE_ANY);
        for (i = 0; s_pak && i < s_pakN; i++) {
            u8 e[20];
            if (fread(e, 1, 20, f) != 20) { s_pakN = i; break; }
            s_pak[i].num = rd32(e); s_pak[i].block = rd32(e + 4); s_pak[i].totalB = rd32(e + 8);
            s_pak[i].loopB = rd32(e + 12); s_pak[i].endB = rd32(e + 16);
        }
    }
    fclose(f);
    if (!s_pak || !s_pakN) return;
    s_file = OpenDiskFile("$boot/lsl5data/MUSIC.PAK");
    if (s_file < 0) { s_file = -1; return; }
    s_io = CreateIOReq(NULL, 0, s_file, 0);
    if (s_io < 0) s_io = -1;
    s_stage = (char *)AllocMem(STAGESZ, MEMTYPE_DMA);
    if (!s_stage && s_io >= 0) { DeleteIOReq(s_io); s_io = -1; }
#ifdef AUTOTEST
    printf("pak %d songs rate %lu file %ld io %ld\n", s_pakN, (unsigned long)s_pakRate, (long)s_file, (long)s_io);
#endif
}

static PakEnt *pak_find(int num)
{
    int lo = 0, hi = s_pakN - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        if ((int)s_pak[mid].num == num) return &s_pak[mid];
        if ((int)s_pak[mid].num < num) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

static void stream_reset(MusStream *m)
{
    int i;
    if (m->sspl && m->started) {
        ssplAbort(m->sspl, NULL);
        ssplStopSpooler(m->sspl);
    }
    for (i = 0; i < NBUF; i++) m->busy[i] = 0;
    m->started = 0;
    m->fillIdx = -1; m->fillGot = 0;
}

void plat_music_stop(int st)
{
    MusStream *m;
    if (!s_ok || st < 0 || st >= MUSIC_STREAMS) return;
    m = &s_st[st];
    stream_reset(m);
    m->gen++;                    /* a read in flight for it is dropped when it lands */
    m->on = 0; m->paused = 0;
}

static int io_done(void)
{
    IOReq *r = (IOReq *)LookupItem(s_io);
    return !r || (r->io_Flags & IO_DONE);
}

static void spool(MusStream *m, int st)
{
    int i = m->fillIdx;
    s32 n = m->fillGot;
    m->fillIdx = -1; m->fillGot = 0;
    if (n <= 0) return;
    if (n & 1) m->buf[i][n++] = 0;   /* spooler wants whole 16-bit words; 0 = silence */
    {
        s32 r = ssplSpoolData(m->sspl, m->buf[i], n, (void *)(long)(st * 16 + i + 1));
        if (r > 0) m->busy[i] = 1; else g_adbg[3]++;
    }
}

static int nbusy(MusStream *m)
{
    int k, nb = 0;
    for (k = 0; k < NBUF; k++) nb += m->busy[k];
    return nb;
}

/* bytes of buffer space not queued or being filled */
static s32 space(MusStream *m)
{
    s32 n = (s32)(NBUF - nbusy(m)) * BUFSZ;
    if (m->fillIdx >= 0) n -= m->fillGot;
    return n;
}

static void push(MusStream *m, int st, const char *src, s32 n)
{
    while (n > 0) {
        s32 c;
        if (m->fillIdx < 0) {
            int i;
            for (i = 0; i < NBUF; i++) if (!m->busy[i]) break;
            if (i == NBUF) { g_adbg[1]++; return; }    /* can't happen: reads fit space() */
            m->fillIdx = i; m->fillGot = 0;
        }
        c = BUFSZ - m->fillGot;
        if (c > n) c = n;
        memcpy(m->buf[m->fillIdx] + m->fillGot, src, (u32)c);
        m->fillGot += c; src += c; n -= c;
        if (m->fillGot >= BUFSZ) spool(m, st);
    }
}

/* where the next read for m starts; handles the loop jump and the end */
static u32 stream_limit(MusStream *m)
{
    for (;;) {
        u32 limit = m->loop ? m->endB : m->totalB;
        if (m->pos < limit) return limit;
        if (m->loop && m->endB > m->loopB) { m->pos = m->loopB; continue; }
        m->eof = 1;
        return 0;
    }
}

static void hc_store_bytes(int num, MusStream *m, const char *d, u32 len);

static void read_landed(void)
{
    IOReq *r = (IOReq *)LookupItem(s_io);
    int st = s_rdSt;
    MusStream *m = &s_st[st];
    s_rdSt = -1;
    if (s_rdGen != m->gen || !m->on) return;         /* stopped/restarted meanwhile */
    if (!r || r->io_Error < 0) { m->eof = 1; if (m->fillIdx >= 0) spool(m, st); return; }
    push(m, st, s_stage + s_rdSkip, (s32)s_rdLen);
    if (m->hcWant) {                                  /* first read of a fresh start */
        hc_store_bytes(m->num, m, s_stage + s_rdSkip, s_rdLen);
        m->hcWant = 0;
    }
    {   /* a short loop that this read held whole: repeat it from memory
           instead of a seek per pass */
        u32 from = m->pos;
        m->pos += s_rdLen;
        if (m->loop && m->pos == m->endB && from <= m->loopB && m->endB > m->loopB) {
            u32 ll = m->endB - m->loopB;
            const char *lp = s_stage + s_rdSkip + (m->loopB - from);
            while ((u32)space(m) >= ll) push(m, st, lp, (s32)ll);
        }
    }
    if (!stream_limit(m) && m->fillIdx >= 0) spool(m, st);   /* the tail of the song */
}

static int start_read(int st)
{
    MusStream *m = &s_st[st];
    IOInfo info;
    u32 limit, at, a0, a1, end, want;
    limit = stream_limit(m);
    if (!limit) return 0;
    want = (u32)space(m);
    if (want > RD_MAX) want = RD_MAX;
    at = m->base + m->pos;
    a0 = at & ~(u32)(BLK - 1);
    a1 = (at + want) & ~(u32)(BLK - 1);              /* stop on a block boundary... */
    end = m->base + limit;
    if (a1 >= end) a1 = end;                         /* ...or at the song's end */
    if (a1 <= at) return 0;
    s_rdSkip = at - a0;
    s_rdLen = a1 - at;
    memset(&info, 0, sizeof(info));
    info.ioi_Command = CMD_READ;
    info.ioi_Offset = (s32)(a0 / BLK);
    info.ioi_Recv.iob_Buffer = s_stage;
    info.ioi_Recv.iob_Len = (s32)(((a1 + BLK - 1) & ~(u32)(BLK - 1)) - a0);
    if (SendIO(s_io, &info) < 0) { m->eof = 1; return 0; }
    s_rdSt = st; s_rdGen = m->gen;
    return 1;
}

/* the stream that most needs data and has room for a worthwhile read */
static int pick_stream(void)
{
    int st, best = -1;
    s32 bestQ = 0x7FFFFFFF;
    for (st = 0; st < MUSIC_STREAMS; st++) {
        MusStream *m = &s_st[st];
        s32 room, q, left;
        u32 limit;
        if (!m->on || m->paused || m->eof) continue;
        limit = stream_limit(m);
        if (!limit) { if (m->fillIdx >= 0) spool(m, st); continue; }
        room = space(m);
        left = m->loop ? 0x7FFFFFFF : (s32)(limit - m->pos);
        if (room < RD_MIN && room < left) continue;
        q = (s32)nbusy(m) * BUFSZ + (m->fillIdx >= 0 ? m->fillGot : 0);
        if (q < bestQ) { bestQ = q; best = st; }
    }
    return best;
}

void plat_audio_service(void)
{
    int st, guard;
    if (!s_ok) return;
    for (st = 0; st < MUSIC_STREAMS; st++) {
        MusStream *m = &s_st[st];
        s32 sig;
        if (!m->sspl) continue;
        sig = GetCurrentSignals() & m->sspl->sspl_SignalMask;
        if (sig) { WaitSignal(sig); ssplProcessSignals(m->sspl, sig, NULL); }
    }
    if (s_io < 0) return;
    for (guard = 0; guard < 2; guard++) {
        if (s_rdSt >= 0) {
            if (!io_done()) break;                   /* never wait for the disc here */
            read_landed();
        }
        st = pick_stream();
        if (st < 0 || !start_read(st)) break;
    }
    for (st = 0; st < MUSIC_STREAMS; st++) {
        MusStream *m = &s_st[st];
        int nb;
        if (!m->on || !m->sspl) continue;
        nb = nbusy(m);
        if (!m->started && !m->paused) {
            /* start once ~1.5 s is queued (or the whole short clip) */
            if (nb && (nb >= 2 || m->eof)) { ssplStartSpooler(m->sspl, 0x7FFF); m->started = 1; }
        }
        if (m->eof && nb == 0 && m->fillIdx < 0 && s_rdSt != st) plat_music_stop(st);
    }
    g_adbg[2] = nbusy(&s_st[0]);
}

/* Head cache: the start of recently started clips.  Short sounds that are
   replayed constantly (the airport footsteps alternate two clips every few
   frames) start from memory with no disc access at all. */
#define HC_N   4
#define HC_LEN 16384
typedef struct { int num; u32 len, stamp; char *data; } HeadCache;
static HeadCache s_hc[HC_N];
static u32 s_hcStamp;

static HeadCache *hc_find(int num)
{
    int i;
    for (i = 0; i < HC_N; i++)
        if (s_hc[i].data && s_hc[i].num == num) { s_hc[i].stamp = ++s_hcStamp; return &s_hc[i]; }
    return NULL;
}

static void hc_store_bytes(int num, MusStream *m, const char *d, u32 len)
{
    int i, lru = 0;
    u32 limit = m->loop ? m->endB : m->totalB;
    if (m->loop && m->endB < HC_LEN) return;          /* would wrap inside the head */
    if (len > limit) len = limit;
    if (len > HC_LEN) len = HC_LEN;
    if (len < HC_LEN && len < limit) return;          /* partial head: not worth it */
    for (i = 0; i < HC_N; i++) if (s_hc[i].stamp < s_hc[lru].stamp) lru = i;
    if (!s_hc[lru].data) s_hc[lru].data = (char *)AllocMem(HC_LEN, MEMTYPE_ANY);
    if (!s_hc[lru].data) return;
    memcpy(s_hc[lru].data, d, len);
    s_hc[lru].num = num; s_hc[lru].len = len;
    s_hc[lru].stamp = ++s_hcStamp;
}

static int music_play_impl(int st, int num, u32 startTick, int vol, int loop);
int plat_music_play(int st, int num, u32 startTick, int vol, int loop)
{
#ifdef AUTOTEST
    u32 t0 = plat_ms();
    int r = music_play_impl(st, num, startTick, vol, loop);
    printf("music_play st%d #%d took %lu ms\n", st, num, (unsigned long)(plat_ms() - t0));
    return r;
#else
    return music_play_impl(st, num, startTick, vol, loop);
#endif
}
static int music_play_impl(int st, int num, u32 startTick, int vol, int loop)
{
    u32 off;
    MusStream *m;
    PakEnt *e;
    if (!s_ok || st < 0 || st >= MUSIC_STREAMS || !s_st[st].sspl || s_io < 0) return 0;
    m = &s_st[st];
    g_adbg[0]++;
    plat_music_stop(st);
    e = pak_find(num);
    if (!e) return 0;
    m->base = e->block * BLK;
    m->totalB = e->totalB; m->loopB = e->loopB; m->endB = e->endB;
    m->loop = loop; m->num = num; m->hcWant = 0;
    if (m->freq > 0) TweakKnob(m->freq, (s32)(s_pakRate * 0x8000UL / 44100UL));
    /* position: rate/60 bytes per tick (mono, 1 byte per sample) */
    off = startTick * s_pakRate / 60;
    if (loop && m->endB > m->loopB && off >= m->endB) off = m->loopB + (off - m->endB) % (m->endB - m->loopB);
    off &= ~(u32)4095;           /* land on a resync point (absolute SDX2 byte) */
    if (off >= m->totalB) return 1;
    m->pos = off;
    m->eof = 0; m->on = 1; m->paused = 0; m->started = 0;
    m->fillIdx = -1; m->fillGot = 0;
    plat_music_volume(st, vol);
    if (off == 0) {
        HeadCache *hc = hc_find(num);
        if (hc) {
#ifdef AUTOTEST
            printf("head hit #%d len %lu at %lu\n", num, (unsigned long)hc->len, (unsigned long)plat_ticks());
#endif
            push(m, st, hc->data, (s32)hc->len);
            m->pos = hc->len;
            if (!stream_limit(m) && m->fillIdx >= 0) spool(m, st);
            if (m->fillIdx >= 0) spool(m, st);   /* all of it queued now */
            if (nbusy(m)) { ssplStartSpooler(m->sspl, 0x7FFF); m->started = 1; }
        } else
            m->hcWant = 1;
    }
    plat_audio_service();        /* queues a read if the drive is free; never waits */
    return 1;
}

void plat_music_volume(int st, int vol)
{
    if (st < 0 || st >= MUSIC_STREAMS) return;
    set_gain(ST_IN(st), MUS_GAIN * vol / 127, MUS_GAIN * vol / 127);
}

void plat_music_pause(int st, int p)
{
    MusStream *m;
    if (!s_ok || st < 0 || st >= MUSIC_STREAMS) return;
    m = &s_st[st];
    if (!m->sspl || !m->on) return;
    if (p && !m->paused) { if (m->started) ssplPause(m->sspl); m->paused = 1; }
    else if (!p && m->paused) { if (m->started) ssplResume(m->sspl); m->paused = 0; }
}

int plat_music_playing(int st) { return st >= 0 && st < MUSIC_STREAMS && s_st[st].on; }
