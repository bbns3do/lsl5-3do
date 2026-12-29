/* DoSound for SCI1: keeps each song's timeline (cues, loops, fades) in the
   interpreter, and drives the platform audio:
     - songs with an embedded digital sample play that sample (sound effects)
     - other songs stream pre-rendered MT-32 music.  There are MUSIC_STREAMS
       streams; when all are busy the lowest-priority song is displaced and
       keeps time silently, taking a stream back (at its current position)
       when one frees up. */
#include <string.h>
#include "vm.h"

#define MAX_SONGS 24
#define MAX_CUES 32

typedef struct {
    u16 obj;
    int num;
    int playing, paused;
    u32 start, pauseAt;
    u32 length, loopTick;
    int ncues, nextCue;
    u32 cueTick[MAX_CUES];
    u8  cueVal[MAX_CUES];
    int vol;
    int stream;      /* music stream index or -1 */
    int fading, fadeFrom, fadeTo, fadeStop;
    u32 fadeStart, fadeDur;
    int prio;
    int digital;
    u32 pcmOff, pcmLen;
    int rate;
    int voice;
} Song;

static Song s_songs[MAX_SONGS];
static Song *s_owner[MUSIC_STREAMS];
static int s_master = 15;
#define NVOICES 2
static Song *s_voiceOwner[NVOICES];

static void song_stop_audio(Song *s);

void snd_init(void)
{
    int k;
    memset(s_songs, 0, sizeof(s_songs));
    memset(s_owner, 0, sizeof(s_owner));
    memset(s_voiceOwner, 0, sizeof(s_voiceOwner));
    for (k = 0; k < MUSIC_STREAMS; k++) plat_music_stop(k);
    for (k = 0; k < NVOICES; k++) plat_sfx_stop(k);
}

static Song *find(u16 obj)
{
    int i;
    for (i = 0; i < MAX_SONGS; i++) if (s_songs[i].obj == obj) return &s_songs[i];
    return NULL;
}

static void song_clear(Song *s, u16 obj)
{
    memset(s, 0, sizeof(*s));
    s->obj = obj;
    s->voice = -1;
    s->stream = -1;
}

static Song *alloc_song(u16 obj)
{
    Song *s = find(obj);
    int i;
    if (s) return s;
    for (i = 0; i < MAX_SONGS; i++) if (!s_songs[i].obj) { s = &s_songs[i]; break; }
    if (!s) { s = &s_songs[0]; song_stop_audio(s); }
    song_clear(s, obj);
    return s;
}

int snd_get_master(void) { return s_master; }
void snd_set_master(int v) { s_master = v < 0 ? 0 : v > 15 ? 15 : v; }

static int eff_vol(Song *s) { return s->vol * s_master / 15; }

/* parse a single SCI1 channel stream; returns end tick, collects cues */
static u32 parse_channel(const u8 *d, u32 n, Song *s, u32 *loopTick)
{
    u32 p = 0, t = 0;
    u8 status = 0;
    while (p < n) {
        u32 delta = 0;
        while (p < n && d[p] == 0xF8) { delta += 240; p++; }
        if (p >= n) break;
        delta += d[p++];
        t += delta;
        if (p >= n) break;
        if (d[p] & 0x80) status = d[p++];
        if (status == 0xFC) return t;
        if (status == 0xF0) { while (p < n && d[p] != 0xF7) p++; p++; continue; }
        switch (status & 0xF0) {
        case 0xC0: {
            u8 v = d[p++];
            if ((status & 0x0F) == 0x0F) {
                if (v == 127) *loopTick = t;
                else if (s->ncues < MAX_CUES) { s->cueTick[s->ncues] = t; s->cueVal[s->ncues] = v; s->ncues++; }
            }
            break;
        }
        case 0xD0: p++; break;
        case 0x80: case 0x90: case 0xA0: case 0xB0: case 0xE0: p += 2; break;
        default: return t;
        }
    }
    return t;
}

static void parse_song(Song *s)
{
    Res *r = res_get(RES_SOUND, s->num);
    const u8 *d, *base;
    u32 best = 0, loopTick = 0;
    int i, j, haveMt32 = 0;
    s->length = 120; s->ncues = 0; s->loopTick = 0; s->digital = 0;
    if (!r) return;
    base = r->data; d = base;
    if (d[0] == 0xF0) d += 8;
    /* walk tracks; use MT-32 (type 12) timing if present, note any digital channel */
    while (*d != 0xFF && d < base + r->size) {
        const u8 *ch = d + 1;
        Song tmp;
        u32 tl = 0, lt = 0;
        int type = d[0];
        memset(&tmp, 0, sizeof(tmp));
        while (*ch != 0xFF && ch < base + r->size) {
            u16 off = LE16(ch + 2), sz = LE16(ch + 4);
            if (off + sz <= r->size && sz > 2) {
                if (base[off] == 0xFE) {
                    if (!s->digital && off + 10 <= r->size) {
                        s->digital = 1;
                        s->rate = LE16(base + off + 2);
                        s->pcmLen = LE16(base + off + 4);
                        s->pcmOff = off + 10;
                        if (s->pcmOff + s->pcmLen > r->size) s->pcmLen = r->size - s->pcmOff;
                    }
                } else {
                    u32 e = parse_channel(base + off + 2, sz - 2, &tmp, &lt);
                    if (e > tl) tl = e;
                }
            }
            ch += 6;
        }
        if ((type == 12 && !haveMt32) || (!haveMt32 && tl > best)) {
            if (type == 12) haveMt32 = 1;
            best = tl; loopTick = lt;
            s->ncues = tmp.ncues;
            memcpy(s->cueTick, tmp.cueTick, sizeof(tmp.cueTick));
            memcpy(s->cueVal, tmp.cueVal, sizeof(tmp.cueVal));
        }
        d = ch + 1;
    }
    for (i = 1; i < s->ncues; i++) {
        u32 t = s->cueTick[i]; u8 v = s->cueVal[i];
        j = i - 1;
        while (j >= 0 && s->cueTick[j] > t) { s->cueTick[j + 1] = s->cueTick[j]; s->cueVal[j + 1] = s->cueVal[j]; j--; }
        s->cueTick[j + 1] = t; s->cueVal[j + 1] = v;
    }
    if (s->digital && s->rate > 0) {
        s->length = s->pcmLen * 60UL / (u32)s->rate + 1;
        s->ncues = 0;
        s->loopTick = 0;
        return;
    }
    s->length = best ? best : 1;
    s->loopTick = loopTick < s->length ? loopTick : 0;
}

/* ---- audio routing ---- */

static void start_stream(Song *s, int st)
{
    u32 el = plat_ticks() - s->start;
    s16 loop = (s16)vm_get_prop(s->obj, S.loopSel);
    if (s_owner[st] && s_owner[st] != s) s_owner[st]->stream = -1;
    s_owner[st] = s;
    s->stream = st;
    if (!plat_music_play(st, s->num, el, eff_vol(s), loop == -1)) { s_owner[st] = NULL; s->stream = -1; }
}

/* give free streams to the best silent (displaced) songs */
static void resume_best(void)
{
    int i, st;
    for (st = 0; st < MUSIC_STREAMS; st++) {
        Song *b = NULL;
        if (s_owner[st]) continue;
        for (i = 0; i < MAX_SONGS; i++) {
            Song *q = &s_songs[i];
            if (!q->obj || !q->playing || q->paused || q->digital || q->stream >= 0) continue;
            if (!b || q->prio > b->prio) b = q;
        }
        if (b) start_stream(b, st);
    }
}

static void song_stop_audio(Song *s)
{
    if (s->digital) {
        if (s->voice >= 0 && s_voiceOwner[s->voice] == s) {
            plat_sfx_stop(s->voice);
            s_voiceOwner[s->voice] = NULL;
        }
        s->voice = -1;
    } else if (s->stream >= 0) {
        int st = s->stream;
        plat_music_stop(st);
        s_owner[st] = NULL;
        s->stream = -1;
        s->playing = 0;
        resume_best();
    }
}

static int song_rank(Song *s)
{
    s16 loop = (s16)vm_get_prop(s->obj, S.loopSel);
    return s->prio * 2 + (loop != -1);
}

static void start_audio(Song *s)
{
    s16 loop = (s16)vm_get_prop(s->obj, S.loopSel);
    if (s->digital) {
        Res *r = res_get(RES_SOUND, s->num);
        int v, oldest = 0;
        if (!r || !s->pcmLen) return;
        for (v = 0; v < NVOICES; v++)
            if (!s_voiceOwner[v] || !s_voiceOwner[v]->playing) break;
        if (v == NVOICES) {
            for (v = 1; v < NVOICES; v++)
                if (s_voiceOwner[v]->start < s_voiceOwner[oldest]->start) oldest = v;
            v = oldest;
        }
        if (s_voiceOwner[v]) s_voiceOwner[v]->voice = -1;
        s_voiceOwner[v] = NULL;
        if (plat_sfx_play(v, r->data + s->pcmOff, s->pcmLen, s->rate, eff_vol(s), loop == -1)) {
            s->voice = v;
            s_voiceOwner[v] = s;
        }
        return;
    }
    {
        int st, low = -1;
        for (st = 0; st < MUSIC_STREAMS; st++)
            if (!s_owner[st] || !s_owner[st]->playing) break;
        if (st == MUSIC_STREAMS) {
            /* all busy: displace the lowest-ranked stream.  Rank = priority,
               with a bonus for one-shot sounds, so a looping song is bumped
               (it keeps time silently and comes back) before a short effect
               is cut off */
            int rs = song_rank(s);
            for (st = 0; st < MUSIC_STREAMS; st++)
                if (low < 0 || song_rank(s_owner[st]) < song_rank(s_owner[low])) low = st;
            if (song_rank(s_owner[low]) > rs) return;   /* lower rank: keep time silently */
            st = low;
        }
        start_stream(s, st);
    }
}

static void apply_volume(Song *s)
{
    if (s->digital) { if (s->voice >= 0 && s_voiceOwner[s->voice] == s) plat_sfx_volume(s->voice, eff_vol(s)); }
    else if (s->stream >= 0) plat_music_volume(s->stream, eff_vol(s));
}

static void finish(Song *s)
{
    song_stop_audio(s);
    s->playing = 0;
    s->fading = 0;
    vm_set_prop(s->obj, S.signal, 0xFFFF);
}

static void update(Song *s)
{
    u16 o = s->obj;
    u32 now = plat_ticks(), el;
    if (!s->playing || s->paused) return;
    if (s->fading && s->fadeStop && now >= s->fadeStart + s->fadeDur) { finish(s); return; }
    el = now - s->start;
    if (s->nextCue < s->ncues && el >= s->cueTick[s->nextCue]) {
        vm_set_prop(o, S.signal, s->cueVal[s->nextCue]);
        s->nextCue++;
        return;
    }
    if (el >= s->length) {
        s16 loop = (s16)vm_get_prop(o, S.loopSel);
        if (loop == -1) {
            s->start = now - s->loopTick;
            s->nextCue = 0;
            while (s->nextCue < s->ncues && s->cueTick[s->nextCue] < s->loopTick) s->nextCue++;
            if (s->digital) start_audio(s);
        } else {
            finish(s);
            return;
        }
    }
    vm_set_prop(o, S.min, (u16)(el / 3600));
    vm_set_prop(o, S.sec, (u16)((el / 60) % 60));
    vm_set_prop(o, S.frame, (u16)(el % 60));
}

void snd_tick(void)
{
    int i;
    u32 now = plat_ticks();
    plat_audio_service();
    for (i = 0; i < MAX_SONGS; i++) {
        Song *s = &s_songs[i];
        if (!s->obj || !s->playing || !s->fading) continue;
        if (now >= s->fadeStart + s->fadeDur) s->vol = s->fadeTo;
        else s->vol = s->fadeFrom + (int)((s32)(s->fadeTo - s->fadeFrom) * (s32)(now - s->fadeStart) / (s32)s->fadeDur);
        apply_volume(s);
        if (now >= s->fadeStart + s->fadeDur) {
            if (s->fadeStop) finish(s);
            else s->fading = 0;
        }
    }
}

u16 k_DoSound(int argc, u16 *argv)
{
    u16 o = argc > 1 ? argv[1] : 0;
    Song *s;
    int i;
    switch (argv[0]) {
    case 0:                          /* MasterVol [vol] */
        if (argc > 1) {
            int old = s_master;
            s_master = argv[1] > 15 ? 15 : argv[1];
            for (i = 0; i < MAX_SONGS; i++) if (s_songs[i].obj && s_songs[i].playing) apply_volume(&s_songs[i]);
            return (u16)old;
        }
        return (u16)s_master;
    case 1: return 1;                /* SoundOn */
    case 3: return 32;               /* NumVoices */
    case 4: return 1;                /* NumDACs */
    case 6:                          /* InitSound */
        if (!vm_is_object(o)) return 0;
        s = alloc_song(o);
        if (s->playing) { song_stop_audio(s); s->playing = 0; }
        s->num = vm_get_prop(o, S.number);
        parse_song(s);
        vm_set_prop(o, S.nodePtr, o);
        return 0;
    case 7:                          /* KillSound */
        s = find(o);
        if (s) { song_stop_audio(s); song_clear(s, 0); }
        return 0;
    case 8:                          /* PlaySound */
        if (!vm_is_object(o)) return 0;
        s = alloc_song(o);
        if (s->playing) song_stop_audio(s);
        if (s->num != vm_get_prop(o, S.number) || !s->length) { s->num = vm_get_prop(o, S.number); parse_song(s); }
        s->playing = 1; s->paused = 0; s->fading = 0;
        s->start = plat_ticks();
        s->nextCue = 0;
        s->vol = vm_get_prop(o, S.vol) & 0x7F;
        s->prio = (s16)vm_get_prop(o, S.priority);
        vm_set_prop(o, S.handle, o);
        vm_set_prop(o, S.signal, 0);
        vm_set_prop(o, S.min, 0); vm_set_prop(o, S.sec, 0); vm_set_prop(o, S.frame, 0);
        start_audio(s);
        return 0;
    case 9:                          /* StopSound */
        s = find(o);
        if (s && s->playing) { song_stop_audio(s); s->playing = 0; s->fading = 0; }
        if (vm_is_object(o)) vm_set_prop(o, S.signal, 0xFFFF);
        return 0;
    case 10: {                       /* PauseSound obj|0 val */
        int val = argc > 2 ? argv[2] : 1;
        for (i = 0; i < MAX_SONGS; i++) {
            Song *q = &s_songs[i];
            if (!q->obj || (o && q->obj != o)) continue;
            if (val && !q->paused) {
                q->paused = 1; q->pauseAt = plat_ticks();
                if (q->stream >= 0) plat_music_pause(q->stream, 1);
            } else if (!val && q->paused) {
                q->paused = 0; q->start += plat_ticks() - q->pauseAt;
                if (q->stream >= 0) plat_music_pause(q->stream, 0);
            }
        }
        if (!val) resume_best();     /* e.g. songs restored from a save */
        return 0;
    }
    case 11:                         /* FadeSound obj target ticks step stop */
        s = find(o);
        if (!s || !s->playing) {
            /* fading a song that isn't playing: signal it done right away, or
               a script waiting for the fade to finish waits forever */
            if (vm_is_object(o)) vm_set_prop(o, S.signal, 0xFFFF);
            return 0;
        }
        {
            int target = argc > 2 ? argv[2] : 0, ticks = argc > 3 ? argv[3] : 10, step = argc > 4 ? argv[4] : 10;
            int stop = argc > 5 ? argv[5] != 0 : 0, steps;
            if (step <= 0) step = 1;
            if (target > 127) target = 127;
            steps = (s->vol > target ? s->vol - target : target - s->vol) / step + 1;
            s->fading = 1;
            s->fadeFrom = s->vol; s->fadeTo = target;
            s->fadeStop = stop && target < s->vol;   /* only when asked; a fade-in never stops */
            s->fadeStart = plat_ticks();
            s->fadeDur = (u32)steps * (u32)ticks / 4 + 1;
            if (s->fadeDur > 180) s->fadeDur = 180;
            vm_set_prop(o, S.vol, (u16)target);
        }
        return 0;
    case 14:                         /* SetVol */
        if (vm_is_object(o) && argc > 2) {
            vm_set_prop(o, S.vol, argv[2]);
            s = find(o);
            if (s) { s->vol = argv[2] & 0x7F; apply_volume(s); }
        }
        return 0;
    case 15:                         /* SetPri */
        if (vm_is_object(o) && argc > 2) {
            vm_set_prop(o, S.priority, argv[2]);
            s = find(o);
            if (s) s->prio = (s16)argv[2];
        }
        return 0;
    case 16: if (vm_is_object(o) && argc > 2) vm_set_prop(o, S.loopSel, argv[2]); return 0;
    case 17:                         /* UpdateCues */
        s = find(o);
        if (s) update(s);
        return 0;
    default:
        return 0;
    }
}

/* ---- save / restore ----
   per song: obj u16, num u16, flags u8 (1 playing, 2 paused), nextCue u8,
   vol u8, prio s8, elapsed u32 */
u32 snd_save(u8 *out, u32 max)
{
    u32 o = 1, now = plat_ticks();
    int i, n = 0;
    for (i = 0; i < MAX_SONGS; i++) {
        Song *s = &s_songs[i];
        u32 el;
        if (!s->obj || !s->playing || s->digital) continue;
        if (s->fading && s->fadeStop) continue;          /* on its way out */
        if (o + 12 > max) break;
        el = (s->paused ? s->pauseAt : now) - s->start;
        out[o] = (u8)s->obj; out[o + 1] = (u8)(s->obj >> 8);
        out[o + 2] = (u8)s->num; out[o + 3] = (u8)(s->num >> 8);
        out[o + 4] = (u8)(1 | (s->paused ? 2 : 0));
        out[o + 5] = (u8)s->nextCue;
        out[o + 6] = (u8)(s->fading ? s->fadeTo : s->vol);
        out[o + 7] = (u8)s->prio;
        out[o + 8] = (u8)el; out[o + 9] = (u8)(el >> 8); out[o + 10] = (u8)(el >> 16); out[o + 11] = (u8)(el >> 24);
        o += 12; n++;
    }
    out[0] = (u8)n;
    return o;
}

/* called after the heap has been restored; songs come back paused and are
   given streams again when the game unpauses them (Game::replay does) */
void snd_restore(const u8 *d, u32 len)
{
    u32 o = 1, now = plat_ticks();
    int i, n = len ? d[0] : 0;
    snd_init();
    for (i = 0; i < n && o + 12 <= len; i++, o += 12) {
        u16 obj = (u16)(d[o] | (d[o + 1] << 8));
        u32 el = (u32)d[o + 8] | ((u32)d[o + 9] << 8) | ((u32)d[o + 10] << 16) | ((u32)d[o + 11] << 24);
        Song *s;
        if (!vm_is_object(obj)) continue;
        s = alloc_song(obj);
        s->num = d[o + 2] | (d[o + 3] << 8);
        parse_song(s);
        s->playing = 1;
        s->nextCue = d[o + 5];
        s->vol = d[o + 6];
        s->prio = (s8)d[o + 7];
        s->start = now - el;
        if (d[o + 4] & 2) { s->paused = 1; s->pauseAt = now; }
        else start_audio(s);
    }
}
