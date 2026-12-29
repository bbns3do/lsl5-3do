/* 3DO (Portfolio 2.5) platform layer for the LSL5 SCI engine.
   - 320x200 8bpp frame -> 16bpp line-pair framebuffer (320x240, centered)
   - control pad drives a mouse cursor
   - data from $boot/lsl5data, writable files to /NVRAM */
#include "types.h"
#include "graphics.h"
#include "displayutils.h"
#include "event.h"
#include "controlpad.h"
#include "timerutils.h"
#include "time.h"
#include "mem.h"
#include "io.h"
#include "filefunctions.h"
#include "directory.h"
#include "directoryfunctions.h"
#include "filesystem.h"
#include "kernel.h"
#include "task.h"
#include "semaphore.h"
#include "stdio.h"
#include "string.h"
#include "stdarg.h"
#include "../src/sci.h"

#define NUM_SCREENS 2
#define Y_OFFSET 20

static ScreenContext s_sc;
static Item s_vblIO, s_timerIO;
static int s_screen;
static u32 s_pal16[256];
static u32 s_palHi[256], s_palLo[256];   /* s_pal16 << 16, s_pal16 */

/* one line pair -> framebuffer words; n a multiple of 4, a/b word aligned.
   Word loads (big-endian) instead of byte loads: the conversion of a whole
   screen (every palette change) is the costliest thing we do. */
static void conv_row(u32 *d, const u8 *a, const u8 *b, int n)
{
    const u32 *wa = (const u32 *)a, *wb = (const u32 *)b;
    const u32 *hi = s_palHi, *lo = s_palLo;
    for (; n > 0; n -= 4) {
        u32 p = *wa++, q = *wb++;
        d[0] = hi[p >> 24] | lo[q >> 24];
        d[1] = hi[(p >> 16) & 255] | lo[(q >> 16) & 255];
        d[2] = hi[(p >> 8) & 255] | lo[(q >> 8) & 255];
        d[3] = hi[p & 255] | lo[q & 255];
        d += 4;
    }
}
static u32 s_lastPadTick;
static u32 s_buttons;
static int s_mx = 160, s_my = 100;
static int s_cursorSpeed;
/* pointer speed 0..6 (3 = the original speed): d-pad step in 1/8 pixels */
static const int s_ptrScale[7] = { 3, 4, 6, 8, 11, 14, 18 };
static int s_ptrSpeed = 3, s_fx, s_fy;
int plat_get_pointer_speed(void) { return s_ptrSpeed; }
/* pointer lock while a slider is dragged (x < 0: released) */
static int s_lockX = -1, s_lockY0, s_lockY1;
void plat_set_pointer_speed(int v) { s_ptrSpeed = v < 0 ? 0 : v > 6 ? 6 : v; }
static u32 s_nPresent, s_nPoll;
u32 g_prof[4];
u32 g_inMs;
static volatile u32 s_vbl;   /* vblanks counted by the input thread */
static u32 s_vblServ;
static u32 s_memMin, s_memLarge;
u32 plat_ms(void) { TimeVal tv; SampleSystemTimeTV(&tv); return (u32)tv.tv_sec * 1000 + (u32)tv.tv_usec / 1000; }

#define QN 16
static PlatEvent s_q[QN];
static int s_qn;

static void push_ev(int type, int msg, int mod)
{
    if (s_qn >= QN) return;
    s_q[s_qn].type = type; s_q[s_qn].message = msg; s_q[s_qn].modifiers = mod;
    s_q[s_qn].x = s_mx; s_q[s_qn].y = s_my;
    s_qn++;
}

/* Input thread: reads the pad and moves/redraws the cursor every video frame,
   independent of how long the game loop takes.  s_lock guards the
   framebuffer, the cursor state and the event queue. */
static Item s_lock = -1;
static int s_threaded;
static void lock(void)   { if (s_lock >= 0) LockSemaphore(s_lock, SEM_WAIT); }
static void unlock(void) { if (s_lock >= 0) UnlockSemaphore(s_lock); }
void plat_lock_pointer(int x, int y0, int y1) { lock(); s_lockX = x; s_lockY0 = y0; s_lockY1 = y1; if (x >= 0) { s_mx = x; s_fx = 0; } unlock(); }
static void poll_pad(void);
static int s_menu, s_menuRep;
void plat_menu_mode(int on) { lock(); s_menu = on; s_menuRep = 0; unlock(); }
static void input_thread(void)
{
    Item vbl;
    InitControlPad(1);
    vbl = CreateVBLIOReq();
    s_threaded = 1;
    for (;;) {
#ifdef PLAT_DEBUG
        static u32 acc, cnt; u32 ta;
#endif
        WaitVBL(vbl, 1);
        s_vbl++;
        lock();
#ifdef PLAT_DEBUG
        ta = plat_ms();
#endif
        poll_pad();
#ifdef PLAT_DEBUG
        acc += plat_ms() - ta;
        if (++cnt == 60) { g_inMs = acc; acc = 0; cnt = 0; }
#endif
        unlock();
    }
}
static void start_input_thread(void)
{
#ifdef NO_INPUT_THREAD
    InitControlPad(1); return;
#endif
    s_lock = CreateSemaphore("lsl5fb", 0);
    if (s_lock < 0 ||
        CreateThread("lsl5input", (uint8)(CURRENTTASK->t.n_Priority + 1), input_thread, 8192) < 0) {
        InitControlPad(1);     /* fall back to polling from the game loop */
        s_lock = -1;
    }
}

static void clear_screens(void)
{
    int i;
    Item vio = CreateVRAMIOReq();
    for (i = 0; i < NUM_SCREENS; i++)
        SetVRAMPages(vio, s_sc.sc_Bitmaps[i]->bm_Buffer, 0, s_sc.sc_nFrameBufferPages, 0xFFFFFFFF);
    DeleteIOReq(vio);
}

void plat_init(void)
{
    int i;
    OpenGraphicsFolio();
    if (CreateBasicDisplay(&s_sc, DI_TYPE_DEFAULT, NUM_SCREENS) < 0) {
        printf("LSL5: display init failed\n");
        return;
    }
    for (i = 0; i < s_sc.sc_NumScreens; i++) {
        DisableHAVG(s_sc.sc_Screens[i]);
        DisableVAVG(s_sc.sc_Screens[i]);
    }
    clear_screens();
    DisplayScreen(s_sc.sc_Screens[0], 0);
    s_vblIO = CreateVBLIOReq();
    s_timerIO = GetTimerIOReq();
    start_input_thread();
}

void plat_shutdown(void)
{
    KillControlPad();
}

static u8 s_prev[SCREEN_W * SCREEN_H];
static u32 s_prevPalW[192];
#define s_prevPal ((u8 *)s_prevPalW)
static int s_presented;
static int s_shakeX, s_shakeY, s_forceFull;
static const u8 *s_lastFrame;
static u8 s_cur[32 * 32];
static int s_cw, s_ch, s_chx, s_chy, s_ckey = -1, s_cvis;
static int s_cdrawX = -1000, s_cdrawY = -1000, s_cdrawW, s_cdrawH, s_cdrawn;

#define FB16(x, y) (((u16 *)s_sc.sc_Bitmaps[0]->bm_Buffer)[(((y) + Y_OFFSET) >> 1) * 640 + (x) * 2 + (((y) + Y_OFFSET) & 1)])

/* Software cursor, never erased as a separate step: every update rewrites the
   affected rows (background then cursor) one row at a time, so there is no
   moment where a whole cursor-sized area shows without the cursor. */

/* draw cursor pixels for screen rows [y0,y1) at the current drawn position */
static void cursor_rows(int y0, int y1)
{
    int x, y;
    if (!s_cdrawn) return;
    if (y0 < s_cdrawY) y0 = s_cdrawY;
    if (y1 > s_cdrawY + s_ch) y1 = s_cdrawY + s_ch;
    for (y = y0; y < y1; y++) {
        const u8 *row;
        if (y < 0 || y >= SCREEN_H) continue;
        row = s_cur + (y - s_cdrawY) * s_cw;
        for (x = 0; x < s_cw; x++) {
            int gx = s_cdrawX + x;
            u8 c = row[x];
            if (gx < 0 || gx >= SCREEN_W || c == s_ckey) continue;
            FB16(gx, y) = (u16)s_pal16[c];
        }
    }
}

/* Convert a line pair (rows y, y+1, columns x..x+n) with the cursor already
   in it.  The 3DO shows the framebuffer while we write it: converting the
   background and then drawing the cursor on top left a moment with no cursor
   (the pointer flickered on an FZ-1 during redraws).  So rows the cursor
   touches are built in a temp row and copied, each word written once. */
static void conv_rows_cur(u32 *d, const u8 *a, const u8 *b, int x, int n, int y)
{
    static u32 tmp[SCREEN_W];
    int cx0, cx1, k, yy;
    if (!s_cdrawn || y + 2 <= s_cdrawY || y >= s_cdrawY + s_ch ||
        x + n <= s_cdrawX || x >= s_cdrawX + s_cw) { conv_row(d, a, b, n); return; }
    conv_row(tmp, a, b, n);
    cx0 = s_cdrawX > x ? s_cdrawX : x;
    cx1 = s_cdrawX + s_cw < x + n ? s_cdrawX + s_cw : x + n;
    for (yy = y; yy < y + 2; yy++) {
        const u8 *row;
        int gx;
        if (yy < s_cdrawY || yy >= s_cdrawY + s_ch) continue;
        row = s_cur + (yy - s_cdrawY) * s_cw - s_cdrawX;
        for (gx = cx0; gx < cx1; gx++) {
            u8 c = row[gx];
            if (c == s_ckey) continue;
            if (yy & 1) tmp[gx - x] = (tmp[gx - x] & 0xFFFF0000UL) | s_pal16[c];
            else tmp[gx - x] = (tmp[gx - x] & 0xFFFFUL) | (s_pal16[c] << 16);
        }
    }
    for (k = 0; k < n; k++) d[k] = tmp[k];
}

/* move / reshape / show / hide: rewrite the union of old and new rects, each
   pixel once with its final colour (background or cursor) */
static void cursor_update(void)
{
    int ox0 = 0, oy0 = 0, ox1 = 0, oy1 = 0, nx0, ny0, nx1, ny1, x0, y0, x1, y1, x, y;
    int had = s_cdrawn, want = s_cvis && s_cw > 0 && s_presented;
    if (had) { ox0 = s_cdrawX; oy0 = s_cdrawY; ox1 = ox0 + s_cdrawW; oy1 = oy0 + s_cdrawH; }
    nx0 = s_mx - s_chx; ny0 = s_my - s_chy; nx1 = nx0 + s_cw; ny1 = ny0 + s_ch;
    if (!had && !want) return;
    if (had && want) {
        x0 = ox0 < nx0 ? ox0 : nx0; y0 = oy0 < ny0 ? oy0 : ny0;
        x1 = ox1 > nx1 ? ox1 : nx1; y1 = oy1 > ny1 ? oy1 : ny1;
    } else if (had) { x0 = ox0; y0 = oy0; x1 = ox1; y1 = oy1; }
    else { x0 = nx0; y0 = ny0; x1 = nx1; y1 = ny1; }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > SCREEN_W) x1 = SCREEN_W;
    if (y1 > SCREEN_H) y1 = SCREEN_H;
    s_cdrawn = want;
    s_cdrawX = nx0; s_cdrawY = ny0; s_cdrawW = s_cw; s_cdrawH = s_ch;
    for (y = y0; y < y1; y++) {
        const u8 *bg = s_prev + y * SCREEN_W;
        const u8 *cr = (want && y >= ny0 && y < ny1) ? s_cur + (y - ny0) * s_cw - nx0 : NULL;
        for (x = x0; x < x1; x++) {
            u8 c = bg[x];
            if (cr && x >= nx0 && x < nx1 && cr[x] != s_ckey) c = cr[x];
            FB16(x, y) = (u16)s_pal16[c];
        }
    }
}

void plat_set_cursor(const u8 *bits, int w, int h, int hx, int hy, int key, int visible)
{
    if (w > 32) w = 32;
    if (h > 32) h = 32;
    /* keep the old shape's footprint so cursor_update clears it */
    lock();
    memcpy(s_cur, bits, w * h);
    s_cw = w; s_ch = h; s_chx = hx; s_chy = hy; s_ckey = key; s_cvis = visible;
    cursor_update();
    unlock();
}

void plat_warp_mouse(int x, int y)
{
    lock();
    s_mx = x; s_my = y;
    cursor_update();
    unlock();
}

static void present_impl(const u8 *frame, const u8 *pal)
{
    u32 *fb, t0 = plat_ms();
    int i, x, y, full = 0, palPartial = 0;
    static u8 chg[256];
    if (!s_presented || !eq32(pal, s_prevPal, 768)) {
        int nchg = 0;
        for (i = 0; i < 256; i++) {
            u32 r = pal[i * 3] >> 3, g = pal[i * 3 + 1] >> 3, b = pal[i * 3 + 2] >> 3;
            u32 v = (r << 10) | (g << 5) | b;
            chg[i] = (u8)(v != s_pal16[i]);
            nchg += chg[i];
            s_pal16[i] = v;
            s_palHi[i] = v << 16; s_palLo[i] = v;
        }
        memcpy(s_prevPal, pal, 768);
        /* a few colours changed (palette cycling): re-convert only the 4x2
           groups that use them instead of the whole screen */
        if (s_presented && nchg <= 64) palPartial = nchg > 0;
        else full = 1;
    }
    fb = (u32 *)s_sc.sc_Bitmaps[0]->bm_Buffer;
    s_lastFrame = frame;
    if (s_forceFull) { full = 1; s_forceFull = 0; }
#ifdef PLAT_DEBUG
    {
        u32 t = plat_ticks() % 320;
        s_nPresent++;
        { MemInfo mi; u32 fr; AvailMem(&mi, MEMTYPE_ANY); fr = mi.minfo_SysFree + mi.minfo_TaskFree;
          if (!s_memMin || fr < s_memMin) s_memMin = fr;
          fr = mi.minfo_SysLargest > mi.minfo_TaskLargest ? mi.minfo_SysLargest : mi.minfo_TaskLargest;
          if (!s_memLarge || fr < s_memLarge) s_memLarge = fr; }
        for (x = 0; x < 320; x++) { fb[8320 + x] = x < (int)(s_memMin / 4096) ? 0x03E003E0 : 0; fb[8960 + x] = x < (int)(s_memLarge / 4096) ? 0x03E003E0 : 0; }
        if (!(s_nPresent & 7)) for (x = 0; x < 320; x++) {
            fb[x] = x < (int)t ? 0x7FFF7FFF : 0;
            fb[640 + x] = (s_buttons >> (31 - x / 10)) & 1 ? 0x03E003E0 : 0x00100010;
            fb[1280 + x] = x < (int)(s_nPresent % 320) ? 0x7C007C00 : 0;
            fb[1920 + x] = x < (int)(s_nPoll % 320) ? 0x001F001F : 0;
            fb[2560 + x] = x < (int)g_prof[0] ? 0x7FE07FE0 : 0;
            fb[3200 + x] = x < (int)g_prof[1] ? 0x03FF03FF : 0;
            fb[3840 + x] = x < (int)g_prof[2] ? 0x7C1F7C1F : 0;
            fb[4480 + x] = x < (int)g_prof[3] ? 0x7FFF7FFF : 0;
            { extern u32 g_adbg[4]; int q; for (q = 0; q < 4; q++) fb[5120 + q * 640 + x] = x < (int)g_adbg[q] * 10 ? 0x7C007C00 : 0; fb[7680 + x] = x < (int)g_inMs ? 0x7C007C00 : 0; }
        }
    }
    t0 = plat_ms();
#endif
    fb += (Y_OFFSET / 2) * 320;
    /* line-pair format: each 32-bit word holds (x, even y) in the high half
       and (x, odd y) in the low half; only changed line pairs are converted */
    if (full && (s_shakeX || s_shakeY)) {
        /* shaken: whole picture offset (dy even, dx>=0), exposed edge black */
        int py = s_shakeY >> 1;
        for (y = 0; y < py; y++) memset(fb + y * 320, 0, 320 * 4);
        for (y = 0; y + s_shakeY < SCREEN_H; y += 2) {
            const u8 *a = frame + y * SCREEN_W;
            const u8 *b = a + SCREEN_W;
            u32 *d = fb + (y / 2 + py) * 320;
            for (x = 0; x < s_shakeX; x++) d[x] = 0;
            d += s_shakeX;
            for (x = 0; x + s_shakeX < SCREEN_W; x++)
                d[x] = (s_pal16[a[x]] << 16) | s_pal16[b[x]];
        }
    } else if (full) {
        for (y = 0; y < SCREEN_H; y += 2, fb += 320) {
            const u8 *a = frame + y * SCREEN_W;
            const u8 *b = a + SCREEN_W;
            conv_rows_cur(fb, a, b, 0, SCREEN_W, y);
        }
        copy32(s_prev, frame, sizeof(s_prev));
    } else {
        /* convert only the dirty rectangles (even-aligned rows, 8-aligned columns) */
        extern SciRect g_dirty[];
        extern int g_nDirty;
        int k;
        for (k = 0; k < g_nDirty; k++) {
            SciRect *r = &g_dirty[k];
            for (y = r->top; y < r->bottom; y += 2) {
                const u8 *a = frame + y * SCREEN_W + r->left;
                const u8 *b = a + SCREEN_W;
                conv_rows_cur(fb + (y / 2) * 320 + r->left, a, b, r->left, r->right - r->left, y);
                memcpy(s_prev + y * SCREEN_W + r->left, frame + y * SCREEN_W + r->left, r->right - r->left);
                memcpy(s_prev + (y + 1) * SCREEN_W + r->left, frame + (y + 1) * SCREEN_W + r->left, r->right - r->left);
            }
        }
    }
    if (palPartial && !full) {
        u32 *fb0 = (u32 *)s_sc.sc_Bitmaps[0]->bm_Buffer + (Y_OFFSET / 2) * 320;
        for (y = 0; y < SCREEN_H; y += 2) {
            const u8 *a = frame + y * SCREEN_W, *b = a + SCREEN_W;
            const u32 *wa = (const u32 *)a, *wb = (const u32 *)b;
            u32 *d = fb0 + (y / 2) * 320;
            int any = 0;
            for (x = 0; x < SCREEN_W; x += 4, wa++, wb++) {
                u32 pa = *wa, pb = *wb;
                if (chg[pa >> 24] | chg[(pa >> 16) & 255] | chg[(pa >> 8) & 255] | chg[pa & 255] |
                    chg[pb >> 24] | chg[(pb >> 16) & 255] | chg[(pb >> 8) & 255] | chg[pb & 255]) {
                    conv_rows_cur(d + x, a + x, b + x, x, 4, y);
                    any = 1;
                }
            }
        }
    }
    if (!s_presented) { s_presented = 1; cursor_update(); }
    else if (s_cdrawn && (s_mx - s_chx != s_cdrawX || s_my - s_chy != s_cdrawY)) cursor_update();
    g_prof[2] = plat_ms() - t0;
}

void plat_present(const u8 *frame, const u8 *pal)
{
    lock();
    present_impl(frame, pal);
    unlock();
}

/* word copies for the framebuffer shifts (library memmove is slow here) */
static void shift_fwd(u32 *d, const u32 *s, int n)
{
    while (n >= 8) { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3]; d[4] = s[4]; d[5] = s[5]; d[6] = s[6]; d[7] = s[7]; d += 8; s += 8; n -= 8; }
    while (n-- > 0) *d++ = *s++;
}
static void shift_back(u32 *d, const u32 *s, int n)
{
    d += n; s += n;
    while (n >= 8) { d -= 8; s -= 8; d[7] = s[7]; d[6] = s[6]; d[5] = s[5]; d[4] = s[4]; d[3] = s[3]; d[2] = s[2]; d[1] = s[1]; d[0] = s[0]; n -= 8; }
    while (n-- > 0) *--d = *--s;
}

/* shake by moving what's already in the framebuffer (dy even, dx >= 0):
   re-converting the whole frame for every step made the shake crawl */
void plat_shake(int dx, int dy)
{
    u32 *fb;
    int py, r, x;
#ifdef AUTOTEST
    printf("shake %d,%d at %lu\n", dx, dy, (unsigned long)plat_ticks());
#endif
    if (!s_presented || !s_lastFrame) return;
    dy &= ~1;
    lock();
    fb = (u32 *)s_sc.sc_Bitmaps[0]->bm_Buffer + (Y_OFFSET / 2) * 320;
    if (dx || dy) {
        if (s_shakeX || s_shakeY) { unlock(); return; }
        py = dy >> 1;
        for (r = SCREEN_H / 2 - 1; r >= 0; r--) {
            u32 *d = fb + r * 320;
            if (r >= py) {
                const u32 *src = fb + (r - py) * 320;
                if (dx || py) shift_back(d + dx, src, 320 - dx);
                for (x = 0; x < dx; x++) d[x] = 0;
            } else memset(d, 0, 320 * 4);
        }
        s_shakeX = dx; s_shakeY = dy;
    } else if (s_shakeX || s_shakeY) {
        int sx = s_shakeX;
        py = s_shakeY >> 1;
        for (r = 0; r < SCREEN_H / 2; r++) {
            u32 *d = fb + r * 320;
            if (r + py < SCREEN_H / 2) {
                const u32 *src = fb + (r + py) * 320;
                shift_fwd(d, src + sx, 320 - sx);
                if (sx) conv_row(d + 320 - sx, s_lastFrame + r * 2 * SCREEN_W + 320 - sx,
                                 s_lastFrame + (r * 2 + 1) * SCREEN_W + 320 - sx, sx);
            } else {
                conv_row(d, s_lastFrame + r * 2 * SCREEN_W, s_lastFrame + (r * 2 + 1) * SCREEN_W, SCREEN_W);
            }
        }
        s_shakeX = s_shakeY = 0;
        cursor_rows(0, SCREEN_H);
    }
    unlock();
}

/* SCROLLRIGHT/LEFT/UP/DOWN picture styles: slide the old screen out and the
   new one in, moving what is already in the framebuffer and converting only
   the newly exposed strip each step */
void plat_transition(int style, const u8 *frame, const u8 *pal)
{
    u32 *fb;
    int i, r, step, off, prev = 0, steps;
    if (!s_presented) return;
    lock();
    for (i = 0; i < 256; i++) {
        u32 cr = pal[i * 3] >> 3, cg = pal[i * 3 + 1] >> 3, cb = pal[i * 3 + 2] >> 3;
        s_pal16[i] = (cr << 10) | (cg << 5) | cb;
        s_palHi[i] = s_pal16[i] << 16; s_palLo[i] = s_pal16[i];
    }
    memcpy(s_prevPal, pal, 768);
    fb = (u32 *)s_sc.sc_Bitmaps[0]->bm_Buffer + (Y_OFFSET / 2) * 320;
    steps = (style == 11 || style == 12) ? 32 : 16;
    for (step = 1; step <= steps; step++) {
        int d;
        if (style == 11 || style == 12) {
            off = step * 320 / steps; off &= ~3; if (step == steps) off = 320;
            d = off - prev;
            if (d <= 0) continue;
            for (r = 0; r < SCREEN_H / 2; r++) {
                u32 *row = fb + r * 320;
                const u8 *a = frame + r * 2 * SCREEN_W, *b = a + SCREEN_W;
                if (style == 12) {          /* SCROLLLEFT: new picture enters from the right */
                    shift_fwd(row, row + d, 320 - d);
                    conv_row(row + 320 - d, a + prev, b + prev, d);
                } else {                    /* SCROLLRIGHT: new picture enters from the left */
                    shift_back(row + d, row, 320 - d);
                    conv_row(row, a + 320 - off, b + 320 - off, d);
                }
            }
        } else {
            off = step * (SCREEN_H / 2) / steps; if (step == steps) off = SCREEN_H / 2;
            d = off - prev;                 /* in line pairs */
            if (d <= 0) continue;
            if (style == 13) {              /* SCROLLUP: new picture enters from the bottom */
                shift_fwd(fb, fb + d * 320, (SCREEN_H / 2 - d) * 320);
                for (r = 0; r < d; r++) {
                    const u8 *a = frame + (prev + r) * 2 * SCREEN_W;
                    conv_row(fb + (SCREEN_H / 2 - d + r) * 320, a, a + SCREEN_W, SCREEN_W);
                }
            } else {                        /* SCROLLDOWN: new picture enters from the top */
                shift_back(fb + d * 320, fb, (SCREEN_H / 2 - d) * 320);
                for (r = 0; r < d; r++) {
                    const u8 *a = frame + (SCREEN_H / 2 - off + r) * 2 * SCREEN_W;
                    conv_row(fb + r * 320, a, a + SCREEN_W, SCREEN_W);
                }
            }
        }
        prev = off;
        unlock();
        WaitVBL(s_vblIO, 1);
        lock();
    }
    s_forceFull = 1;
    unlock();
}

/* cheap clock: SampleSystemTimeTV is a kernel SWI, no timer-device I/O */
static u32 s_t0sec;
u32 plat_ticks(void)
{
    TimeVal tv;
    SampleSystemTimeTV(&tv);
    if (!s_t0sec) s_t0sec = (u32)tv.tv_sec;
    return ((u32)tv.tv_sec - s_t0sec) * 60 + (u32)tv.tv_usec * 3 / 50000;
}

/* refill the music streams if 4+ vblanks went by since the last refill:
   called from slow paths (kernel calls, picture drawing, pathfinding...) so
   no single long piece of work can let streamed music run dry */
void plat_audio_poll(void)
{
    u32 v = s_vbl;
    if (v - s_vblServ >= 4) { s_vblServ = v; plat_audio_service(); }
}

void plat_sleep_ticks(int n)
{
    if (n < 1) n = 1;
    WaitVBL(s_vblIO, n);
}

#ifdef AUTOTEST
/* test-only: replay "<tick> move|down|up|key <a> [<b>]" lines from $boot/autotest.txt */
typedef struct { u32 t; int cmd, a, b; } ATCmd;
static ATCmd s_at[128];
static int s_atn = -1, s_ati;
static u32 s_at0;
static void at_load(void)
{
    u32 len, i = 0;
    u8 *f = NULL;
    FILE *fp = fopen("$boot/autotest.txt", "r");
    s_atn = 0;
    if (!fp) return;
    fseek(fp, 0, 2); len = (u32)ftell(fp); fseek(fp, 0, 0);
    f = (u8 *)plat_alloc(len + 1);
    fread(f, 1, (s32)len, fp); fclose(fp); f[len] = 0;
    while (i < len && s_atn < 128) {
        u32 t = 0; int a = 0, b = 0, cmd = 0, neg;
        char w[8]; int k = 0;
        while (i < len && (f[i] == ' ' || f[i] == '\n' || f[i] == '\r')) i++;
        if (i >= len) break;
        while (i < len && f[i] >= '0' && f[i] <= '9') t = t * 10 + (f[i++] - '0');
        while (i < len && f[i] == ' ') i++;
        while (i < len && f[i] > ' ' && k < 7) w[k++] = (char)f[i++];
        w[k] = 0;
        while (i < len && f[i] == ' ') i++;
        neg = 0; while (i < len && f[i] >= '0' && f[i] <= '9') a = a * 10 + (f[i++] - '0');
        while (i < len && f[i] == ' ') i++;
        while (i < len && f[i] >= '0' && f[i] <= '9') b = b * 10 + (f[i++] - '0');
        while (i < len && f[i] != '\n') i++;
        (void)neg;
        if (!strcmp(w, "move")) cmd = 1; else if (!strcmp(w, "down")) cmd = 2;
        else if (!strcmp(w, "up")) cmd = 3; else if (!strcmp(w, "key")) cmd = 4; else continue;
        s_at[s_atn].t = t; s_at[s_atn].cmd = cmd; s_at[s_atn].a = a; s_at[s_atn].b = b; s_atn++;
    }
    s_at0 = plat_ticks();
}
static void at_run(void)
{
    u32 now;
    if (s_atn < 0) at_load();
    now = plat_ticks() - s_at0;
#ifdef MEMHOG
    { static int done; if (!done && now > 2200 && (done = 1)) {   /* fragment memory: fill with 12KB blocks, free every other one */
        static void *hog[512]; int k, nh = 0;
        while (nh < 512 && (hog[nh] = AllocMem(12288, MEMTYPE_ANY)) != NULL) nh++;
        for (k = 0; k < nh; k += 2) FreeMem(hog[k], 12288);
        printf("memhog: %d blocks, freed %d\n", nh, (nh + 1) / 2);
    }}
#endif
#ifdef FATALTEST
    if (now > 2000) plat_fatal("out of memory (%lu)", 65536UL);
#endif
    while (s_ati < s_atn && s_at[s_ati].t <= now) {
        ATCmd *c = &s_at[s_ati++];
        if (c->cmd == 1 || c->cmd == 2 || c->cmd == 3) { s_mx = c->a; s_my = c->b; cursor_update(); }
        if (c->cmd == 2) push_ev(1, 0, 0);
        if (c->cmd == 3) push_ev(2, 0, 0);
        if (c->cmd == 4) push_ev(4, c->a, 0);
    }
}
#endif

static void poll_pad(void)
{
    u32 now = plat_ticks(), b = 0, pressed, dt;
    int step;
#ifdef AUTOTEST
    at_run();
#endif
    if (now == s_lastPadTick) return;
    dt = now - s_lastPadTick;
    if (dt > 6) dt = 6;
    s_lastPadTick = now;
    s_nPoll++;
    /* A and B continuous so drags see the button held until it is really released */
    DoControlPad(1, &b, ControlUp | ControlDown | ControlLeft | ControlRight | ControlA | ControlB);
    pressed = b & ~s_buttons;
    if (s_menu) {
        /* save-memory manager: up/down are list keys (with repeat), the
           pointer stays put */
        u32 ud = b & (ControlUp | ControlDown);
        if (ud && ud == (s_buttons & (ControlUp | ControlDown))) {
            s_menuRep += (int)dt;
            if (s_menuRep >= 24) { s_menuRep = 18; pressed |= ud; }
        } else s_menuRep = 0;
        if (pressed & ControlUp) push_ev(4, KEY_UP, 0);
        if (pressed & ControlDown) push_ev(4, KEY_DOWN, 0);
        if (pressed & ControlA) push_ev(1, 0, 0);
        if (pressed & ControlB) push_ev(1, 0, 3);
        if (pressed & ControlC) push_ev(4, 27, 0);
        if (pressed & ControlStart) push_ev(4, 13, 0);
        s_buttons = b;
        return;
    }
    if (b & (ControlUp | ControlDown | ControlLeft | ControlRight)) {
        s_cursorSpeed += (int)dt;
        if (s_cursorSpeed > 12) s_cursorSpeed = 12;
    } else s_cursorSpeed = 0;
    /* step in 1/8 pixels, scaled by the pointer speed setting (MOUSE slider) */
    step = (1 + s_cursorSpeed / 3) * (int)dt * s_ptrScale[s_ptrSpeed];
    if (b & (ControlLeftShift | ControlRightShift)) step *= 3;
    if (b & ControlLeft) s_fx -= step;
    if (b & ControlRight) s_fx += step;
    if (b & ControlUp) s_fy -= step;
    if (b & ControlDown) s_fy += step;
    if (!(b & (ControlLeft | ControlRight))) s_fx = 0;
    if (!(b & (ControlUp | ControlDown))) s_fy = 0;
    s_mx += s_fx / 8; s_fx %= 8;
    s_my += s_fy / 8; s_fy %= 8;
    if (s_lockX >= 0) {
        s_mx = s_lockX;
        if (s_my < s_lockY0) s_my = s_lockY0;
        if (s_my > s_lockY1) s_my = s_lockY1;
    }
    if (s_mx < 0) s_mx = 0;
    if (s_mx > SCREEN_W - 1) s_mx = SCREEN_W - 1;
    if (s_my < 0) s_my = 0;
    if (s_my > SCREEN_H - 1) s_my = SCREEN_H - 1;
    if (s_mx - s_chx != s_cdrawX || s_my - s_chy != s_cdrawY) cursor_update();
    /* A = left click, B = right click (cycle cursor) */
    if (pressed & ControlA) push_ev(1, 0, 0);
    if ((s_buttons & ControlA) && !(b & ControlA)) push_ev(2, 0, 0);
    if (pressed & ControlB) push_ev(1, 0, 3);
    if ((s_buttons & ControlB) && !(b & ControlB)) push_ev(2, 0, 3);
    if (pressed & ControlC) push_ev(4, 27, 0);       /* ESC: icon bar */
    if (pressed & ControlStart) push_ev(4, 13, 0);   /* ENTER */
    if (pressed & ControlX) push_ev(4, 9, 0);        /* TAB: inventory */
    s_buttons = b;
}

int plat_poll(PlatEvent *ev)
{
    int got = 0;
    lock();
    if (!s_threaded) poll_pad();
    if (s_qn > 0) {
        *ev = s_q[0];
        memmove(s_q, s_q + 1, sizeof(PlatEvent) * (s_qn - 1));
        s_qn--;
        got = 1;
    }
    unlock();
    return got;
}

void plat_mouse(int *x, int *y)
{
    lock();
    if (!s_threaded) poll_pad();
    *x = s_mx; *y = s_my;
    unlock();
}

void *plat_alloc(u32 size)
{
    void *p = AllocMem((s32)(size ? size : 1) + 4, MEMTYPE_ANY);
    /* memory gets tight and fragmented over a long session: drop cached
       resources (they reload from disc when needed) until it fits */
    if (!p) {
        int freed = 0;
#ifdef NOEVICT
        if (0)
#endif
        while (!p && res_evict_lru()) {
            freed++;
            p = AllocMem((s32)(size ? size : 1) + 4, MEMTYPE_ANY);
        }
#ifdef AUTOTEST
        printf("alloc %lu: evicted %d resources -> %s\n", (unsigned long)size, freed, p ? "ok" : "still failing");
#endif
    }
#ifdef AUTOTEST
    if (size >= 8192 || !p) {
        MemInfo d, a;
        AvailMem(&d, MEMTYPE_DRAM); AvailMem(&a, MEMTYPE_ANY);
        printf("alloc %lu -> %s  dram free %lu/%lu largest %lu/%lu  any free %lu/%lu largest %lu/%lu\n", (unsigned long)size, p ? "ok" : "FAIL",
               d.minfo_SysFree, d.minfo_TaskFree, d.minfo_SysLargest, d.minfo_TaskLargest,
               a.minfo_SysFree, a.minfo_TaskFree, a.minfo_SysLargest, a.minfo_TaskLargest);
    }
#endif
    if (!p) plat_fatal("out of memory (%lu)", (unsigned long)size);
    *(u32 *)p = size;
    return (u8 *)p + 4;
}

void plat_free(void *p)
{
    u8 *q;
    if (!p) return;
    q = (u8 *)p - 4;
    FreeMem(q, (s32)(*(u32 *)q ? *(u32 *)q : 1) + 4);
}

static u8 *load_path(const char *path, u32 *len)
{
    FILE *f = fopen(path, "r");
    s32 n;
    u8 *buf;
    if (!f) return NULL;
    fseek(f, 0, 2);
    n = ftell(f);
    fseek(f, 0, 0);
    if (n < 0) { fclose(f); return NULL; }
    buf = (u8 *)plat_alloc((u32)n);
    {   /* read in 32KB pieces, refilling the music in between */
        s32 got = 0;
        while (got < n) {
            s32 k = n - got > 32768 ? 32768 : n - got;
            if ((s32)fread(buf + got, 1, k, f) != k) { fclose(f); plat_free(buf); return NULL; }
            got += k;
            plat_audio_poll();
        }
    }
    fclose(f);
    *len = (u32)n;
    return buf;
}

u8 *plat_load_file(const char *name, u32 *len)
{
    char path[64];
    u8 *b;
    sprintf(path, "/NVRAM/%s", name);
    b = load_path(path, len);
    if (b) return b;
    sprintf(path, "$boot/lsl5data/%s", name);
    return load_path(path, len);
}

/* NVRAM writes go through the file folio (stdio cannot create files there):
   create the file, allocate blocks, set its length, write whole blocks. */
int plat_save_file(const char *name, const u8 *data, u32 len)
{
    char path[64];
    Item file, io;
    IOInfo info;
    FileStatus st;
    u32 bs, nb, total;
    u8 *buf;
    Err r;
    sprintf(path, "/NVRAM/%s", name);
    DeleteFile(path);
    if (!len) return 1;
    if (CreateFile(path) < 0) return 0;
    file = OpenDiskFile(path);
    if (file < 0) { DeleteFile(path); return 0; }
    io = CreateIOReq(NULL, 0, file, 0);
    if (io < 0) { CloseDiskFile(file); DeleteFile(path); return 0; }
    memset(&info, 0, sizeof(info));
    info.ioi_Command = CMD_STATUS;
    info.ioi_Recv.iob_Buffer = &st;
    info.ioi_Recv.iob_Len = sizeof(st);
    r = DoIO(io, &info);
    bs = st.fs.ds_DeviceBlockSize;
    if (r < 0 || !bs) goto fail;
    nb = (len + bs - 1) / bs;
    memset(&info, 0, sizeof(info));
    info.ioi_Command = FILECMD_ALLOCBLOCKS;
    info.ioi_Offset = (s32)nb;
    if (DoIO(io, &info) < 0) goto fail;            /* NVRAM full */
    memset(&info, 0, sizeof(info));
    info.ioi_Command = FILECMD_SETEOF;
    info.ioi_Offset = (s32)len;
    if (DoIO(io, &info) < 0) goto fail;
    total = nb * bs;
    buf = (u8 *)AllocMem((s32)total, MEMTYPE_DMA | MEMTYPE_FILL);
    if (!buf) goto fail;
    memcpy(buf, data, len);
    memset(&info, 0, sizeof(info));
    info.ioi_Command = CMD_WRITE;
    info.ioi_Send.iob_Buffer = buf;
    info.ioi_Send.iob_Len = (s32)total;
    info.ioi_Offset = 0;
    r = DoIO(io, &info);
    FreeMem(buf, (s32)total);
    if (r < 0) goto fail;
    DeleteIOReq(io);
    CloseDiskFile(file);
    return 1;
fail:
    DeleteIOReq(io);
    CloseDiskFile(file);
    DeleteFile(path);
    return 0;
}

/* save-memory manager: every file in NVRAM, whatever game wrote it */
int plat_nv_list(NvFile *out, int max)
{
    Directory *dir = OpenDirectoryPath("/NVRAM");
    DirectoryEntry de;
    int n = 0;
    if (!dir) return 0;
    while (n < max && ReadDirectory(dir, &de) >= 0) {
        if (de.de_Flags & FILE_IS_DIRECTORY) continue;
        strncpy(out[n].name, de.de_FileName, 31); out[n].name[31] = 0;
        out[n].bytes = de.de_ByteCount;
        n++;
    }
    CloseDirectory(dir);
    return n;
}

void plat_nv_space(u32 *freeB, u32 *totalB)
{
    Item file, io;
    IOInfo info;
    FileSystemStat fst;
    *freeB = 0; *totalB = 0;
    file = OpenDiskFile("/NVRAM");
    if (file >= 0) {
        io = CreateIOReq(NULL, 0, file, 0);
        if (io >= 0) {
            memset(&info, 0, sizeof(info));
            memset(&fst, 0, sizeof(fst));
            info.ioi_Command = FILECMD_FSSTAT;
            info.ioi_Recv.iob_Buffer = &fst;
            info.ioi_Recv.iob_Len = sizeof(fst);
            if (DoIO(io, &info) >= 0 && FSSTAT_ISSET(fst.fst_BitMap, FSSTAT_FREE) &&
                FSSTAT_ISSET(fst.fst_BitMap, FSSTAT_SIZE) && fst.fst_BlockSize) {
                *freeB = fst.fst_Free * fst.fst_BlockSize;
                *totalB = fst.fst_Size * fst.fst_BlockSize;
            }
            DeleteIOReq(io);
        }
        CloseDiskFile(file);
    }
    if (!*totalB) {   /* no FSSTAT: assume the standard 32 KB */
        NvFile f[48];
        int n = plat_nv_list(f, 48), i;
        u32 used = 0;
        for (i = 0; i < n; i++) used += f[i].bytes;
        *totalB = 32768;
        *freeB = used > 32768 ? 0 : 32768 - used;
    }
}

void plat_delete_file_exact(const char *name)
{
    char path[64];
    sprintf(path, "/NVRAM/%.40s", name);
    DeleteFile(path);
}

void plat_delete_file(const char *name)
{
    char path[64];
    sprintf(path, "/NVRAM/%s", name);
    DeleteFile(path);
}

void plat_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}

void plat_fatal(const char *fmt, ...)
{
    va_list ap;
    static int s_inFatal;
    static char msg[160];
    va_start(ap, fmt);
    vsprintf(msg, fmt, ap);
    va_end(ap);
    printf("LSL5 FATAL: %s\n", msg);
    if (!s_inFatal && g_menuPort) {
        /* show it: a silent freeze looks like a soft lock */
        extern int g_fullDirty;
        Rect r;
        s_inFatal = 1;
        g_curPort = g_menuPort;
        r.left = 0; r.top = 0; r.right = 320; r.bottom = 24;
        port_fill_rect(r, 1, 0, 0, 0);
        r.left = 4; r.top = 2; r.right = 316;
        port_draw_text("LSL5 error - please report:", r, 0, 0, 255, 0, 0);
        r.top = 12;
        port_draw_text(msg, r, 0, 0, 255, 0, 0);
        g_fullDirty = 1;
        gfx_present();
    }
    for (;;) WaitVBL(s_vblIO, 60);
}

/* ---- BBNS presents: the full-screen title card (lsl5data/BBNS.555, 320x240
   RGB555), faded in and out through the screen's colour table so the pixels
   are written only once ---- */
static void splash_level(int level)     /* 0 = black .. 256 = full */
{
    u32 e[32];
    int i;
    for (i = 0; i < 32; i++) {
        int v = ((i * 255 / 31) * level) >> 8;
        e[i] = MakeCLUTColorEntry(i, v, v, v);
    }
    SetScreenColors(s_sc.sc_Screens[0], e, 32);
}

static void splash(void)
{
    FILE *f;
    u16 *img, *fb = (u16 *)s_sc.sc_Bitmaps[0]->bm_Buffer;
    int x, y, k;
    img = (u16 *)AllocMem(320 * 240 * 2, MEMTYPE_ANY);
    if (!img) return;
    f = fopen("$boot/lsl5data/BBNS.555", "r");
    if (!f || fread(img, 2, 320 * 240, f) != 320 * 240) {
        if (f) fclose(f);
        FreeMem(img, 320 * 240 * 2);
        return;
    }
    fclose(f);
    splash_level(0);
    for (y = 0; y < 240; y++)
        for (x = 0; x < 320; x++) fb[(y >> 1) * 640 + x * 2 + (y & 1)] = img[y * 320 + x];
    FreeMem(img, 320 * 240 * 2);
    for (k = 1; k <= 16; k++) { splash_level(k * 16); WaitVBL(s_vblIO, 2); }   /* ~0.5 s */
    WaitVBL(s_vblIO, 150);                                                  /* 2.5 s */
    for (k = 15; k >= 0; k--) { splash_level(k * 16); WaitVBL(s_vblIO, 2); }
    memset(fb, 0, 320 * 240 * 2);
    ResetScreenColors(s_sc.sc_Screens[0]);
}

/* ---- entry ---- */
#include "../src/vm.h"

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    plat_init();
#ifndef AUTOTEST
    splash();
#endif
    plat_audio_init();
    res_init();
    gfx_init();
    vm_init();
    vm_run_game();
    plat_shutdown();
    return 0;
}
