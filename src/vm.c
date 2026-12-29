/* SCI1 (pre-1.1) bytecode virtual machine with a flat 64K heap, like the original. */
#include <string.h>
#include <stdio.h>
#ifndef TDO
#include <stdlib.h>
#endif
#include <setjmp.h>
#include "vm.h"

u8 *g_heap;
Selectors S;
int g_vmTrace;
unsigned long g_statOps, g_statSends, g_statPropScan, g_statMethScan;
int g_restarting;
int g_gameRestarting;

#define HEAP_START 0x0400
#define HEAP_END   0xFFF0
#define STACK_SIZE 0x1400

/* ======================= heap allocator ======================= */
/* block: [u16 size incl. 4-byte header][u16 used] data... */

static void heap_reset(void)
{
    memset(g_heap, 0, 0x10000);
    HW(HEAP_START, HEAP_END - HEAP_START);
    HW(HEAP_START + 2, 0);
}

u16 heap_alloc(u16 size)
{
    u16 p = HEAP_START, need = (u16)(((size + 1) & ~1) + 4);
    if (size == 0) need = 6;
    while (p < HEAP_END) {
        u16 bs = HR(p), used = HR(p + 2);
        if (bs == 0) break;
        if (!used && bs >= need) {
            if (bs - need >= 8) {
                HW(p + need, bs - need);
                HW(p + need + 2, 0);
                HW(p, need);
            }
            HW(p + 2, 1);
            memset(g_heap + p + 4, 0, HR(p) - 4);
            return (u16)(p + 4);
        }
        p = (u16)(p + bs);
    }
    plat_log("heap_alloc(%u) failed: free %u largest %u\n", size, heap_free_total(), heap_largest());
    vm_backtrace();
    plat_fatal("out of heap");
    return 0;
}

void heap_free(u16 a)
{
    u16 p, prev = 0;
    if (a < HEAP_START + 4 || a >= HEAP_END) return;
    a = (u16)(a - 4);
    if (!HR(a + 2)) return;
    HW(a + 2, 0);
    /* coalesce whole heap */
    p = HEAP_START;
    while (p < HEAP_END) {
        u16 bs = HR(p);
        if (bs == 0) break;
        if (prev && !HR(prev + 2) && !HR(p + 2)) {
            HW(prev, HR(prev) + bs);
        } else prev = p;
        p = (u16)(p + bs);
        if (p < (u16)(prev)) break;
    }
}

u16 heap_free_total(void)
{
    u16 p = HEAP_START;
    u32 t = 0;
    while (p < HEAP_END) {
        u16 bs = HR(p);
        if (!bs) break;
        if (!HR(p + 2)) t += bs - 4;
        p = (u16)(p + bs);
    }
    return (u16)(t > 0xFFFF ? 0xFFFF : t);
}

u16 heap_largest(void)
{
    u16 p = HEAP_START, m = 0;
    while (p < HEAP_END) {
        u16 bs = HR(p);
        if (!bs) break;
        if (!HR(p + 2) && bs - 4 > m) m = (u16)(bs - 4);
        p = (u16)(p + bs);
    }
    return m;
}

/* ======================= selectors / classes ======================= */

static char **s_selNames;
static int s_selCount;
static u16 s_classScript[256];
static u16 s_classAddr[256];
static u16 class_noload(int n) { return (n >= 0 && n < 256) ? s_classAddr[n] : 0; }
static int s_classCount;

int vm_find_selector(const char *name)
{
    int i;
    for (i = 0; i < s_selCount; i++)
        if (s_selNames[i] && !strcmp(s_selNames[i], name)) return i;
    return -1;
}

const char *vm_selector_name(int sel)
{
    if (sel >= 0 && sel < s_selCount && s_selNames[sel]) return s_selNames[sel];
    return "?";
}

static void load_selectors(void)
{
    Res *r = res_get(RES_VOCAB, 997);
    int i;
    if (!r) plat_fatal("no selector vocab");
    s_selCount = LE16(r->data) + 1;
    s_selNames = (char **)plat_alloc(sizeof(char *) * s_selCount);
    for (i = 0; i < s_selCount; i++) {
        u16 off = LE16(r->data + 2 + i * 2);
        int len = LE16(r->data + off);
        s_selNames[i] = (char *)plat_alloc(len + 1);
        memcpy(s_selNames[i], r->data + off + 2, len);
        s_selNames[i][len] = 0;
    }
    r = res_get(RES_VOCAB, 996);
    if (!r) plat_fatal("no class vocab");
    s_classCount = r->size / 4;
    if (s_classCount > 256) s_classCount = 256;
    for (i = 0; i < s_classCount; i++) s_classScript[i] = LE16(r->data + i * 4 + 2);
}

#define SEL(f, n) S.f = vm_find_selector(n)
static void resolve_selectors(void)
{
    SEL(species, "species"); SEL(superClass, "superClass"); SEL(info, "-info-"); SEL(name, "name");
    SEL(x, "x"); SEL(y, "y"); SEL(z, "z"); SEL(view, "view"); SEL(loop, "loop"); SEL(cel, "cel");
    SEL(priority, "priority"); SEL(signal, "signal"); SEL(palette, "palette");
    SEL(nsTop, "nsTop"); SEL(nsLeft, "nsLeft"); SEL(nsBottom, "nsBottom"); SEL(nsRight, "nsRight");
    SEL(lsTop, "lsTop"); SEL(lsLeft, "lsLeft"); SEL(lsBottom, "lsBottom"); SEL(lsRight, "lsRight");
    SEL(brTop, "brTop"); SEL(brLeft, "brLeft"); SEL(brBottom, "brBottom"); SEL(brRight, "brRight");
    SEL(underBits, "underBits"); SEL(illegalBits, "illegalBits"); SEL(xStep, "xStep");
    SEL(heading, "heading"); SEL(cycleSpeed, "cycleSpeed"); SEL(moveSpeed, "moveSpeed");
    SEL(doit, "doit"); SEL(del, "delete"); SEL(dispose, "dispose"); SEL(init, "init"); SEL(play, "play"); SEL(replay, "replay"); SEL(restore, "restore");
    SEL(topValue, "topValue"); SEL(bottomValue, "bottomValue"); SEL(helpStr, "helpStr"); SEL(select, "select"); SEL(quitGame, "quitGame"); SEL(setCursor, "setCursor");
    SEL(sliderView, "sliderView"); SEL(minY, "minY"); SEL(maxY, "maxY"); SEL(yStep, "yStep");
    SEL(handleEvent, "handleEvent"); SEL(cue, "cue");
    SEL(type, "type"); SEL(message, "message"); SEL(modifiers, "modifiers"); SEL(claimed, "claimed");
    SEL(number, "number"); SEL(vol, "vol"); SEL(loopSel, "loop"); SEL(handle, "handle"); SEL(min, "min");
    SEL(sec, "sec"); SEL(frame, "frame"); SEL(dataInc, "dataInc"); SEL(nodePtr, "nodePtr"); SEL(flags, "flags");
    SEL(client, "client"); SEL(dx, "dx"); SEL(dy, "dy"); SEL(b_moveCnt, "b-moveCnt"); SEL(b_i1, "b-i1");
    SEL(b_i2, "b-i2"); SEL(b_di, "b-di"); SEL(b_xAxis, "b-xAxis"); SEL(b_incr, "b-incr");
    SEL(xLast, "xLast"); SEL(yLast, "yLast"); SEL(completed, "completed");
    SEL(mover, "mover"); SEL(looper, "looper"); SEL(cycler, "cycler"); SEL(text, "text"); SEL(font, "font");
    SEL(size, "size"); SEL(mode, "mode"); SEL(state, "state"); SEL(value, "value"); SEL(max, "max");
    SEL(cursor, "cursor"); SEL(key, "key"); SEL(top, "top"); SEL(left, "left"); SEL(bottom, "bottom");
    SEL(right, "right"); SEL(elements, "elements"); SEL(mark, "mark"); SEL(back, "back"); SEL(color, "color");
    SEL(style, "style"); SEL(moveDone, "moveDone"); SEL(motionCue, "motionCue"); SEL(points, "points");
    SEL(edgeHit, "edgeHit"); SEL(prevSignal, "prevSignal"); SEL(data, "data");
    SEL(curEvent, "curEvent"); SEL(lastEvent, "lastEvent");
    S.lsl = -1;
}

/* ======================= scripts ======================= */

typedef struct {
    int num;
    u8  *buf;           /* full script image (code lives here) */
    u16 size;
    u16 hbase, hsize;   /* heap copy of object/string/local blocks */
    int nblk;
    u16 boff[64], bsize[64], baddr[64];
    u16 locals, nlocals;
    u16 *exports;       /* raw script offsets */
    int nexports;
    int active;
    int pendingDispose;
} Script;

#define MAX_SCRIPTS 64
static Script s_scripts[MAX_SCRIPTS];
static u16 s_cacheGen = 1;   /* bumped whenever scripts load/unload */

static Script *script_find(int num)
{
    int i;
    for (i = 0; i < MAX_SCRIPTS; i++)
        if (s_scripts[i].buf && s_scripts[i].num == num) return &s_scripts[i];
    return NULL;
}

/* script whose heap portion contains a */
static Script *script_by_addr(u16 a)
{
    int i;
    for (i = 0; i < MAX_SCRIPTS; i++) {
        Script *s = &s_scripts[i];
        if (s->buf && a >= s->hbase && a < (u16)(s->hbase + s->hsize)) return s;
    }
    return NULL;
}

/* translate a script offset to its heap address (0 if not heap-resident) */
static u16 xlate(Script *sc, u16 off)
{
    int i;
    for (i = 0; i < sc->nblk; i++)
        if (off >= sc->boff[i] && off < (u16)(sc->boff[i] + sc->bsize[i]))
            return (u16)(sc->baddr[i] + (off - sc->boff[i]));
    return 0;
}


/* apply load-time fixups to a script's heap blocks in g_heap: relocations,
   absolute method-table pointers, owner slot, species/super pointers.
   (load = 1 also registers classes and may load superclass scripts;
   load = 0 is used to rebuild a save's baseline and never loads anything) */
static void fixup_heap(Script *slot, int slotIdx, int load)
{
    u8 *b = slot->buf;
    u16 p, objs[256];
    u8 objClass[256];
    int nobj = 0, i;
    for (i = 0; i < slot->nblk; i++) {
        u16 t = LE16(b + slot->boff[i]);
        if ((t == 1 || t == 6) && nobj < 256) { objs[nobj] = (u16)(slot->baddr[i] + 12); objClass[nobj] = (u8)(t == 6); nobj++; }
    }
    for (p = 0; p + 2 <= slot->size;) {
        u16 t = LE16(b + p), sz;
        if (t == 0) break;
        sz = LE16(b + p + 2);
        if (t == 8) {
            u16 n = LE16(b + p + 4), k;
            for (k = 0; k < n; k++) {
                u16 off = LE16(b + p + 6 + k * 2);
                u16 at = xlate(slot, off);
                if (at && off >= 4) {
                    u16 v = HR(at), tv = xlate(slot, v);
                    if (tv) HW(at, tv);
                }
            }
        }
        if (sz < 4) break;
        p = (u16)(p + sz);
    }
    for (i = 0; i < nobj; i++) {
        u16 o = objs[i];
        HW(o - 4, o + HR(o - 4));
        HW(o - 6, slotIdx + 1);
        if (objClass[i] && load) {
            u16 cn = HR(o);
            if (cn < 256) s_classAddr[cn] = o;
        }
    }
    for (i = 0; i < nobj; i++) {
        u16 o = objs[i];
        u16 sp = HR(o), su = HR(o + 2);
        u16 (*cls)(int) = load ? vm_class : class_noload;
        if (objClass[i]) {
            HW(o, o);
            HW(o + 2, su == 0xFFFF ? 0 : cls(su));
        } else {
            HW(o, sp == 0xFFFF ? 0 : cls(sp));
            HW(o + 2, su == 0xFFFF ? 0 : cls(su));
        }
    }
}

static Script *script_load(int num)
{
    Script *sc = script_find(num), *slot = NULL;
    Res *r;
    u16 p, objs[256], hsize = 0, hp;
    u8 objClass[256];
    int nobj = 0, i, slotIdx = 0;
    u8 *b;
    if (sc) return sc;
    for (i = 0; i < MAX_SCRIPTS; i++) if (!s_scripts[i].buf) { slot = &s_scripts[i]; slotIdx = i; break; }
    if (!slot) plat_fatal("too many scripts");
#ifndef TDO
    if (num == 258 && getenv("ATMTEST")) { u16 g = vm_globals(); HW(g + 186 * 2, HR(g + 186 * 2) | 0x80); }
#endif
    r = res_get(RES_SCRIPT, num);
    if (!r) { plat_log("script %d not found\n", num); vm_backtrace(); plat_fatal("missing script %d", num); }
    memset(slot, 0, sizeof(*slot));
    slot->num = num;
    slot->size = (u16)r->size;
    slot->buf = (u8 *)plat_alloc(r->size + 2);
    memcpy(slot->buf, r->data, r->size);
    slot->buf[r->size] = 0; slot->buf[r->size + 1] = 0;
    b = slot->buf;
    /* pass 1: measure heap blocks */
    for (p = 0; p + 2 <= slot->size;) {
        u16 t = LE16(b + p), sz;
        if (t == 0) break;
        sz = LE16(b + p + 2);
        if (sz < 4) break;
        if (t == 1 || t == 6 || t == 5 || t == 10) hsize = (u16)(hsize + sz);
        p = (u16)(p + sz);
    }
    slot->hsize = hsize;
    slot->hbase = hsize ? heap_alloc(hsize) : 0;
    hp = slot->hbase;
    /* pass 2: copy heap blocks, record exports/locals/objects */
    for (p = 0; p + 2 <= slot->size;) {
        u16 t = LE16(b + p), sz;
        if (t == 0) break;
        sz = LE16(b + p + 2);
        if (sz < 4) break;
        if (t == 1 || t == 6 || t == 5 || t == 10) {
            if (slot->nblk < 64) {
                slot->boff[slot->nblk] = p; slot->bsize[slot->nblk] = sz; slot->baddr[slot->nblk] = hp;
                slot->nblk++;
            } else plat_fatal("script %d: too many heap blocks", num);
            memcpy(g_heap + hp, b + p, sz);
            if ((t == 1 || t == 6) && nobj < 256) { objs[nobj] = (u16)(hp + 12); objClass[nobj] = (u8)(t == 6); nobj++; }
            if (t == 10) { slot->locals = (u16)(hp + 4); slot->nlocals = (u16)((sz - 4) / 2); }
            hp = (u16)(hp + sz);
        } else if (t == 7) {
            u16 n = LE16(b + p + 4), k;
            int wide = (n * 4 + 6 <= sz);
            slot->nexports = n;
            slot->exports = (u16 *)plat_alloc(sizeof(u16) * (n ? n : 1));
            for (k = 0; k < n; k++) slot->exports[k] = LE16(b + p + 6 + k * (wide ? 4 : 2));
        }
        p = (u16)(p + sz);
    }
    fixup_heap(slot, slotIdx, 1);
    s_cacheGen++;
    if (g_vmTrace) plat_log("loaded script %d: heap %04x+%u code %u (free %u)\n", num, slot->hbase, hsize, slot->size, heap_free_total());
    return slot;
}

static void script_free(Script *sc)
{
    int i;
    s_cacheGen++;
    for (i = 0; i < s_classCount; i++)
        if (s_classAddr[i] >= sc->hbase && s_classAddr[i] < (u16)(sc->hbase + sc->hsize)) s_classAddr[i] = 0;
    if (sc->hbase) heap_free(sc->hbase);
    plat_free(sc->buf);
    if (sc->exports) plat_free(sc->exports);
    memset(sc, 0, sizeof(*sc));
}

void vm_dispose_script(int num)
{
    Script *sc = script_find(num);
    if (!sc || num == 0) return;
    if (sc->active) { sc->pendingDispose = 1; return; }
    script_free(sc);
}

u16 vm_class(int n)
{
    if (n < 0 || n >= s_classCount) { plat_log("bad class %d\n", n); return 0; }
    if (!s_classAddr[n]) {
        script_load(s_classScript[n]);
        if (!s_classAddr[n]) { plat_log("class %d not in script %d\n", n, s_classScript[n]); vm_backtrace(); }
    }
    return s_classAddr[n];
}

/* object export -> heap address */
u16 vm_script_export(int num, int idx)
{
    Script *sc = script_load(num);
    if (idx < 0 || idx >= sc->nexports) { plat_log("bad export %d.%d\n", num, idx); return 0; }
    return sc->exports[idx] ? xlate(sc, sc->exports[idx]) : 0;
}

u16 vm_script_locals(int num, u16 *n)
{
    Script *s = script_find(num);
    if (n) *n = s ? s->nlocals : 0;
    return s ? s->locals : 0;
}

u16 vm_globals(void)
{
    Script *s = script_find(0);
    return s ? s->locals : 0;
}

/* ======================= objects ======================= */

int vm_is_object(u16 a)
{
    if (a < HEAP_START + 8 || a >= HEAP_END) return 0;
    return HR(a - 8) == 0x1234;
}

#define INFO_CLASS 0x8000
#define INFO_CLONE 0x0001

static u16 var_dict(u16 obj, u16 *nvars)
{
    u16 c = obj;
    if (!(HR(obj + 4) & INFO_CLASS)) c = HR(obj);   /* species */
    if (!c) c = obj;
    *nvars = HR(c - 2);
    return (u16)(c + *nvars * 2);
}

/* property index cache: (class var dictionary, selector) -> index */
#define PCACHE 4096
typedef struct { u16 dict, sel, gen; s16 idx; } PEnt;
static PEnt s_pcache[PCACHE];

int vm_prop_index(u16 obj, int sel)
{
    u16 n, d, i, h;
    PEnt *e;
    if (!vm_is_object(obj)) return -1;
    d = var_dict(obj, &n);
    if (n > HR(obj - 2)) n = HR(obj - 2);
    h = (u16)((d ^ (sel * 0x9E5)) & (PCACHE - 1));
    e = &s_pcache[h];
    if (e->dict == d && e->sel == (u16)sel && e->gen == s_cacheGen) {
        if (e->idx < (s16)n) return e->idx;
        return -1;
    }
    g_statPropScan += n;
    e->dict = d; e->sel = (u16)sel; e->gen = s_cacheGen; e->idx = -1;
    for (i = 0; i < n; i++) if (HR(d + i * 2) == (u16)sel) { e->idx = (s16)i; return i; }
    return -1;
}

u16 vm_get_prop(u16 obj, int sel)
{
    int i = vm_prop_index(obj, sel);
    if (i < 0) return 0;
    return HR(obj + i * 2);
}

void vm_set_prop(u16 obj, int sel, u16 v)
{
    int i = vm_prop_index(obj, sel);
    if (i >= 0) HW(obj + i * 2, v);
}

/* returns code offset and owning script, or 0 */
static u16 method_lookup_slow(u16 obj, int sel, Script **psc)
{
    int guard = 0;
    while (obj && guard++ < 64) {
        u16 mt = HR(obj - 4), cnt = HR(mt - 2), i;
        g_statMethScan += cnt;
        for (i = 0; i < cnt; i++)
            if (HR(mt + i * 2) == (u16)sel) {
                Script *sc = script_by_addr(mt);
                if (!sc) return 0;
                *psc = sc;
                return HR(mt + (cnt + 1 + i) * 2);
            }
        obj = HR(obj + 2);
        if (obj && !vm_is_object(obj)) break;
    }
    return 0;
}

/* method cache keyed by (object's method table, its superclass, selector):
   clones share their parent's table, so new clones still hit */
#define MCACHE 512
typedef struct { u16 mt, super, sel, gen, off; Script *sc; } MEnt;
static MEnt s_mcache[MCACHE];

static u16 method_lookup(u16 obj, int sel, Script **psc)
{
    u16 mt = HR(obj - 4), sup = HR(obj + 2), h, off;
    MEnt *e;
    h = (u16)(((mt >> 1) ^ (sup * 7) ^ (sel * 0x9E5)) & (MCACHE - 1));
    e = &s_mcache[h];
    if (e->mt == mt && e->super == sup && e->sel == (u16)sel && e->gen == s_cacheGen) {
        *psc = e->sc;
        return e->off;
    }
    off = method_lookup_slow(obj, sel, psc);
    e->mt = mt; e->super = sup; e->sel = (u16)sel; e->gen = s_cacheGen;
    e->off = off; e->sc = off ? *psc : NULL;
    return off;
}

int vm_responds(u16 obj, int sel)
{
    Script *sc;
    if (!vm_is_object(obj)) return 0;
    return vm_prop_index(obj, sel) >= 0 || method_lookup(obj, sel, &sc) != 0;
}

const char *vm_obj_name(u16 obj)
{
    static char buf[16];
    u16 n;
    if (!vm_is_object(obj)) { sprintf(buf, "<%04x>", obj); return buf; }
    n = vm_get_prop(obj, S.name);
    if (n && n >= HEAP_START) return HSTR(n);
    sprintf(buf, "obj%04x", obj);
    return buf;
}

u16 vm_clone(u16 obj)
{
    u16 nv, a, c;
    if (!vm_is_object(obj)) return 0;
    nv = HR(obj - 2);
    a = heap_alloc((u16)(nv * 2 + 8));
    memcpy(g_heap + a, g_heap + obj - 8, nv * 2 + 8);
    c = (u16)(a + 8);
    if (HR(obj + 4) & INFO_CLASS) HW(c + 2, obj);
    HW(c + 4, (HR(c + 4) & ~INFO_CLASS) | INFO_CLONE);
    return c;
}

void vm_dispose_clone(u16 obj)
{
    if (!vm_is_object(obj)) return;
    if (!(HR(obj + 4) & INFO_CLONE)) return;
    HW(obj - 8, 0);
    heap_free((u16)(obj - 8));
}

/* ======================= interpreter ======================= */

static u16 s_sp, s_stackBase;
static u16 s_acc, s_prev;
static int s_rest;
static jmp_buf s_restartJmp;

typedef struct { Script *sc; u16 self; int sel; const u8 *pc; } BT;
static BT s_bt[256];
static int s_btn;
static int s_curSel = -1;

void vm_backtrace(void)
{
    int i;
    plat_log("--- backtrace (depth %d) acc=%04x sp=%04x ---\n", s_btn, s_acc, s_sp);
    for (i = s_btn - 1; i >= 0 && i >= s_btn - 14; i--) {
        Script *sc = s_bt[i].sc;
        plat_log("  %s::%s  script %d +%04x\n", vm_obj_name(s_bt[i].self),
                 vm_selector_name(s_bt[i].sel), sc ? sc->num : -1,
                 sc ? (unsigned)(s_bt[i].pc - sc->buf) : 0);
    }
}

#define PUSH(v) do { HW(s_sp, (v)); s_sp += 2; } while (0)
#define POP()   (s_sp -= 2, HR(s_sp))

static u16 run(Script *sc, u16 off, u16 self, u16 params);


#ifndef TDO
static void watch_write(u16 obj, u16 off, u16 val)
{
    static int on = -1;
    u16 ego;
    if (on < 0) on = DBG_ENV("EGOWATCH") != NULL;
    if (!on) return;
    ego = HR(vm_globals());
    if (obj != ego || !vm_is_object(ego)) return;
    if (off == (u16)(vm_prop_index(ego, S.x) * 2) || off == (u16)(vm_prop_index(ego, S.y) * 2)) {
        fprintf(stderr, "EGOWRITE %s=%d (was %d) tick %lu\n", off == (u16)(vm_prop_index(ego, S.x) * 2) ? "x" : "y",
                (s16)val, (s16)HR(obj + off), (unsigned long)plat_ticks());
        vm_backtrace();
    }
}
#define WATCH(o, off, v) watch_write((o), (u16)(off), (u16)(v))
#else
#define WATCH(o, off, v)
#endif

/* the control panel's detailSlider: pointer speed 0..6, own help text */
static u16 s_detailSlider;
static int is_detail_slider(u16 self)
{
    const char *n;
    if (s_detailSlider) return self == s_detailSlider;
    n = vm_obj_name(self);
    if (!n || strcmp(n, "detailSlider")) return 0;
    s_detailSlider = self;
    return 1;
}

/* our help texts live in the heap; checked each time, since a restore or
   a restart may have replaced the heap under them */
static void set_help(u16 self, const char *txt, u16 len)
{
    u16 cur = vm_get_prop(self, S.helpStr);
    if (cur && !strcmp((const char *)g_heap + cur, txt)) return;
    cur = heap_alloc(len);
    if (cur) { memcpy(g_heap + cur, txt, len); vm_set_prop(self, S.helpStr, cur); }
}

static void detail_slider_setup(u16 self)
{
    static const char txt[] = "This adjusts how fast the pointer moves.";
    vm_set_prop(self, S.topValue, 6);
    vm_set_prop(self, S.bottomValue, 0);
    set_help(self, txt, (u16)sizeof(txt));
}

/* the control panel's QUIT button opens the save-memory manager (label
   ERASE, see gfx.c); its help text says so */
static u16 s_iconQuit;
static int is_icon_quit(u16 self)
{
    const char *n;
    if (s_iconQuit) return self == s_iconQuit;
    n = vm_obj_name(self);
    if (!n || strcmp(n, "iconQuit")) return 0;
    s_iconQuit = self;
    return 1;
}

static void do_send(u16 lookup, u16 self, u16 block, int words)
{
    u16 p = block, end = (u16)(block + words * 2);
    while (p < end) {
        int sel = HR(p);
        u16 argc = HR(p + 2);
        int idx;
        if (!vm_is_object(self)) {
            plat_log("send %s to non-object %04x\n", vm_selector_name(sel), self);
            vm_backtrace();
            s_acc = 0;
            p = (u16)(p + (argc + 2) * 2);
            continue;
        }
        g_statSends++;
        idx = vm_prop_index(self, sel);
        if (idx >= 0) {
            if (argc == 0 && sel == S.helpStr && is_icon_quit(self)) {
                static const char txt[] = "Use this to see the saved games in the 3DO's memory and erase "
                                          "ones you no longer need (for any game).";
                set_help(self, txt, (u16)sizeof(txt));
            }
            if (argc == 0) s_acc = HR(self + idx * 2);
            else { WATCH(self, idx * 2, HR(p + 4)); HW(self + idx * 2, HR(p + 4)); }
        } else {
            Script *msc = NULL;
            u16 m = method_lookup(lookup, sel, &msc);
            if (m && sel == S.quitGame && argc == 0 && msc && msc->num == 0) {
                /* QUIT (no use on a 3DO) is the save-memory manager */
                memory_manager();
                s_acc = 0;
            } else if (m && sel == S.doit && msc && msc->num == 0 && is_detail_slider(self)) {
                /* the DETAIL slider is the 3DO pointer speed (label MOUSE) */
                detail_slider_setup(self);
                if (argc >= 1) plat_set_pointer_speed((s16)HR(p + 4));
                s_acc = (u16)plat_get_pointer_speed();
            } else if (m && sel == S.select && argc >= 1 && HR(p + 4) && S.sliderView >= 0 &&
                       vm_prop_index(self, S.sliderView) >= 0) {
                /* dragging a control panel slider: keep the pointer on it
                   (x on its centre, y over the thumb's travel plus a step
                   each way so the end values are reachable) until released */
                int saveSel = s_curSel, cx, ys = (s16)vm_get_prop(self, S.yStep) + 1;
                Port *pt = g_curPort;
                cx = ((s16)vm_get_prop(self, S.nsLeft) + (s16)vm_get_prop(self, S.nsRight)) / 2;
                if (pt) plat_lock_pointer(pt->left + cx,
                                         pt->top + (s16)vm_get_prop(self, S.minY) - ys,
                                         pt->top + (s16)vm_get_prop(self, S.maxY) + ys);
                s_curSel = sel;
                s_acc = run(msc, m, self, (u16)(p + 2));
                s_curSel = saveSel;
                plat_lock_pointer(-1, 0, 0);
                prefs_save_if_changed();
            } else if (m) {
                int saveSel = s_curSel;
                s_curSel = sel;
                s_acc = run(msc, m, self, (u16)(p + 2));
                s_curSel = saveSel;
            } else {
                plat_log("%s does not respond to %s\n", vm_obj_name(self), vm_selector_name(sel));
                vm_backtrace();
            }
        }
        p = (u16)(p + (argc + 2) * 2);
    }
}


u16 vm_invoke(u16 obj, int sel, int argc, const u16 *args)
{
    u16 block = s_sp, saveAcc = s_acc;
    int i, saveRest = s_rest;
    u16 r;
    s_rest = 0;
    PUSH((u16)sel);
    PUSH((u16)argc);
    for (i = 0; i < argc; i++) PUSH(args[i]);
    do_send(obj, obj, block, argc + 2);
    s_sp = block;
    r = s_acc;
    s_acc = saveAcc;
    s_rest = saveRest;
    return r;
}

u16 vm_send0(u16 obj, int sel) { return vm_invoke(obj, sel, 0, NULL); }

/* call a script's exported procedure from C (like callb/calle) */
u16 vm_call_export(int scr, int idx, int argc, const u16 *args)
{
    u16 base = s_sp, saveAcc = s_acc, r;
    int i, saveRest = s_rest;
    Script *tsc = script_load(scr);
    if (idx >= tsc->nexports || !tsc->exports[idx]) return 0;
    s_rest = 0;
    PUSH((u16)argc);
    for (i = 0; i < argc; i++) PUSH(args[i]);
    r = run(tsc, tsc->exports[idx], 0, base);
    s_sp = base;
    s_acc = saveAcc;
    s_rest = saveRest;
    return r;
}
u16 vm_send1(u16 obj, int sel, u16 a) { return vm_invoke(obj, sel, 1, &a); }

static u16 call_kernel(int k, u16 base)
{
    u16 argv[64];
    int argc = HR(base), i;
    if (argc > 63) argc = 63;
    for (i = 0; i < argc; i++) argv[i] = HR(base + 2 + i * 2);
    plat_audio_poll();
    return kernel_call(k, argc, argv);
}

#define RB()  (*pc++)
#define RW()  (pc += 2, (u16)(pc[-2] | (pc[-1] << 8)))
#define RV()  (bw ? (u16)RB() : RW())
#define RSV() (bw ? (u16)(s16)(s8)RB() : RW())

static u16 run(Script *sc, u16 off, u16 self, u16 params)
{
    const u8 *pc = sc->buf + off;
    u16 locals = sc->locals, globals = vm_globals(), temps = s_sp;
    u16 sp0 = s_sp;
    int depth;
    sc->active++;
    if (s_btn >= 256) { vm_backtrace(); plat_fatal("VM call depth overflow"); }
    depth = s_btn;
    s_bt[s_btn].sc = sc; s_bt[s_btn].self = self; s_bt[s_btn].sel = s_curSel; s_bt[s_btn].pc = pc;
    s_btn++;
    if (s_sp >= s_stackBase + STACK_SIZE - 64) { vm_backtrace(); plat_fatal("SCI stack overflow"); }

    for (;;) {
        u8 op = *pc++;
        int bw = op & 1;
        u16 a, b, t;
        if (!(++g_statOps & 1023)) plat_audio_poll();
        s_bt[depth].pc = pc - 1;
        if (g_vmTrace > 1) plat_log("  [%d:%04x] op %02x acc=%04x sp=%04x\n", sc->num, (unsigned)(pc - 1 - sc->buf), op >> 1, s_acc, s_sp);
        switch (op >> 1) {
        case 0x00: s_acc = (u16)~s_acc; break;
        case 0x01: s_acc = (u16)(POP() + s_acc); break;
        case 0x02: t = POP(); s_acc = (u16)(t - s_acc); break;
        case 0x03: t = POP(); s_acc = (u16)((s16)t * (s16)s_acc); break;
        case 0x04: { /* explicit sign extension: Norcroft turns (u16)((s16)a/(s16)b) into an UNSIGNED divide */
            int na, nb;
            t = POP();
            na = (int)(t ^ 0x8000) - 0x8000; nb = (int)(s_acc ^ 0x8000) - 0x8000;
            s_acc = nb ? (u16)(na / nb) : 0;
            break;
        }
        case 0x05: {
            s16 v = (s16)POP(), m = (s16)s_acc, r;
            if (m < 0) m = (s16)-m;
            if (m == 0) { s_acc = 0; break; }
            r = (s16)(v % m);
            if (r < 0) r = (s16)(r + m);
            s_acc = (u16)r;
            break;
        }
        case 0x06: t = POP(); s_acc = (u16)(t >> s_acc); break;
        case 0x07: t = POP(); s_acc = (u16)(t << s_acc); break;
        case 0x08: s_acc = (u16)(POP() ^ s_acc); break;
        case 0x09: s_acc = (u16)(POP() & s_acc); break;
        case 0x0a: s_acc = (u16)(POP() | s_acc); break;
        case 0x0b: s_acc = (u16)(-(s16)s_acc); break;
        case 0x0c: s_acc = (u16)(s_acc == 0); break;
        case 0x0d: s_prev = s_acc; s_acc = (u16)(POP() == s_prev); break;
        case 0x0e: s_prev = s_acc; s_acc = (u16)(POP() != s_prev); break;
        case 0x0f: s_prev = s_acc; s_acc = (u16)((s16)POP() > (s16)s_prev); break;
        case 0x10: s_prev = s_acc; s_acc = (u16)((s16)POP() >= (s16)s_prev); break;
        case 0x11: s_prev = s_acc; s_acc = (u16)((s16)POP() < (s16)s_prev); break;
        case 0x12: s_prev = s_acc; s_acc = (u16)((s16)POP() <= (s16)s_prev); break;
        case 0x13: s_prev = s_acc; s_acc = (u16)(POP() > s_prev); break;
        case 0x14: s_prev = s_acc; s_acc = (u16)(POP() >= s_prev); break;
        case 0x15: s_prev = s_acc; s_acc = (u16)(POP() < s_prev); break;
        case 0x16: s_prev = s_acc; s_acc = (u16)(POP() <= s_prev); break;
        case 0x17: a = RSV(); if (s_acc) pc += (s16)a; break;
        case 0x18: a = RSV(); if (!s_acc) pc += (s16)a; break;
        case 0x19: a = RSV(); pc += (s16)a; break;
        case 0x1a: s_acc = RSV(); break;
        case 0x1b: PUSH(s_acc); break;
        case 0x1c: a = RSV(); PUSH(a); break;
        case 0x1d: s_sp -= 2; break;
        case 0x1e: t = HR(s_sp - 2); PUSH(t); break;
        case 0x1f:
            a = RV();
            temps = s_sp;
            memset(g_heap + s_sp, 0, a * 2);
            s_sp = (u16)(s_sp + a * 2);
            break;
        case 0x20: { /* call */
            u16 base;
            int words;
            a = RSV(); b = RB();
            words = b / 2 + s_rest;
            base = (u16)(s_sp - (words + 1) * 2);
            HW(base, HR(base) + s_rest);
            s_rest = 0;
            s_acc = run(sc, (u16)((pc - sc->buf) + (s16)a), self, base);
            s_sp = base;
            break;
        }
        case 0x21: { /* callk */
            u16 base;
            int words;
            a = RV(); b = RB();
            words = b / 2 + s_rest;
            base = (u16)(s_sp - (words + 1) * 2);
            HW(base, HR(base) + s_rest);
            s_rest = 0;
            s_acc = call_kernel(a, base);
            s_sp = base;
            break;
        }
        case 0x22: case 0x23: { /* callb, calle */
            u16 base;
            int words, scr = 0;
            Script *tsc;
            if ((op >> 1) == 0x23) scr = RV();
            a = RV(); b = RB();
            words = b / 2 + s_rest;
            base = (u16)(s_sp - (words + 1) * 2);
            HW(base, HR(base) + s_rest);
            s_rest = 0;
            tsc = script_load(scr);
            if (a >= tsc->nexports || !tsc->exports[a]) { vm_backtrace(); plat_fatal("bad export call %d.%d", scr, a); }
            s_acc = run(tsc, tsc->exports[a], self, base);
            s_sp = base;
            break;
        }
        case 0x24: /* ret */
            s_btn = depth;
            sc->active--;
            if (sc->pendingDispose && sc->active == 0) script_free(sc);
            s_sp = sp0;
            return s_acc;
        case 0x25: { /* send */
            u16 base, obj = s_acc;
            int words;
            b = RB();
            words = b / 2 + s_rest;
            base = (u16)(s_sp - words * 2);
            if (s_rest) HW(base + 2, HR(base + 2) + s_rest);
            s_rest = 0;
            do_send(obj, obj, base, words);
            s_sp = base;
            break;
        }
        case 0x28: a = RV(); s_acc = vm_class(a); break;
        case 0x2a: { /* self */
            u16 base;
            int words;
            b = RB();
            words = b / 2 + s_rest;
            base = (u16)(s_sp - words * 2);
            if (s_rest) HW(base + 2, HR(base + 2) + s_rest);
            s_rest = 0;
            do_send(self, self, base, words);
            s_sp = base;
            break;
        }
        case 0x2b: { /* super */
            u16 base, cls;
            int words;
            a = RV(); b = RB();
            cls = vm_class(a);
            words = b / 2 + s_rest;
            base = (u16)(s_sp - words * 2);
            if (s_rest) HW(base + 2, HR(base + 2) + s_rest);
            s_rest = 0;
            do_send(cls, self, base, words);
            s_sp = base;
            break;
        }
        case 0x2c: { /* &rest */
            int i, argc = HR(params);
            a = RV();
            s_rest = argc - a + 1;
            if (s_rest < 0) s_rest = 0;
            for (i = a; i <= argc; i++) PUSH(HR(params + i * 2));
            break;
        }
        case 0x2d: { /* lea */
            int vt, vi;
            a = RV(); b = RV();
            vt = (a >> 1) & 3; vi = b;
            if (a & 0x10) vi += (s16)s_acc;
            switch (vt) {
            case 0: s_acc = (u16)(globals + vi * 2); break;
            case 1: s_acc = (u16)(locals + vi * 2); break;
            case 2: s_acc = (u16)(temps + vi * 2); break;
            default: s_acc = (u16)(params + vi * 2); break;
            }
            break;
        }
        case 0x2e: s_acc = self; break;
        case 0x30: PUSH(s_prev); break;
        case 0x31: a = RV(); s_acc = HR(self + a); break;
        case 0x32: a = RV(); WATCH(self, a, s_acc); HW(self + a, s_acc); break;
        case 0x33: a = RV(); PUSH(HR(self + a)); break;
        case 0x34: a = RV(); { u16 pv = POP(); WATCH(self, a, pv); HW(self + a, pv); } break;
        case 0x35: a = RV(); HW(self + a, HR(self + a) + 1); s_acc = HR(self + a); break;
        case 0x36: a = RV(); HW(self + a, HR(self + a) - 1); s_acc = HR(self + a); break;
        case 0x37: a = RV(); HW(self + a, HR(self + a) + 1); PUSH(HR(self + a)); break;
        case 0x38: a = RV(); HW(self + a, HR(self + a) - 1); PUSH(HR(self + a)); break;
        case 0x39: a = RSV(); s_acc = xlate(sc, a); break;
        case 0x3a: a = RSV(); PUSH(xlate(sc, a)); break;
        case 0x3b: PUSH(0); break;
        case 0x3c: PUSH(1); break;
        case 0x3d: PUSH(2); break;
        case 0x3e: PUSH(self); break;
        default:
            if (op >= 0x80) {
                int o = op >> 1, vt = o & 3, idx, stack = o & 4, indexed = o & 8, kind = (o >> 4) & 3;
                u16 base, addr, v;
                a = RV();
                idx = a;
                switch (vt) {
                case 0: base = globals; break;
                case 1: base = locals; break;
                case 2: base = temps; break;
                default: base = params; break;
                }
                if (kind == 1) { /* store */
                    if (indexed) {
                        idx += (s16)s_acc;
                        addr = (u16)(base + idx * 2);
                        if (stack) HW(addr, POP());
                        else { s_acc = POP(); HW(addr, s_acc); }
                    } else {
                        addr = (u16)(base + idx * 2);
                        if (stack) HW(addr, POP());
                        else HW(addr, s_acc);
                    }
                    break;
                }
                if (indexed) idx += (s16)s_acc;
                addr = (u16)(base + idx * 2);
                v = HR(addr);
                if (kind == 2) { v++; HW(addr, v); }
                else if (kind == 3) { v--; HW(addr, v); }
                if (stack) PUSH(v); else s_acc = v;
                break;
            }
            plat_log("bad opcode %02x at %d:%04x\n", op, sc->num, (unsigned)(pc - 1 - sc->buf));
            vm_backtrace();
            plat_fatal("bad opcode");
        }
    }
}


/* ======================= save / restore ======================= */
/* A snapshot is the script table plus the heap, stored as the XOR of the
   heap against a baseline built from each loaded script's original heap
   blocks (reproducible from the resources).  Most of the result is zero, so
   a zero-run code shrinks it to a few KB. */

#define SNAP_MAGIC 0x4C35   /* "L5" */
#define SNAP_VER   1

/* zero-run coding: 0x00-0x7F n+1 literal bytes follow; 0x80-0xFE n-0x7F
   zeros; 0xFF lo hi: that many zeros */
u32 zrle_encode(const u8 *in, u32 n, u8 *out, u32 max)
{
    u32 i = 0, o = 0;
    while (i < n) {
        u32 z = 0;
        while (i + z < n && !in[i + z]) z++;
        if (z >= 3 || (z && i + z == n)) {
            i += z;
            while (z) {
                if (z > 127) {
                    u32 c = z > 0xFFFF ? 0xFFFF : z;
                    if (o + 3 > max) return 0;
                    out[o++] = 0xFF; out[o++] = (u8)c; out[o++] = (u8)(c >> 8);
                    z -= c;
                } else {
                    if (o + 1 > max) return 0;
                    out[o++] = (u8)(0x7F + z);
                    z = 0;
                }
            }
        } else {
            u32 s = i, len;
            /* literal run until 3 zeros in a row or 128 bytes */
            while (i < n && i - s < 128) {
                if (!in[i] && i + 2 < n && !in[i + 1] && !in[i + 2]) break;
                i++;
            }
            len = i - s;
            if (o + 1 + len > max) return 0;
            out[o++] = (u8)(len - 1);
            memcpy(out + o, in + s, len); o += len;
        }
    }
    return o;
}

u32 zrle_decode(const u8 *in, u32 n, u8 *out, u32 max)
{
    u32 i = 0, o = 0;
    while (i < n) {
        u8 c = in[i++];
        if (c < 0x80) {
            u32 len = (u32)c + 1;
            if (i + len > n || o + len > max) return 0;
            memcpy(out + o, in + i, len); i += len; o += len;
        } else {
            u32 z = c == 0xFF ? (i + 2 <= n ? (u32)(in[i] | (in[i + 1] << 8)) : 0) : (u32)(c - 0x7F);
            if (c == 0xFF) i += 2;
            if (o + z > max) return 0;
            memset(out + o, 0, z); o += z;
        }
    }
    return o;
}

static void build_baseline(u8 *base)
{
    int i, k;
    u8 *real = g_heap;
    memset(base, 0, 0x10000);
    for (i = 0; i < MAX_SCRIPTS; i++) {
        Script *sc = &s_scripts[i];
        if (!sc->buf) continue;
        for (k = 0; k < sc->nblk; k++)
            memcpy(base + sc->baddr[k], sc->buf + sc->boff[k], sc->bsize[k]);
    }
    g_heap = base;
    for (i = 0; i < MAX_SCRIPTS; i++)
        if (s_scripts[i].buf) fixup_heap(&s_scripts[i], i, 0);
    g_heap = real;
}

/* header: magic u16, ver u16, stackBase u16, nslots u16, then per slot
   idx u16, num u16, hbase u16; then u32 codedLen and the coded heap XOR */
/* 64KB scratch for save/restore, taken once at startup: by the time the
   player saves, memory is too fragmented to be sure of a 64KB block */
static u8 *s_baseBuf;
static u8 *base_buf(void) { if (!s_baseBuf) s_baseBuf = (u8 *)plat_alloc(0x10000); return s_baseBuf; }
#define plat_free_base(b) ((void)(b))

u32 vm_snapshot(u8 *out, u32 max)
{
    u8 *base = base_buf();
    u32 o = 8, n, i;
    int k, ns = 0;
    for (k = 0; k < MAX_SCRIPTS; k++) {
        Script *sc = &s_scripts[k];
        if (!sc->buf) continue;
        if (o + 6 > max) { plat_free_base(base); return 0; }
        out[o] = (u8)k; out[o + 1] = 0;
        out[o + 2] = (u8)sc->num; out[o + 3] = (u8)(sc->num >> 8);
        out[o + 4] = (u8)sc->hbase; out[o + 5] = (u8)(sc->hbase >> 8);
        o += 6; ns++;
    }
    out[0] = (u8)SNAP_MAGIC; out[1] = (u8)(SNAP_MAGIC >> 8);
    out[2] = SNAP_VER; out[3] = 0;
    out[4] = (u8)s_stackBase; out[5] = (u8)(s_stackBase >> 8);
    out[6] = (u8)ns; out[7] = 0;
    build_baseline(base);
    for (i = 0; i < 0x10000; i++) base[i] ^= g_heap[i];
    /* the VM stack is not part of the state (replay starts afresh), and
       neither is whatever is left in free blocks */
    memset(base + s_stackBase, 0, STACK_SIZE);
    {
        u16 p = HEAP_START;
        while (p < HEAP_END) {
            u16 bs = HR(p);
            if (bs < 4) break;
            if (!HR(p + 2)) memset(base + p + 4, 0, bs - 4);
            p = (u16)(p + bs);
        }
    }
#ifdef SNAPDEBUG
    { FILE *f = fopen("/tmp/snapxor.bin", "wb"); if (f) { fwrite(base, 1, 0x10000, f); fclose(f); }
      f = fopen("/tmp/snapheap.bin", "wb"); if (f) { fwrite(g_heap, 1, 0x10000, f); fclose(f); } }
#endif
    if (o + 4 > max) { plat_free_base(base); return 0; }
    n = zrle_encode(base, 0x10000, out + o + 4, max - o - 4);
    plat_free_base(base);
    if (!n) return 0;
    out[o] = (u8)n; out[o + 1] = (u8)(n >> 8); out[o + 2] = (u8)(n >> 16); out[o + 3] = (u8)(n >> 24);
    return o + 4 + n;
}

int vm_snapshot_valid(const u8 *d, u32 len)
{
    return len >= 12 && LE16(d) == SNAP_MAGIC && LE16(d + 2) == SNAP_VER;
}

/* load a script's code into slot idx with its heap blocks at hbase, without
   touching the heap (whose contents come from the snapshot) */
static void script_attach(int idx, int num, u16 hbase)
{
    Script *slot = &s_scripts[idx];
    Res *r = res_get(RES_SCRIPT, num);
    u16 p, hp = hbase, hsize = 0;
    u8 *b;
    if (!r) plat_fatal("restore: missing script %d", num);
    memset(slot, 0, sizeof(*slot));
    slot->num = num;
    slot->size = (u16)r->size;
    slot->buf = (u8 *)plat_alloc(r->size + 2);
    memcpy(slot->buf, r->data, r->size);
    slot->buf[r->size] = 0; slot->buf[r->size + 1] = 0;
    b = slot->buf;
    for (p = 0; p + 2 <= slot->size;) {
        u16 t = LE16(b + p), sz;
        if (t == 0) break;
        sz = LE16(b + p + 2);
        if (sz < 4) break;
        if (t == 1 || t == 6 || t == 5 || t == 10) {
            if (slot->nblk >= 64) plat_fatal("script %d: too many heap blocks", num);
            slot->boff[slot->nblk] = p; slot->bsize[slot->nblk] = sz; slot->baddr[slot->nblk] = hp;
            slot->nblk++;
            if (t == 6) { u16 cn = LE16(b + p + 12); if (cn < 256) s_classAddr[cn] = (u16)(hp + 12); }
            if (t == 10) { slot->locals = (u16)(hp + 4); slot->nlocals = (u16)((sz - 4) / 2); }
            hp = (u16)(hp + sz); hsize = (u16)(hsize + sz);
        } else if (t == 7) {
            u16 n = LE16(b + p + 4), k;
            int wide = (n * 4 + 6 <= sz);
            slot->nexports = n;
            slot->exports = (u16 *)plat_alloc(sizeof(u16) * (n ? n : 1));
            for (k = 0; k < n; k++) slot->exports[k] = LE16(b + p + 6 + k * (wide ? 4 : 2));
        }
        p = (u16)(p + sz);
    }
    slot->hbase = hsize ? hbase : 0;
    slot->hsize = hsize;
}

void vm_restore_snapshot(const u8 *d, u32 len)
{
    u8 *base;
    u32 o = 8, n, i;
    int k, ns = LE16(d + 6);
    for (k = 0; k < MAX_SCRIPTS; k++) if (s_scripts[k].buf) script_free(&s_scripts[k]);
    memset(s_scripts, 0, sizeof(s_scripts));
    memset(s_classAddr, 0, sizeof(s_classAddr));
    s_stackBase = LE16(d + 4);
    for (k = 0; k < ns; k++, o += 6)
        script_attach(LE16(d + o), LE16(d + o + 2), LE16(d + o + 4));
    n = (u32)d[o] | ((u32)d[o + 1] << 8) | ((u32)d[o + 2] << 16) | ((u32)d[o + 3] << 24);
    o += 4;
    base = base_buf();
    build_baseline(base);
    if (o + n > len || zrle_decode(d + o, n, g_heap, 0x10000) != 0x10000)
        plat_fatal("restore: corrupt save");
    for (i = 0; i < 0x10000; i++) g_heap[i] ^= base[i];
    plat_free_base(base);
    s_cacheGen++;
    longjmp(s_restartJmp, 2);
}

/* ======================= init / run ======================= */

static u8 s_heapMem[0x10000 + 4];

void vm_request_restart(void)
{
    g_gameRestarting = 1;
    longjmp(s_restartJmp, 1);
}

void vm_init(void)
{
    base_buf();
    g_heap = s_heapMem;
    load_selectors();
    resolve_selectors();
    prefs_load();
}

void vm_run_game(void)
{
    u16 game;
    int i;
    int how = setjmp(s_restartJmp);
    if (how == 2) {
        /* a saved game has just been loaded: resume in theGame::replay */
        s_btn = 0; s_rest = 0; s_acc = 0;
        s_sp = s_stackBase;
        g_gameRestarting = 0;
        game = vm_script_export(0, 0);
        kernel_after_restore();
        plat_log("restored game, heap free %u\n", heap_free_total());
        vm_send0(game, S.replay);
        return;
    }
    if (how) {
        plat_log("restarting game\n");
    }
    /* fresh heap */
    for (i = 0; i < MAX_SCRIPTS; i++) if (s_scripts[i].buf) script_free(&s_scripts[i]);
    memset(s_scripts, 0, sizeof(s_scripts));
    memset(s_classAddr, 0, sizeof(s_classAddr));
    heap_reset();
    s_detailSlider = 0;
    s_iconQuit = 0;
    s_stackBase = heap_alloc(STACK_SIZE);
    s_sp = s_stackBase;
    s_btn = 0; s_rest = 0; s_acc = 0;
    kernel_init();
    script_load(0);
    game = vm_script_export(0, 0);
    plat_log("game object %s at %04x, heap free %u\n", vm_obj_name(game), game, heap_free_total());
    vm_send0(game, S.play);
}
