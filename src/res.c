/* Resource manager: loads flattened patch files "<num>.<EXT>" with an LRU cache. */
#include <string.h>
#include <stdio.h>
#include "sci.h"

static const char *s_ext[RES_NTYPES] = {
    "V56", "P56", "SCR", "TEX", "SND", "MEM", "VOC", "FON", "CUR", "PAT", "BIT", "PAL"
};

#define CACHE_SLOTS 160
typedef struct {
    int type, num;
    Res res;
    u32 stamp;
    int valid, pinned;
} Slot;

/* resources of the control panel and the save/restore dialogs: once loaded
   they stay, so opening those never waits on (or fails for) a disc load
   when memory is tight.  Scripts 990 SAVE, 993 FILE, 934 SLIDEICON
   (GameControls, sliders); views 990 icon bar, 995 control panel; the
   fonts they use.  About 37KB. */
static int is_pinned(int type, int num)
{
    if (type == RES_SCRIPT) return num == 990 || num == 993 || num == 934;
    if (type == RES_VIEW) return num == 990 || num == 995;
    if (type == RES_FONT) return num == 0 || num == 1 || num == 4 || num == 999;
    return 0;
}

static Slot s_cache[CACHE_SLOTS];
static u32 s_stamp;
static Slot *s_last;
static u32 s_bytes;
#ifndef RES_BUDGET
#define RES_BUDGET (900UL * 1024UL)
#endif

/* negative cache for missing files */
static u8 s_missing[RES_NTYPES][128];

void res_init(void)
{
    memset(s_cache, 0, sizeof(s_cache));
    memset(s_missing, 0, sizeof(s_missing));
    s_bytes = 0;
}

static void slot_free(Slot *s)
{
    static unsigned s_nfreed;
    if (s->valid) {
        s_bytes -= s->res.size;
        plat_free(s->res.raw);
        s->valid = 0;
        if (!(++s_nfreed & 7)) plat_audio_service();   /* long eviction runs */
    }
}

static void evict_for(u32 need)
{
    while (s_bytes + need > RES_BUDGET) {
        int i, best = -1;
        u32 bs = 0xFFFFFFFFUL;
        for (i = 0; i < CACHE_SLOTS; i++) {
            if (s_cache[i].valid && !s_cache[i].pinned && s_cache[i].stamp < bs) {
                bs = s_cache[i].stamp; best = i;
            }
        }
        if (best < 0) break;
        slot_free(&s_cache[best]);
    }
}

/* free the least recently used resource to make room for a non-resource
   allocation; keeps the two newest (callers copy from a just-fetched one).
   Returns 0 when nothing more can go. */
int res_evict_lru(void)
{
    int i, best = -1, n = 0;
    u32 bs = 0xFFFFFFFFUL, top1 = 0, top2 = 0;
    for (i = 0; i < CACHE_SLOTS; i++)
        if (s_cache[i].valid) {
            u32 st = s_cache[i].stamp;
            n++;
            if (st > top1) { top2 = top1; top1 = st; } else if (st > top2) top2 = st;
        }
    if (n <= 2) return 0;
    for (i = 0; i < CACHE_SLOTS; i++)
        if (s_cache[i].valid && !s_cache[i].pinned && s_cache[i].stamp < bs && s_cache[i].stamp != top1 && s_cache[i].stamp != top2) {
            bs = s_cache[i].stamp; best = i;
        }
    if (best < 0)   /* only pinned ones left: better than failing the allocation */
        for (i = 0; i < CACHE_SLOTS; i++)
            if (s_cache[i].valid && s_cache[i].stamp < bs && s_cache[i].stamp != top1 && s_cache[i].stamp != top2) {
                bs = s_cache[i].stamp; best = i;
            }
    if (best < 0) return 0;
    slot_free(&s_cache[best]);
    return 1;
}

static int is_missing(int type, int num)
{
    if (num < 0 || num >= 1024) return 0;
    return (s_missing[type][num >> 3] >> (num & 7)) & 1;
}
static void set_missing(int type, int num)
{
    if (num < 0 || num >= 1024) return;
    s_missing[type][num >> 3] |= (u8)(1 << (num & 7));
}

/* Console-version script patches (file offsets, verified against the
   original bytes before applying). */
typedef struct { int num; u32 off; int len; u8 from[12], to[12]; } ScrPatch;
static const ScrPatch s_patches[] = {
    /* Game::init (0): skip the developers' "Where to, Larry/Patti?" room
       menu and (= debugging TRUE), as the shipped game did: the
       (GameIsRestarting) else-branch bnt jumps straight past it, so a new
       game starts in room 100 with the debug keys off */
    { 0, 0x5DB, 3, { 0x30, 0x0C, 0x00 }, { 0x30, 0x14, 0x01 } },
    /* end of the credits (110): (TPrint 110 1) "An East Coast meeting..."
       -> callk StartupRestoreTPrint, so the restore offer comes first */
    { 110, 0x382, 3, { 0x45, 0x0E, 0x04 }, { 0x43, 0x7C, 0x04 } },
    /* Mob Boss office (120), where the story starts after logo and title:
       (SetFFRoom 155) -> callk StartupRestore 155, which also offers the
       restore dialog once per power-on when saves exist */
    { 120, 0xA9, 7, { 0x78, 0x38, 0x9B, 0x00, 0x45, 0x0D, 0x02 },
                    { 0x78, 0x38, 0x9B, 0x00, 0x43, 0x7F, 0x02 } },
    /* Mr. Bigg close-up (130): the sunburst palette cycle steps every 32
       talker cycles, which is CPU-bound (~8 steps/s on a fast PC, under 2 on
       the 3DO); step every 4 instead:  ldi 32 -> ldi 4 before mod */
    { 130, 0x2EE, 3, { 0x20, 0x0A, 0x18 }, { 0x04, 0x0A, 0x18 } },
    /* control panel Restore: (if (< curRoomNum 160) password room) -> never;
       go straight to the restore dialog */
    { 0, 0x25EC + 1, 3, { 0xA0, 0x00, 0x22 }, { 0x00, 0x00, 0x22 } },
    /* save dialog: the name box gets a fresh "Save N - Place" instead of the
       newest save's name (callk StrCpy -> callk SaveDefaultName) */
    { 990, 0x7C, 3, { 0x43, 0x47, 0x04 }, { 0x43, 0x7E, 0x04 } },
    /* touch-tone keypad (020) on the airport ATM (258): the PC version draws
       its buttons as symbols from the brochure (copy protection).  Use the
       normal digit buttons instead:  (if (== curRoomNum 258) ...) in
       PushButton init -> compare against an impossible room number */
    { 20, 0x855, 4, { 0x34, 0x02, 0x01, 0x1A }, { 0x34, 0xFF, 0xFF, 0x1A } },
    /* password room (155), where the intro ends and skips land: drop the
       PC-only password questions; ask "restore a saved game?" only when
       there is one.  After (LoadPassword):
         push0 / callk HaveSaves 0 / bnt -> (DisposeScript FILE) at 0xFE /
         jmp -> (DrawPic pCopyProtOpen) + restore question at 0xC6 */
    { 155, 0x1D, 10,
      { 0x7A, 0x5B, 0x02, 0x0A, 0x36, 0x72, 0xFE, 0x02, 0x36, 0x43 },
      { 0x76, 0x43, 0x7D, 0x00, 0x30, 0xDA, 0x00, 0x32, 0x9F, 0x00 } },
};

static void apply_patches(int type, int num, u8 *buf, u32 len)
{
    unsigned i;
#ifndef TDO
    if (DBG_ENV("NOPATCH")) return;
#endif
    if (type != RES_SCRIPT) return;
    for (i = 0; i < sizeof(s_patches) / sizeof(s_patches[0]); i++) {
        const ScrPatch *p = &s_patches[i];
#if defined(AUTOTEST) || !defined(TDO)
        /* test builds keep the developers' room menu for scripted runs
           (3DO AUTOTEST builds; PC builds with ROOMMENU set) */
        if (p->num == 0 && p->off == 0x5DB) {
#ifdef AUTOTEST
            continue;
#else
            if (DBG_ENV("ROOMMENU")) continue;
#endif
        }
#endif
        if (p->num == num && p->off + p->len <= len && !memcmp(buf + p->off, p->from, p->len))
            memcpy(buf + p->off, p->to, p->len);
    }
}

Res *res_get(int type, int num)
{
    int i, free_i = -1;
    char name[32];
    u8 *buf;
    u32 len, hdr;
    Slot *s;

    if (type < 0 || type >= RES_NTYPES) return NULL;
    if (s_last && s_last->valid && s_last->type == type && s_last->num == num) return &s_last->res;
    {
        static short s_hidx[256];
        int h = (num * 7 + type) & 255;
        s = &s_cache[s_hidx[h]];
        if (s->valid && s->type == type && s->num == num) { s->stamp = ++s_stamp; s_last = s; return &s->res; }
        for (i = 0; i < CACHE_SLOTS; i++)
            if (s_cache[i].valid && s_cache[i].type == type && s_cache[i].num == num) { s_hidx[h] = (short)i; break; }
    }
    for (i = 0; i < CACHE_SLOTS; i++) {
        if (s_cache[i].valid) {
            if (s_cache[i].type == type && s_cache[i].num == num) {
                s_cache[i].stamp = ++s_stamp;
                s_last = &s_cache[i];
                return &s_cache[i].res;
            }
        } else if (free_i < 0) free_i = i;
    }
    if (is_missing(type, num)) return NULL;
    sprintf(name, "%d.%s", num, s_ext[type]);
    kernel_before_load();
    plat_audio_service();
    buf = plat_load_file(name, &len);
    plat_audio_service();
    if (!buf) { set_missing(type, num); return NULL; }
    if (len < 2) { plat_free(buf); set_missing(type, num); return NULL; }
    apply_patches(type, num, buf, len);
    hdr = 2 + buf[1];
    if (hdr > len) hdr = 2;
    evict_for(len);
    if (free_i < 0) {
        /* evict LRU slot */
        u32 bs = 0xFFFFFFFFUL;
        for (i = 0; i < CACHE_SLOTS; i++)
            if (!s_cache[i].pinned && s_cache[i].stamp < bs) { bs = s_cache[i].stamp; free_i = i; }
        slot_free(&s_cache[free_i]);
    }
    s = &s_cache[free_i];
    s->type = type; s->num = num;
    s->res.raw = buf;
    s->res.data = buf + hdr;
    s->res.size = len - hdr;
    s->stamp = ++s_stamp;
    s->valid = 1;
    s->pinned = is_pinned(type, num);
    s_bytes += s->res.size;
    s_last = s;
    return &s->res;
}

int res_exists(int type, int num)
{
    return res_get(type, num) != NULL;
}

void res_unload(int type, int num)
{
    int i;
    for (i = 0; i < CACHE_SLOTS; i++)
        if (s_cache[i].valid && s_cache[i].type == type && s_cache[i].num == num)
            slot_free(&s_cache[i]);
}

void res_flush(void)
{
    int i;
    for (i = 0; i < CACHE_SLOTS; i++) slot_free(&s_cache[i]);
}
