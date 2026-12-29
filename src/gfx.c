/* SCI1 VGA graphics: palette, pictures, views, fonts, ports/windows, compositing. */
#include <string.h>
#include <stdlib.h>
#include "sci.h"
#ifndef TDO
#include <stdio.h>
#include <stdlib.h>
#endif

u8 g_visual[SCREEN_W * SCREEN_H];
u8 g_priority[SCREEN_W * SCREEN_H];
u8 g_control[SCREEN_W * SCREEN_H];
u8 g_frame[SCREEN_W * SCREEN_H];
static u8 s_tmpPri[SCREEN_W * SCREEN_H];
/* Overlay: what the game draws straight onto the screen in the window
   manager / menu ports (custom-drawn windows like the inventory).  In SCI
   that paint covers the actors until the game restores the bits under it,
   so it is composited above the cast; RestoreBits and new pictures clear it. */
static u8 s_ov[SCREEN_W * SCREEN_H];
static u8 s_ovMask[SCREEN_W * SCREEN_H / 8];
static int s_ovAny;
#define WM_SET(m, o) ((m)[(o) >> 3] |= (u8)(1 << ((o) & 7)))
#define WM_GET(m, o) ((m)[(o) >> 3] & (1 << ((o) & 7)))
#define OV_SET(o)  (s_ovMask[(o) >> 3] |= (u8)(1 << ((o) & 7)))
#define OV_CLR(o)  (s_ovMask[(o) >> 3] &= (u8)~(1 << ((o) & 7)))
#define OV_GET(o)  (s_ovMask[(o) >> 3] & (1 << ((o) & 7)))
static void ov_clear_all(void) { memset(s_ovMask, 0, sizeof(s_ovMask)); s_ovAny = 0; }
u8 g_palette[256 * 3];
u8 g_palUsed[256];
int g_palIntensity[256];
int g_picNotValid;

static u8 s_bands[200];
static int s_bandCount = 14, s_bandTop = 42, s_bandBottom = 200;

CastDraw g_cast[128];
int g_castCount;
int g_fullDirty = 1;
int g_picStyle = -1;   /* show style of the last DrawPic, used by the next present */
int g_dirtyTop, g_dirtyBottom;
static Rect s_prevCast;
static int s_havePrevCast;

/* background/window regions changed since the last compose (global coords) */
#define MAX_PEND 16
static Rect s_pend[MAX_PEND];
static int s_npend;

void gfx_mark(int l, int t, int r, int b)
{
    Rect x;
    int i;
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > SCREEN_W) r = SCREEN_W;
    if (b > SCREEN_H) b = SCREEN_H;
    if (r <= l || b <= t) return;
    x.left = (s16)l; x.top = (s16)t; x.right = (s16)r; x.bottom = (s16)b;
    for (i = 0; i < s_npend; i++) {
        Rect *d = &s_pend[i];
        if (x.left <= d->right && x.right >= d->left && x.top <= d->bottom && x.bottom >= d->top) {
            if (x.left < d->left) d->left = x.left;
            if (x.top < d->top) d->top = x.top;
            if (x.right > d->right) d->right = x.right;
            if (x.bottom > d->bottom) d->bottom = x.bottom;
            return;
        }
    }
    if (s_npend < MAX_PEND) s_pend[s_npend++] = x;
    else g_fullDirty = 1;
}

Port g_ports[MAX_PORTS];
Port *g_curPort;
Port *g_wmgrPort;
static Port s_menuPort;
Port *g_menuPort = &s_menuPort;
Port *g_picPort;
static int s_zCounter;

int g_cursorX = 160, g_cursorY = 100;
static int s_cursorVisible = 1;
static u8 s_cursorBits[16 * 16 * 4];   /* up to 64x64? keep 32x32 */
static int s_cursorW, s_cursorH, s_cursorHX, s_cursorHY, s_cursorKey;

/* ======================= fast memory ======================= */

void copy32(void *d, const void *s, u32 bytes)
{
    u32 *dw = (u32 *)d;
    const u32 *sw = (const u32 *)s;
    u32 n = bytes >> 5;
    if ((((u32)d | (u32)s) & 3) || (bytes & 31)) { memcpy(d, s, bytes); return; }
    while (n--) {
        u32 a = sw[0], b = sw[1], c = sw[2], e = sw[3];
        dw[0] = a; dw[1] = b; dw[2] = c; dw[3] = e;
        a = sw[4]; b = sw[5]; c = sw[6]; e = sw[7];
        dw[4] = a; dw[5] = b; dw[6] = c; dw[7] = e;
        dw += 8; sw += 8;
    }
}

int eq32(const void *a, const void *b, u32 bytes)
{
    const u32 *x = (const u32 *)a, *y = (const u32 *)b;
    u32 n = bytes >> 5;
    if ((((u32)a | (u32)b) & 3) || (bytes & 31)) return memcmp(a, b, bytes) == 0;
    while (n--) {
        if ((x[0] ^ y[0]) | (x[1] ^ y[1]) | (x[2] ^ y[2]) | (x[3] ^ y[3]) |
            (x[4] ^ y[4]) | (x[5] ^ y[5]) | (x[6] ^ y[6]) | (x[7] ^ y[7])) return 0;
        x += 8; y += 8;
    }
    return 1;
}

/* ======================= palette ======================= */

static int s_palGen = 1;

void gfx_apply_pal_data(const u8 *data)
{
    /* forced insert (pictures, palette resources) */
    const u8 *p = data + 260;
    int i;
    for (i = 1; i < 255; i++) {
        if (p[i * 4]) {
            g_palette[i * 3 + 0] = p[i * 4 + 1];
            g_palette[i * 3 + 1] = p[i * 4 + 2];
            g_palette[i * 3 + 2] = p[i * 4 + 3];
            g_palUsed[i] = 1;
        }
    }
    s_palGen++;
}

static int pal_match(int r, int g, int b)
{
    int i, best = 0, bd = 0x7FFFFFFF;
    for (i = 0; i < 256; i++) {
        int dr = g_palette[i * 3] - r, dg = g_palette[i * 3 + 1] - g, db = g_palette[i * 3 + 2] - b;
        int d = dr * dr + dg * dg + db * db;
        if (d < bd) { bd = d; best = i; if (!d) break; }
    }
    return best;
}

/* SCI1 merge of a view palette into the system palette; fills map */
static void pal_merge(const u8 *data, u8 *map)
{
    const u8 *p = data + 260;
    int i, j;
    for (i = 0; i < 256; i++) map[i] = (u8)i;
    for (i = 1; i < 255; i++) {
        int r, g, b, m;
        if (!p[i * 4]) continue;
        r = p[i * 4 + 1]; g = p[i * 4 + 2]; b = p[i * 4 + 3];
        if (!g_palUsed[i]) {
            g_palette[i * 3] = (u8)r; g_palette[i * 3 + 1] = (u8)g; g_palette[i * 3 + 2] = (u8)b;
            g_palUsed[i] = 1;
            continue;
        }
        if (g_palette[i * 3] == r && g_palette[i * 3 + 1] == g && g_palette[i * 3 + 2] == b) continue;
        m = pal_match(r, g, b);
        if (g_palette[m * 3] == r && g_palette[m * 3 + 1] == g && g_palette[m * 3 + 2] == b) { map[i] = (u8)m; continue; }
        for (j = 1; j < 255; j++) if (!g_palUsed[j]) break;
        if (j < 255) {
            g_palette[j * 3] = (u8)r; g_palette[j * 3 + 1] = (u8)g; g_palette[j * 3 + 2] = (u8)b;
            g_palUsed[j] = 1;
            map[i] = (u8)j;
        } else map[i] = (u8)m;
    }
}

void gfx_reset_pal_usage(void)
{
    int i;
    for (i = 1; i < 255; i++) g_palUsed[i] = 0;
    s_palGen++;
}

void gfx_load_palette(int num)
{
    Res *r = res_get(RES_PALETTE, num);
    if (r && r->size >= 260 + 1024) gfx_apply_pal_data(r->data);
}

/* ======================= priority bands ======================= */

void gfx_set_bands(int count, int top, int bottom)
{
    s32 bandSize;
    int y;
    if (count != -1) s_bandCount = count;
    if (top < 0) top = 0;
    if (bottom > 200) bottom = 200;
    if (bottom <= top) bottom = top + 1;
    s_bandTop = top; s_bandBottom = bottom;
    bandSize = ((s32)(s_bandBottom - s_bandTop) * 2000L) / s_bandCount;
    if (bandSize <= 0) bandSize = 1;
    for (y = 0; y < s_bandTop; y++) s_bands[y] = 0;
    for (y = s_bandTop; y < s_bandBottom; y++)
        s_bands[y] = (u8)(1 + (((s32)(y - s_bandTop) * 2000L) / bandSize));
    if (s_bandCount == 15) {
        y = s_bandBottom;
        while (y > 0 && s_bands[--y] == s_bandCount) s_bands[y]--;
    }
    for (y = s_bandBottom; y < 200; y++) s_bands[y] = (u8)s_bandCount;
    if (s_bandBottom == 200) s_bandBottom--;
}

static void set_bands_explicit(const u8 *d)
{
    int i = 0, inx;
    for (inx = 0; inx < 14; inx++) {
        int pr = d[inx];
        while (i < pr && i < 200) s_bands[i++] = (u8)inx;
    }
    while (i < 200) s_bands[i++] = (u8)inx;
}

int gfx_coord_to_pri(int y)
{
    if (y < s_bandTop) return s_bands[s_bandTop];
    if (y > s_bandBottom) return s_bands[s_bandBottom];
    return s_bands[y];
}

int gfx_pri_to_coord(int pri)
{
    int y;
    for (y = 0; y <= s_bandBottom; y++)
        if (s_bands[y] == pri) return y;
    return s_bandBottom;
}

/* ======================= picture ======================= */

static int pic_ox, pic_oy;          /* port origin */
static Rect pic_clip;               /* global clip */

static void pic_put(int x, int y, int mask, int col, int pri, int ctl)
{
    int o;
    if (x < pic_clip.left || x >= pic_clip.right || y < pic_clip.top || y >= pic_clip.bottom) return;
    o = y * SCREEN_W + x;
    if (mask & 1) g_visual[o] = (u8)col;
    if (mask & 2) g_priority[o] = (u8)pri;
    if (mask & 4) g_control[o] = (u8)ctl;
}

static void pic_line(int x0, int y0, int x1, int y1, int mask, int col, int pri, int ctl)
{
    int dx, dy, sx, sy, err, e2;
    x0 += pic_ox; x1 += pic_ox; y0 += pic_oy; y1 += pic_oy;
    dx = x1 > x0 ? x1 - x0 : x0 - x1;
    dy = y1 > y0 ? y1 - y0 : y0 - y1;
    sx = x0 < x1 ? 1 : -1;
    sy = y0 < y1 ? 1 : -1;
    err = dx - dy;
    for (;;) {
        pic_put(x0, y0, mask, col, pri, ctl);
        if (x0 == x1 && y0 == y1) break;
        e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx) { err += dx; y0 += sy; }
    }
}

/* simple explicit-stack scanline flood fill (ScummVM / Sierra semantics) */
#define FILL_STACK 2048
static s16 s_fillStack[FILL_STACK * 2];

static void pic_fill(int x, int y, int col, int pri, int ctl)
{
    int mask = 0, mv, sc, sp, sk, sptr = 0, pops = 0;
    int bl, bt, br, bb;
    u8 *plane;
    if (col != 255) mask |= 1;
    if (pri != 255) mask |= 2;
    if (ctl != 255) mask |= 4;
    x += pic_ox; y += pic_oy;
    if (x < pic_clip.left || x >= pic_clip.right || y < pic_clip.top || y >= pic_clip.bottom) return;
    sc = g_visual[y * SCREEN_W + x];
    sp = g_priority[y * SCREEN_W + x];
    sk = g_control[y * SCREEN_W + x];
    if (mask & 1) {
        if (col == 255 || sc != 255) return;
    } else if (mask & 2) {
        if (pri == 0 || sp != 0) return;
    } else if (mask & 4) {
        if (ctl == 0 || sk != 0) return;
    }
    if ((mask & 1) && sc == col) mask ^= 1;
    if ((mask & 2) && sp == pri) mask ^= 2;
    if ((mask & 4) && sk == ctl) mask ^= 4;
    if (!mask) return;
    /* match on one plane (the first one being drawn), as Sierra did */
    if (mask & 1) { plane = g_visual; mv = sc; }
    else if (mask & 2) { plane = g_priority; mv = sp; }
    else { plane = g_control; mv = sk; }
    bl = pic_clip.left; bt = pic_clip.top; br = pic_clip.right - 1; bb = pic_clip.bottom - 1;

    s_fillStack[0] = (s16)x; s_fillStack[1] = (s16)y; sptr = 1;
    while (sptr > 0) {
        int px, py, l, r, k, n;
        const u8 *row;
        sptr--;
        if (!(++pops & 63)) plat_audio_poll();
        px = s_fillStack[sptr * 2]; py = s_fillStack[sptr * 2 + 1];
        row = plane + py * SCREEN_W;
        if (row[px] != mv) continue;
        l = r = px;
        while (l > bl && row[l - 1] == mv) l--;
        while (r < br && row[r + 1] == mv) r++;
        /* seeds above and below: one per run of matching pixels (scan before
           filling: when the match plane is drawn the row changes) */
        for (k = -1; k <= 1; k += 2) {
            int ny = py + k, inrun = 0, xx;
            const u8 *nr;
            if (ny < bt || ny > bb) continue;
            nr = plane + ny * SCREEN_W;
            for (xx = l; xx <= r; xx++) {
                if (nr[xx] == mv) {
                    if (!inrun && sptr < FILL_STACK) {
                        s_fillStack[sptr * 2] = (s16)xx; s_fillStack[sptr * 2 + 1] = (s16)ny; sptr++;
                    }
                    inrun = 1;
                } else inrun = 0;
            }
        }
        n = r - l + 1;
        if (mask & 1) memset(g_visual + py * SCREEN_W + l, col, n);
        if (mask & 2) memset(g_priority + py * SCREEN_W + l, pri, n);
        if (mask & 4) memset(g_control + py * SCREEN_W + l, ctl, n);
    }
}

static void pic_pattern(int x, int y, int code, int col, int pri, int ctl)
{
    int size = code & 7, mask = 0, xx, yy;
    if (col != 255) mask |= 1;
    if (pri != 255) mask |= 2;
    if (ctl != 255) mask |= 4;
    y -= size; if (y < 0) y = 0;
    x -= size; if (x < 0) x = 0;
    for (yy = 0; yy <= size * 2; yy++) {
        for (xx = 0; xx <= size * 2 + 1; xx++) {
            if (!(code & 0x10)) {
                /* circle */
                int dx2 = (xx * 2 - (size * 2 + 1));
                int dy2 = (yy * 2 - size * 2);
                int r2 = (size * 2 + 1) * (size * 2 + 1);
                if (dx2 * dx2 + dy2 * dy2 > r2) continue;
            }
            pic_put(x + xx + pic_ox, y + yy + pic_oy, mask, col, pri, ctl);
        }
    }
}

static void unpack_rle(const u8 *rle, u32 avail, u8 *out, u32 count, u8 clearKey)
{
    u32 n = 0, pos = 0;
    memset(out, clearKey, count);
    while (n < count && pos < avail) {
        u8 b = rle[pos++];
        u32 run = b & 0x3F;
        switch (b & 0xC0) {
        case 0x40:
            run += 64;
            /* fall through */
        case 0x00:
            while (run-- && n < count && pos < avail) out[n++] = rle[pos++];
            break;
        case 0x80: {
            u8 c = rle[pos++];
            while (run-- && n < count) out[n++] = c;
            break;
        }
        default:
            n += run;
            break;
        }
    }
}

static u8 s_celBuf[320 * 200];

static void pic_embedded_cel(const u8 *d, u32 size, int x, int y, int pri)
{
    int w = LE16(d), h = LE16(d + 2), yy, x0, x1;
    u8 key = d[6];
    if (w <= 0 || h <= 0 || (u32)w * h > sizeof(s_celBuf)) return;
    unpack_rle(d + 8, size > 8 ? size - 8 : 0, s_celBuf, (u32)w * h, key);
    x += pic_ox; y += pic_oy;
    /* clip the columns once */
    x0 = x < pic_clip.left ? pic_clip.left - x : 0;
    x1 = x + w > pic_clip.right ? pic_clip.right - x : w;
    if (x0 >= x1) return;
    for (yy = 0; yy < h; yy++) {
        int gy = y + yy, n = x1 - x0, k;
        const u8 *src;
        u8 *vis, *pp;
        if (gy < pic_clip.top || gy >= pic_clip.bottom) continue;
        if (!(yy & 7)) plat_audio_poll();
        src = s_celBuf + yy * w + x0;
        vis = g_visual + gy * SCREEN_W + x + x0;
        if (pri <= 15) {
            /* as SSCI (see ScummVM drawCelData): a full draw uses priority 0,
               an overlay the current pic priority; either way the cel only
               covers pixels at or below it and writes its priority, so
               addToPics redrawn later stay behind it */
            u8 p8 = (u8)pri;
            pp = g_priority + gy * SCREEN_W + x + x0;
            for (k = 0; k < n; k++) {
                u8 c = src[k];
                if (c != key && p8 >= pp[k]) { pp[k] = p8; vis[k] = c; }
            }
        } else {
            for (k = 0; k < n; k++) { u8 c = src[k]; if (c != key) vis[k] = c; }
        }
    }
}

#define ABS_COORDS(d, p, x, y) do { u8 b_ = d[p++]; x = ((b_ & 0xF0) << 4) | d[p++]; y = ((b_ & 0x0F) << 8) | d[p++]; } while (0)

static void draw_pic_body(int num, int clear);

/* HMIRROR (DrawPic style $4000): the picture flipped left-right.  Drawn
   normally onto the cleared screen, then the three planes are flipped row
   by row within the picture port (an overlay is drawn as is). */
void gfx_draw_pic(int num, int clear, int mirror)
{
    draw_pic_body(num, clear);
    if (mirror && clear) {
        int y, l = pic_clip.left, r = pic_clip.right - 1;
        for (y = pic_clip.top; y < pic_clip.bottom; y++) {
            u8 *pl[3]; int k, a, b;
            pl[0] = g_visual + y * SCREEN_W; pl[1] = g_priority + y * SCREEN_W; pl[2] = g_control + y * SCREEN_W;
            for (k = 0; k < 3; k++)
                for (a = l, b = r; a < b; a++, b--) { u8 t = pl[k][a]; pl[k][a] = pl[k][b]; pl[k][b] = t; }
        }
    }
}

static void draw_pic_body(int num, int clear)
{
    Res *r = res_get(RES_PIC, num);
    const u8 *d;
    u32 p = 0, n;
    int col = 0, pri = 255, ctl = 255, pcode = 0, ptex = 0, op, x, y, x1, y1;
    if (clear) ov_clear_all();
    g_fullDirty = 1;
    pic_ox = g_picPort->left; pic_oy = g_picPort->top;
    pic_clip.left = (s16)(g_picPort->left + g_picPort->rect.left);
    pic_clip.top = (s16)(g_picPort->top + g_picPort->rect.top);
    pic_clip.right = (s16)(g_picPort->left + g_picPort->rect.right);
    pic_clip.bottom = (s16)(g_picPort->top + g_picPort->rect.bottom);
    if (pic_clip.right > SCREEN_W) pic_clip.right = SCREEN_W;
    if (pic_clip.bottom > SCREEN_H) pic_clip.bottom = SCREEN_H;
    if (clear) {
        int yy;
        gfx_reset_pal_usage();
        for (yy = pic_clip.top; yy < pic_clip.bottom; yy++) {
            memset(g_visual + yy * SCREEN_W + pic_clip.left, 255, pic_clip.right - pic_clip.left);
            memset(g_priority + yy * SCREEN_W + pic_clip.left, 0, pic_clip.right - pic_clip.left);
            memset(g_control + yy * SCREEN_W + pic_clip.left, 0, pic_clip.right - pic_clip.left);
        }
    }
    g_picNotValid = 1;
    if (!r) { plat_log("pic %d missing\n", num); return; }
    d = r->data; n = r->size;
    while (p < n) {
        plat_audio_poll();
        op = d[p++];
        switch (op) {
        case 0xF0: col = d[p++]; break;
        case 0xF1: col = 255; break;
        case 0xF2: pri = d[p++] & 0x0F; break;
        case 0xF3: pri = 255; break;
        case 0xFB: ctl = d[p++] & 0x0F; break;
        case 0xFC: ctl = 255; break;
        case 0xF7: /* short relative lines */
            ABS_COORDS(d, p, x, y);
            while (p < n && d[p] < 0xF0) {
                u8 b = d[p++];
                x1 = x; y1 = y;
                if (b & 0x80) x1 -= (b >> 4) & 7; else x1 += b >> 4;
                if (b & 0x08) y1 -= b & 7; else y1 += b & 7;
                pic_line(x, y, x1, y1, (col != 255) | ((pri != 255) << 1) | ((ctl != 255) << 2), col, pri, ctl);
                x = x1; y = y1;
            }
            break;
        case 0xF5: /* medium relative lines */
            ABS_COORDS(d, p, x, y);
            while (p < n && d[p] < 0xF0) {
                u8 b = d[p++];
                x1 = x; y1 = y;
                if (b & 0x80) y1 -= b & 0x7F; else y1 += b;
                b = d[p++];
                if (b & 0x80) x1 -= 128 - (b & 0x7F); else x1 += b;
                pic_line(x, y, x1, y1, (col != 255) | ((pri != 255) << 1) | ((ctl != 255) << 2), col, pri, ctl);
                x = x1; y = y1;
            }
            break;
        case 0xF6: /* long lines */
            ABS_COORDS(d, p, x, y);
            while (p < n && d[p] < 0xF0) {
                ABS_COORDS(d, p, x1, y1);
                pic_line(x, y, x1, y1, (col != 255) | ((pri != 255) << 1) | ((ctl != 255) << 2), col, pri, ctl);
                x = x1; y = y1;
            }
            break;
        case 0xF8: /* fill */
            while (p < n && d[p] < 0xF0) {
                ABS_COORDS(d, p, x, y);
                pic_fill(x, y, col, pri, ctl);
            }
            break;
        case 0xF9: pcode = d[p++]; break;
        case 0xFA: /* absolute patterns */
            while (p < n && d[p] < 0xF0) {
                if (pcode & 0x20) ptex = d[p++];
                ABS_COORDS(d, p, x, y);
                pic_pattern(x, y, pcode, col, pri, ctl);
            }
            break;
        case 0xF4: /* short relative patterns */
            if (pcode & 0x20) ptex = d[p++];
            ABS_COORDS(d, p, x, y);
            pic_pattern(x, y, pcode, col, pri, ctl);
            while (p < n && d[p] < 0xF0) {
                u8 b;
                if (pcode & 0x20) ptex = d[p++];
                b = d[p++];
                if (b & 0x80) x -= (b >> 4) & 7; else x += b >> 4;
                if (b & 0x08) y -= b & 7; else y += b & 7;
                pic_pattern(x, y, pcode, col, pri, ctl);
            }
            break;
        case 0xFD: /* medium relative patterns */
            if (pcode & 0x20) ptex = d[p++];
            ABS_COORDS(d, p, x, y);
            pic_pattern(x, y, pcode, col, pri, ctl);
            while (p < n && d[p] < 0xF0) {
                u8 b;
                if (pcode & 0x20) ptex = d[p++];
                b = d[p++];
                if (b & 0x80) y -= b & 0x7F; else y += b;
                b = d[p++];
                if (b & 0x80) x -= 128 - (b & 0x7F); else x += b;
                pic_pattern(x, y, pcode, col, pri, ctl);
            }
            break;
        case 0xFE: {
            int sub = d[p++];
            switch (sub) {
            case 0x00:
                while (p < n && d[p] < 0xF0) p++;
                break;
            case 0x01: {
                u32 sz;
                ABS_COORDS(d, p, x, y);
                sz = LE16(d + p); p += 2;
                pic_embedded_cel(d + p, sz, x, y, clear ? 0 : pri);
                p += sz;
                break;
            }
            case 0x02:
                gfx_apply_pal_data(d + p);
                p += 256 + 4 + 1024;
                break;
            case 0x03:
                gfx_set_bands(-1, LE16(d + p), LE16(d + p + 2));
                p += 4;
                break;
            case 0x04:
                set_bands_explicit(d + p);
                p += 14;
                break;
            default:
                plat_log("pic %d: unknown opx %d at %lu\n", num, sub, (unsigned long)p);
                return;
            }
            break;
        }
        case 0xFF:
            return;
        default:
            plat_log("pic %d: unknown op %02x at %lu\n", num, op, (unsigned long)(p - 1));
            return;
        }
    }
    (void)ptex;
}

/* ======================= views ======================= */

int view_num_loops(int view)
{
    Res *r = res_get(RES_VIEW, view);
    if (!r) return 0;
    return r->data[0];
}

static const u8 *loop_data(Res *r, int loop, int *mirror)
{
    int nl = r->data[0];
    u16 mb = LE16(r->data + 2);
    if (nl == 0) return NULL;
    if (loop < 0) loop = 0;
    if (loop >= nl) loop = nl - 1;
    if (mirror) *mirror = (mb >> loop) & 1;
    return r->data + LE16(r->data + 8 + loop * 2);
}

int view_num_cels(int view, int loop)
{
    Res *r = res_get(RES_VIEW, view);
    const u8 *ld;
    if (!r) return 0;
    ld = loop_data(r, loop, NULL);
    return ld ? LE16(ld) : 0;
}

int view_get_cel(int view, int loop, int cel, CelInfo *ci)
{
    Res *r = res_get(RES_VIEW, view);
    const u8 *ld, *cd;
    int nc, mirror = 0;
    if (!r) return 0;
    ld = loop_data(r, loop, &mirror);
    if (!ld) return 0;
    nc = LE16(ld);
    if (nc == 0) return 0;
    if (cel < 0) cel = 0;
    if (cel >= nc) cel = nc - 1;
    cd = r->data + LE16(ld + 4 + cel * 2);
    ci->width = (s16)LE16(cd);
    ci->height = (s16)LE16(cd + 2);
    ci->dx = (s8)cd[4];
    if (mirror) ci->dx = -ci->dx;   /* a mirrored loop mirrors the displacement too */
    ci->dy = cd[5];
    ci->clearKey = cd[6];
    ci->mirror = mirror;
    ci->rle = cd + 8;
    return 1;
}

#define VMAP_SLOTS 12
typedef struct { int view, gen; u32 stamp; u8 map[256]; } VMapSlot;
static VMapSlot s_vmaps[VMAP_SLOTS];
static u32 s_vmStamp;
static const u8 *s_curMap;

/* returns remap table for a view (NULL if no embedded palette) */
static const u8 *view_map(int view)
{
    Res *r;
    u16 po;
    int i, lru = 0;
    for (i = 0; i < VMAP_SLOTS; i++)
        if (s_vmaps[i].view == view + 1 && s_vmaps[i].gen == s_palGen) { s_vmaps[i].stamp = ++s_vmStamp; return s_vmaps[i].map; }
    r = res_get(RES_VIEW, view);
    if (!r) return NULL;
    po = LE16(r->data + 6);
    if (!po || po == 0x100 || po + 260 + 1024 > r->size) return NULL;
    for (i = 1; i < VMAP_SLOTS; i++) if (s_vmaps[i].stamp < s_vmaps[lru].stamp) lru = i;
    pal_merge(r->data + po, s_vmaps[lru].map);
    s_vmaps[lru].view = view + 1;
    s_vmaps[lru].gen = s_palGen;
    s_vmaps[lru].stamp = ++s_vmStamp;
    return s_vmaps[lru].map;
}

void view_apply_palette(int view)
{
    s_curMap = view_map(view);
}

/* draw cel with upper-left at global (x,y) into dst (index = (gy-oy)*pitch + gx-ox).
   dpri (if non-NULL) is a full-screen priority plane indexed globally. */
/* decoded-cel cache: animated actors redraw the same few cels every cycle,
   and RLE-decoding them each time was the biggest cost of a compose.
   Simple arena; when it fills up everything is dropped and refilled. */
#define CC_ARENA (96UL * 1024UL)
#define CC_SLOTS 64
typedef struct { int view, loop, cel; const u8 *src; u8 *pix; } CelCache;
static u8 s_ccArena[CC_ARENA];
static u32 s_ccUsed;
static CelCache s_cc[CC_SLOTS];
static int s_ccN, s_ccHint;

void cel_cache_flush(void) { s_ccN = 0; s_ccUsed = 0; s_ccHint = 0; }

static const u8 *cel_pixels(int view, int loop, int cel, const CelInfo *ci, Res *r);

/* control panel (view 995): the DETAIL label (loop 0 cel 4, 32x9) becomes
   MOUSE for the pointer-speed slider, built from the panel's own letters:
   M, O, U from VOLUME (cel 3) and S, E from SPEED (cel 2) */
static u8 s_mouseLabel[32 * 9];
static int s_mouseLabelOk;
static const u8 *mouse_label(void)
{
    static const struct { int cel, x0, x1; } part[5] = {
        { 3, 23, 30 }, { 3, 6, 11 }, { 3, 17, 22 }, { 2, 0, 4 }, { 2, 10, 14 } };
    static u8 src[2][37 * 9];
    int i, y, x, w[2];
    if (s_mouseLabelOk) return s_mouseLabel;
    for (i = 0; i < 2; i++) {
        CelInfo ci;
        Res *r = res_get(RES_VIEW, 995);
        const u8 *p;
        if (!r || !view_get_cel(995, 0, 3 - i, &ci) || ci.width > 37 || ci.height != 9) return NULL;
        p = cel_pixels(995, 0, 3 - i, &ci, r);
        memcpy(src[i], p, (u32)ci.width * 9);
        w[i] = ci.width;
    }
    /* background: the plain label colour, the first pixel of DETAIL's top row */
    {
        CelInfo ci;
        Res *r = res_get(RES_VIEW, 995);
        const u8 *p;
        if (!r || !view_get_cel(995, 0, 4, &ci) || ci.width != 32 || ci.height != 9) return NULL;
        p = cel_pixels(995, 0, 4, &ci, r);
        memset(s_mouseLabel, p[4], sizeof(s_mouseLabel));
    }
    x = 1;
    for (i = 0; i < 5; i++) {
        int s = part[i].cel == 3 ? 0 : 1, n = part[i].x1 - part[i].x0 + 1;
        for (y = 0; y < 9; y++) memcpy(s_mouseLabel + y * 32 + x, src[s] + y * w[s] + part[i].x0, n);
        x += n;
    }
    s_mouseLabelOk = 1;
    return s_mouseLabel;
}

/* control panel QUIT button (view 995 loop 5, cel 0 up / 1 pressed) becomes
   ERASE for the save-memory manager, in the panel's own button lettering:
   E, A, S from SAVE (loop 2), R from RESTORE (loop 3), recoloured to QUIT's
   pink.  The pressed cels are the same drawing one pixel down and right. */
static u8 s_eraseLabel[2][50 * 15];
static int s_eraseOk[2];
static const u8 *erase_label(int state)
{
    static const struct { int loop, x0, x1; } part[5] = {
        { 2, 32, 38 }, { 3, 3, 9 }, { 2, 19, 25 }, { 2, 11, 18 }, { 2, 32, 38 } };
    static u8 src[50 * 15];
    u8 *out = s_eraseLabel[state];
    int i, y, x, c, sh = state, tot = 0;
    CelInfo ci;
    Res *r = res_get(RES_VIEW, 995);
    if (s_eraseOk[state]) return out;
    if (!r || !view_get_cel(995, 5, state, &ci) || ci.width != 50 || ci.height != 15) return NULL;
    memcpy(out, cel_pixels(995, 5, state, &ci, r), sizeof(s_eraseLabel[0]));
    for (y = 3 + sh; y < 12 + sh; y++) memset(out + y * 50 + 3 + sh, 31, 44);   /* clear QUIT */
    for (i = 0; i < 5; i++) tot += part[i].x1 - part[i].x0 + 1;
    x = 3 + (44 - tot) / 2;
    for (i = 0; i < 5; i++) {
        if (!view_get_cel(995, part[i].loop, state, &ci) || ci.width != 50 || ci.height != 15) return NULL;
        memcpy(src, cel_pixels(995, part[i].loop, state, &ci, r), sizeof(src));
        for (y = 3; y < 12; y++)
            for (c = part[i].x0; c <= part[i].x1; c++) {
                u8 v = src[(y + sh) * 50 + c + sh];
                if (v == 11 || v == 35) v = 15;          /* SAVE red / RESTORE green -> pink */
                out[(y + sh) * 50 + x + sh + (c - part[i].x0)] = v;
            }
        x += part[i].x1 - part[i].x0 + 1;
    }
    s_eraseOk[state] = 1;
    return out;
}

static const u8 *cel_pixels(int view, int loop, int cel, const CelInfo *ci, Res *r)
{
    static int building;
    u32 sz = (u32)ci->width * ci->height, need = (sz + 3) & ~3UL;
    int i;
    if (view == 995 && loop == 0 && cel == 4 && !building) {
        const u8 *m;
        building = 1; m = mouse_label(); building = 0;
        if (m) return m;
    }
    if (view == 995 && loop == 5 && (cel == 0 || cel == 1) && !building) {
        const u8 *m;
        building = 1; m = erase_label(cel); building = 0;
        if (m) return m;
    }
    if (r->data[1] & 0x40) return ci->rle;           /* stored uncompressed */
    for (i = 0; i < s_ccN; i++) {
        CelCache *c = &s_cc[(s_ccHint + i) % s_ccN];
        if (c->src == ci->rle && c->view == view && c->loop == loop && c->cel == cel) {
            s_ccHint = (int)(c - s_cc);
            return c->pix;
        }
    }
    if (need > CC_ARENA / 4) {
        unpack_rle(ci->rle, (u32)(r->data + r->size - ci->rle), s_celBuf, sz, ci->clearKey);
        return s_celBuf;
    }
    if (s_ccN >= CC_SLOTS || s_ccUsed + need > CC_ARENA) cel_cache_flush();
    {
        CelCache *c = &s_cc[s_ccN];
        c->view = view; c->loop = loop; c->cel = cel; c->src = ci->rle;
        c->pix = s_ccArena + s_ccUsed;
        s_ccUsed += need;
        unpack_rle(ci->rle, (u32)(r->data + r->size - ci->rle), c->pix, sz, ci->clearKey);
        s_ccHint = s_ccN++;
        return c->pix;
    }
}

/* draw cel with upper-left at global (x,y) into dst (index = (gy-oy)*pitch + gx-ox).
   dpri (if non-NULL) is a full-screen priority plane indexed globally. */
void view_draw_cel_t(int view, int loop, int cel, int x, int y, int pri,
                     u8 *dst, int pitch, int ox, int oy, u8 *dpri, const Rect *clip, u8 *mask)
{
    CelInfo ci;
    Res *r;
    int yy, w, h;
    const u8 *pix;
    const u8 *map = view_map(view);
    static u8 s_ident[256];
    static int s_identInit;
    if (!view_get_cel(view, loop, cel, &ci)) return;
    w = ci.width; h = ci.height;
    if (w <= 0 || h <= 0 || (u32)w * h > sizeof(s_celBuf)) return;
    r = res_get(RES_VIEW, view);
    {
        int xs = x < clip->left ? clip->left : x;
        int xe = x + w > clip->right ? clip->right : x + w;
        int ys = y < clip->top ? clip->top : y;
        int ye = y + h > clip->bottom ? clip->bottom : y + h;
        u8 key = ci.clearKey;
        int usePri = dpri && pri != 255;
        int n = xe - xs, step = ci.mirror ? -1 : 1;
        u8 p8 = (u8)pri;
        if (xs >= xe || ys >= ye) return;
        pix = cel_pixels(view, loop, cel, &ci, r);
        if (!map) {
            if (!s_identInit) { int k; for (k = 0; k < 256; k++) s_ident[k] = (u8)k; s_identInit = 1; }
            map = s_ident;
        }
        for (yy = ys; yy < ye; yy++) {
            const u8 *src = pix + (yy - y) * w + (ci.mirror ? (w - 1 - (xs - x)) : (xs - x));
            u8 *drow = dst + (yy - oy) * pitch - ox + xs;
            int k;
            if (mask) {                 /* window mask: 1 bit per pixel */
                long mo = (long)(yy - oy) * pitch - ox + xs;
                u8 *prow = usePri ? dpri + yy * SCREEN_W + xs : NULL;
                for (k = 0; k < n; k++, src += step) {
                    u8 c = *src;
                    if (c == key) continue;
                    if (prow) { if (p8 < prow[k]) continue; prow[k] = p8; }
                    drow[k] = map[c]; WM_SET(mask, mo + k);
                }
            } else if (usePri) {
                u8 *prow = dpri + yy * SCREEN_W + xs;
                for (k = 0; k < n; k++, src += step) {
                    u8 c = *src;
                    if (c != key && p8 >= prow[k]) { prow[k] = p8; drow[k] = map[c]; }
                }
            } else {
                for (k = 0; k < n; k++, src += step) {
                    u8 c = *src;
                    if (c != key) drow[k] = map[c];
                }
            }
        }
    }
}

/* menu / window-manager port DrawCel (icon bar icons, inventory items):
   these sit above the cast, so they also go to the overlay layer */
static void ov_draw_cel(int view, int loop, int cel, int x, int y, const Rect *clip)
{
    CelInfo ci;
    Res *r;
    const u8 *pix, *map = view_map(view);
    int xs, xe, ys, ye, yy, gx;
    if (!view_get_cel(view, loop, cel, &ci)) return;
    if (ci.width <= 0 || ci.height <= 0 || (u32)ci.width * ci.height > sizeof(s_celBuf)) return;
    r = res_get(RES_VIEW, view);
    xs = x < clip->left ? clip->left : x;
    xe = x + ci.width > clip->right ? clip->right : x + ci.width;
    ys = y < clip->top ? clip->top : y;
    ye = y + ci.height > clip->bottom ? clip->bottom : y + ci.height;
    if (xs >= xe || ys >= ye) return;
    pix = cel_pixels(view, loop, cel, &ci, r);
    {
        int step = ci.mirror ? -1 : 1, n = xe - xs;
        u8 key = ci.clearKey;
        for (yy = ys; yy < ye; yy++) {
            const u8 *src = pix + (yy - y) * ci.width + (ci.mirror ? ci.width - 1 - (xs - x) : xs - x);
            long o = (long)yy * SCREEN_W + xs;
            u8 *vis = g_visual + o, *ovp = s_ov + o;
            for (gx = 0; gx < n; gx++, src += step) {
                u8 c = *src;
                if (c == key) continue;
                if (map) c = map[c];
                vis[gx] = c; ovp[gx] = c; OV_SET(o + gx);
            }
        }
    }
    s_ovAny = 1;
}

void view_draw_cel(int view, int loop, int cel, int x, int y, int pri,
                   u8 *dst, u8 *dpri, const Rect *clip, u8 *mask)
{
    view_draw_cel_t(view, loop, cel, x, y, pri, dst, SCREEN_W, 0, 0, dpri, clip, mask);
}

/* ======================= fonts ======================= */

int font_height(int font)
{
    Res *r = res_get(RES_FONT, font);
    if (!r) r = res_get(RES_FONT, 0);
    if (!r) return 8;
    return LE16(r->data + 4);
}

static const u8 *font_char(int font, int ch, int *w, int *h)
{
    Res *r = res_get(RES_FONT, font);
    int nc;
    const u8 *c;
    if (!r) r = res_get(RES_FONT, 0);
    if (!r) { *w = 0; *h = 0; return NULL; }
    nc = LE16(r->data + 2);
    if (ch < 0 || ch >= nc) { *w = 0; *h = 0; return NULL; }
    c = r->data + LE16(r->data + 6 + ch * 2);
    *w = c[0]; *h = c[1];
    return c + 2;
}

int font_char_width(int font, int ch)
{
    int w, h;
    ch &= 0xFF;
    if (ch == 10 || ch == 13) return 0;
    font_char(font, ch, &w, &h);
    return w;
}

int text_width(int font, const char *s, int len)
{
    int w = 0, i;
    for (i = 0; i < len && s[i]; i++) w += font_char_width(font, (u8)s[i]);
    return w;
}

/* Sierra GetLongest: returns chars in this line, advances *pp */
static int get_longest(const char **pp, int maxw, int font)
{
    const char *p = *pp, *start = *pp, *lastSpaceP = NULL;
    int lastSpaceCount = 0, count = 0, w = 0;
    int ch = 0;
    for (;;) {
        ch = (u8)*p;
        if (ch == 13) {
            if ((u8)p[1] == 10) { count++; p++; }
            count++; p++;
            *pp = p;
            return count;
        }
        if (ch == 10) { count++; p++; *pp = p; return count; }
        if (ch == 0) { *pp = p; return count; }
        if (ch == ' ') { lastSpaceCount = count; lastSpaceP = p + 1; }
        w += font_char_width(font, ch);
        if (w > maxw) break;
        count++; p++;
    }
    if (lastSpaceCount) {
        p = lastSpaceP;
        while (*p == ' ') p++;
        *pp = p;
        return lastSpaceCount;
    }
    if (count == 0) { count = 1; }
    *pp = start + count;
    return count;
}

int text_size(int font, const char *s, int maxw, int *outw)
{
    int total = 0, maxtw = 0, fh = font_height(font), right;
    const char *p = s, *line = s;
    if (maxw < 0) {
        *outw = text_width(font, s, 32767);
        return fh;
    }
    right = maxw ? maxw : 192;
    while (*p) {
        int n = get_longest(&p, right, font), tw;
        if (n == 0) break;
        tw = text_width(font, line, n);
        if (tw > maxtw) maxtw = tw;
        total += fh;
        line = p;
    }
    *outw = maxw ? maxw : (right < maxtw ? right : maxtw);
    return total;
}

/* ======================= ports ======================= */

u8 *port_target(Port *p, int *pitch, int *ox, int *oy)
{
    if (p->isWindow && p->buf) {
        *pitch = p->frame.right - p->frame.left;
        *ox = p->frame.left; *oy = p->frame.top;
        return p->buf;
    }
    *pitch = SCREEN_W; *ox = 0; *oy = 0;
    return g_visual;
}

static void port_clip_global(Port *p, Rect *c)
{
    c->left = (s16)(p->left + p->rect.left);
    c->top = (s16)(p->top + p->rect.top);
    c->right = (s16)(p->left + p->rect.right);
    c->bottom = (s16)(p->top + p->rect.bottom);
    if (p->isWindow && p->buf) {
        if (c->left < p->frame.left) c->left = p->frame.left;
        if (c->top < p->frame.top) c->top = p->frame.top;
        if (c->right > p->frame.right) c->right = p->frame.right;
        if (c->bottom > p->frame.bottom) c->bottom = p->frame.bottom;
    }
    if (c->left < 0) c->left = 0;
    if (c->top < 0) c->top = 0;
    if (c->right > SCREEN_W) c->right = SCREEN_W;
    if (c->bottom > SCREEN_H) c->bottom = SCREEN_H;
}

/* set n bits from bit o (bit k of byte k>>3 is bit k&7, as WM_SET / OV_SET) */
static void bits_set_range(u8 *m, long o, int n)
{
    while (n > 0 && (o & 7)) { m[o >> 3] |= (u8)(1 << (o & 7)); o++; n--; }
    if (n >= 8) { memset(m + (o >> 3), 0xFF, (size_t)(n >> 3)); o += n & ~7; n &= 7; }
    while (n > 0) { m[o >> 3] |= (u8)(1 << (o & 7)); o++; n--; }
}

static void put_port_pixel(Port *p, int gx, int gy, int maps, int col, int pri, int ctl)
{
    if (p->isWindow && p->buf) {
        int pitch = p->frame.right - p->frame.left;
        int o = (gy - p->frame.top) * pitch + (gx - p->frame.left);
        if (maps & 1) { p->buf[o] = (u8)col; WM_SET(p->mask, o); }
    } else {
        int o = gy * SCREEN_W + gx;
        if (maps & 1) {
            g_visual[o] = (u8)col;
            if ((p == g_wmgrPort || p == g_menuPort)
#ifndef TDO
                && !DBG_ENV("NOOVERLAY")
#endif
               ) { s_ov[o] = (u8)col; OV_SET(o); s_ovAny = 1; }
        }
        if (maps & 2) g_priority[o] = (u8)pri;
        if (maps & 4) g_control[o] = (u8)ctl;
    }
}

void port_fill_rect(Rect r, int maps, int color, int pri, int ctl)
{
    Port *p = g_curPort;
    Rect c;
    int x, y;
#ifndef TDO
    if (DBG_ENV("WINLOG")) fprintf(stderr, "fill port %d win %d %d,%d-%d,%d col %d\n", p->id, p->isWindow, r.left, r.top, r.right, r.bottom, color);
#endif
    port_clip_global(p, &c);
    r.left += p->left; r.right += p->left; r.top += p->top; r.bottom += p->top;
    if (r.left < c.left) r.left = c.left;
    if (r.top < c.top) r.top = c.top;
    if (r.right > c.right) r.right = c.right;
    if (r.bottom > c.bottom) r.bottom = c.bottom;
    if (maps & 1) gfx_mark(r.left, r.top, r.right, r.bottom);
    if (r.right <= r.left) return;
    /* a row at a time: memset the planes, set mask bits as a range */
    {
        int n = r.right - r.left;
        int ov = (p == g_wmgrPort || p == g_menuPort)
#ifndef TDO
                 && !DBG_ENV("NOOVERLAY")
#endif
                 ;
        for (y = r.top; y < r.bottom; y++) {
            if (p->isWindow && p->buf) {
                int pitch = p->frame.right - p->frame.left;
                long o = (long)(y - p->frame.top) * pitch + (r.left - p->frame.left);
                if (maps & 1) { memset(p->buf + o, color, n); bits_set_range(p->mask, o, n); }
            } else {
                long o = (long)y * SCREEN_W + r.left;
                if (maps & 1) {
                    memset(g_visual + o, color, n);
                    if (ov) { memset(s_ov + o, color, n); bits_set_range(s_ovMask, o, n); s_ovAny = 1; }
                }
                if (maps & 2) memset(g_priority + o, pri, n);
                if (maps & 4) memset(g_control + o, ctl, n);
            }
        }
    }
    (void)x;
}

/* SCI invertRect: swap the port's pen and back colors inside r */
void port_invert_rect(Rect r)
{
    Port *p = g_curPort;
    Rect c;
    int x, y, fg = p->fg, bg = p->bg;
    port_clip_global(p, &c);
    r.left += p->left; r.right += p->left; r.top += p->top; r.bottom += p->top;
    if (r.left < c.left) r.left = c.left;
    if (r.top < c.top) r.top = c.top;
    if (r.right > c.right) r.right = c.right;
    if (r.bottom > c.bottom) r.bottom = c.bottom;
    gfx_mark(r.left, r.top, r.right, r.bottom);
    for (y = r.top; y < r.bottom; y++)
        for (x = r.left; x < r.right; x++) {
            u8 *px;
            if (p->isWindow && p->buf) {
                int pitch = p->frame.right - p->frame.left;
                px = &p->buf[(y - p->frame.top) * pitch + (x - p->frame.left)];
            } else px = &g_visual[y * SCREEN_W + x];
            if (*px == fg) *px = (u8)bg;
            else if (*px == bg) *px = (u8)fg;
        }
}

void port_frame_rect(Rect r, int color)
{
    Rect t;
    t = r; t.bottom = t.top + 1; port_fill_rect(t, 1, color, 0, 0);
    t = r; t.top = t.bottom - 1; port_fill_rect(t, 1, color, 0, 0);
    t = r; t.right = t.left + 1; port_fill_rect(t, 1, color, 0, 0);
    t = r; t.left = t.right - 1; port_fill_rect(t, 1, color, 0, 0);
}

void port_draw_line(int x0, int y0, int x1, int y1, int maps, int color, int pri, int ctl)
{
    Port *p = g_curPort;
    Rect c;
    int dx, dy, sx, sy, err, e2;
    port_clip_global(p, &c);
    x0 += p->left; x1 += p->left; y0 += p->top; y1 += p->top;
    if (maps & 1) gfx_mark(x0 < x1 ? x0 : x1, y0 < y1 ? y0 : y1, (x0 > x1 ? x0 : x1) + 1, (y0 > y1 ? y0 : y1) + 1);
    dx = x1 > x0 ? x1 - x0 : x0 - x1;
    dy = y1 > y0 ? y1 - y0 : y0 - y1;
    sx = x0 < x1 ? 1 : -1; sy = y0 < y1 ? 1 : -1;
    err = dx - dy;
    for (;;) {
        if (x0 >= c.left && x0 < c.right && y0 >= c.top && y0 < c.bottom)
            put_port_pixel(p, x0, y0, maps, color, pri, ctl);
        if (x0 == x1 && y0 == y1) break;
        e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx) { err += dx; y0 += sy; }
    }
}

static void draw_char(Port *p, const Rect *c, int font, int ch, int gx, int gy, int fg, int greyed)
{
    int w, h, x, y, bpr;
    const u8 *bits = font_char(font, ch, &w, &h);
    if (!bits) return;
    bpr = (w + 7) >> 3;
    for (y = 0; y < h; y++) {
        int py = gy + y;
        if (py < c->top || py >= c->bottom) continue;
        for (x = 0; x < w; x++) {
            int px = gx + x;
            if (px < c->left || px >= c->right) continue;
            if (bits[y * bpr + (x >> 3)] & (0x80 >> (x & 7))) {
                if (greyed && ((px ^ py) & 1)) continue;
                put_port_pixel(p, px, py, 1, fg, 0, 0);
            }
        }
    }
}

/* draw wrapped text inside port-local rect r */
void port_draw_text(const char *s, Rect r, int align, int font, int fg, int bg, int fillBg)
{
    Port *p = g_curPort;
    Rect c;
    const char *pp = s, *line = s;
    int fh = font_height(font), y = r.top, maxw = r.right - r.left;
    if (fillBg) port_fill_rect(r, 1, bg, 0, 0);
    port_clip_global(p, &c);
    if (maxw <= 0) maxw = 1;
    while (*pp) {
        int n = get_longest(&pp, maxw, font), tw, x, i;
        if (n == 0) break;
        tw = text_width(font, line, n);
        if (align == 1) x = r.left + (maxw - tw) / 2;
        else if (align == -1 || align == 0xFFFF) x = r.left + maxw - tw;
        else x = r.left;
        for (i = 0; i < n; i++) {
            int ch = (u8)line[i];
            if (ch == 10 || ch == 13) continue;
            draw_char(p, &c, font, ch, x + p->left, y + p->top, fg, p->greyed);
            x += font_char_width(font, ch);
        }
        y += fh;
        line = pp;
    }
    gfx_mark(r.left + p->left, r.top + p->top, r.right + p->left, (y > r.bottom ? y : r.bottom) + p->top);
}

/* SCI draws DrawCel straight onto the screen, on top of any open windows,
   and closing a window restores what was under it.  Our windows are layers,
   so pixels that land on an open window go into that window's layer (and
   vanish with it); the rest go to the picture.  Returns 0 if no window
   overlaps (caller draws normally). */
static u8 s_dcBuf[SCREEN_W * SCREEN_H], s_dcMask[SCREEN_W * SCREEN_H / 8];
static int draw_cel_over_windows(int view, int loop, int cel, int gx, int gy, int pri, const Rect *clip)
{
    CelInfo ci;
    Port *wins[MAX_PORTS];
    int n = 0, i, x, y, x0, y0, x1, y1, w;
    if (!view_get_cel(view, loop, cel, &ci)) return 1;
    x0 = gx > clip->left ? gx : clip->left;  x1 = gx + ci.width < clip->right ? gx + ci.width : clip->right;
    y0 = gy > clip->top ? gy : clip->top;    y1 = gy + ci.height < clip->bottom ? gy + ci.height : clip->bottom;
    if (x0 >= x1 || y0 >= y1) return 1;
    for (i = 0; i < MAX_PORTS; i++) {
        Port *q = &g_ports[i];
        if (q->inUse && q->isWindow && q->buf &&
            q->frame.left < x1 && q->frame.right > x0 && q->frame.top < y1 && q->frame.bottom > y0) {
            int j = n++;
            while (j > 0 && wins[j - 1]->z < q->z) { wins[j] = wins[j - 1]; j--; }   /* topmost first */
            wins[j] = q;
        }
    }
    if (!n) return 0;
    w = x1 - x0;
    memset(s_dcMask, 0, ((u32)w * (y1 - y0) + 7) >> 3);
    {
        Rect r;
        r.left = (s16)x0; r.top = (s16)y0; r.right = (s16)x1; r.bottom = (s16)y1;
        view_draw_cel_t(view, loop, cel, gx, gy, 255, s_dcBuf, w, x0, y0, NULL, &r, s_dcMask);
    }
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++) {
            int k = (y - y0) * w + (x - x0), o;
            if (!WM_GET(s_dcMask, k)) continue;
            for (i = 0; i < n; i++) {
                Port *q = wins[i];
                if (x >= q->frame.left && x < q->frame.right && y >= q->frame.top && y < q->frame.bottom) {
                    int wo = (y - q->frame.top) * (q->frame.right - q->frame.left) + (x - q->frame.left);
                    if (WM_GET(q->mask, wo)) { q->buf[wo] = s_dcBuf[k]; break; }
                }
            }
            if (i < n) continue;
            o = y * SCREEN_W + x;
            if (pri != 255) {
                if (pri < g_priority[o]) continue;
                g_priority[o] = (u8)pri;
            }
            g_visual[o] = s_dcBuf[k];
        }
    return 1;
}

void port_draw_cel(int view, int loop, int cel, int x, int y, int pri)
{
    Port *p = g_curPort;
    Rect c;
#ifndef TDO
    if (DBG_ENV("WINLOG")) fprintf(stderr, "cel port %d win %d v%d l%d c%d at %d,%d\n", g_curPort->id, g_curPort->isWindow, view, loop, cel, x, y);
#endif
    port_clip_global(p, &c);
    view_apply_palette(view);
    {
        CelInfo mi;
        if (view_get_cel(view, loop, cel, &mi))
            gfx_mark(x + p->left, y + p->top, x + p->left + mi.width, y + p->top + mi.height);
    }
    if (p->isWindow && p->buf) {
        view_draw_cel_t(view, loop, cel, x + p->left, y + p->top, 255,
                        p->buf, p->frame.right - p->frame.left, p->frame.left, p->frame.top, NULL, &c, p->mask);
    } else if ((p == g_wmgrPort || p == g_menuPort)
#ifndef TDO
               && !DBG_ENV("NOOVERLAY")
#endif
              ) {
        ov_draw_cel(view, loop, cel, x + p->left, y + p->top, &c);
    } else if (!draw_cel_over_windows(view, loop, cel, x + p->left, y + p->top, pri & 0xFF, &c)) {
        view_draw_cel(view, loop, cel, x + p->left, y + p->top, pri & 0xFF,
                      g_visual, (pri & 0xFF) == 255 ? NULL : g_priority, &c, NULL);
    }
}

/* ---- saved bits ---- */
#define MAX_BITS 32
typedef struct { int used; Rect r; int maps; int port; u8 *data; } Bits;
static Bits s_bits[MAX_BITS];

int port_save_bits(Rect r, int maps)
{
    int i, w, h, x, y, k = 0;
    Port *p = g_curPort;
    Bits *b = NULL;
    r.left += p->left; r.right += p->left; r.top += p->top; r.bottom += p->top;
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > SCREEN_W) r.right = SCREEN_W;
    if (r.bottom > SCREEN_H) r.bottom = SCREEN_H;
    w = r.right - r.left; h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return 0;
    for (i = 1; i < MAX_BITS; i++) if (!s_bits[i].used) { b = &s_bits[i]; break; }
    if (!b) { i = 1; b = &s_bits[1]; plat_free(b->data); }
    b->used = 1; b->r = r; b->maps = maps; b->port = p->id;
    b->data = (u8 *)plat_alloc((u32)w * h * 3);
    for (y = r.top; y < r.bottom; y++)
        for (x = r.left; x < r.right; x++) {
            int o = y * SCREEN_W + x;
            b->data[k++] = g_visual[o];
            b->data[k++] = g_priority[o];
            b->data[k++] = g_control[o];
        }
    return i;
}

void port_restore_bits(int h)
{
    Bits *b;
    int x, y, k = 0;
    if (h <= 0 || h >= MAX_BITS || !s_bits[h].used) return;
    b = &s_bits[h];
    gfx_mark(b->r.left, b->r.top, b->r.right, b->r.bottom);
    for (y = b->r.top; y < b->r.bottom; y++)
        for (x = b->r.left; x < b->r.right; x++) {
            int o = y * SCREEN_W + x;
            if (b->maps & 1) { g_visual[o] = b->data[k]; if (s_ovAny) OV_CLR(o); }
            if (b->maps & 2) g_priority[o] = b->data[k + 1];
            if (b->maps & 4) g_control[o] = b->data[k + 2];
            k += 3;
        }
    port_free_bits(h);
}

void port_free_bits(int h)
{
    if (h <= 0 || h >= MAX_BITS || !s_bits[h].used) return;
    plat_free(s_bits[h].data);
    s_bits[h].data = NULL;
    s_bits[h].used = 0;
}

/* ---- windows ---- */
Port *port_get(int id)
{
    int i;
    for (i = 0; i < MAX_PORTS; i++)
        if (g_ports[i].inUse && g_ports[i].id == id) return &g_ports[i];
    if (id == 0xFFFF) return g_menuPort;
    return NULL;
}

int port_new_window(Rect r, const char *title, int style, int pri, int fg, int bg)
{
    int i, w, h, id;
    Port *p = NULL;
    Rect f;
    for (i = 2; i < MAX_PORTS; i++) if (!g_ports[i].inUse) { p = &g_ports[i]; id = i; break; }
    if (!p) { plat_log("out of ports\n"); return 0; }
    memset(p, 0, sizeof(*p));
    p->inUse = 1; p->id = id; p->isWindow = 1;
    p->style = style; p->priority = pri;
    /* SCI: window rects are in window-manager coordinates, whose origin sits
       below the 10-line menu bar; the left edge is forced even */
    r.left &= ~1;
    r.top += g_wmgrPort->top; r.bottom += g_wmgrPort->top;
    r.left += g_wmgrPort->left; r.right += g_wmgrPort->left;
    p->top = r.top; p->left = r.left;
    p->rect.top = 0; p->rect.left = 0;
    p->rect.bottom = (s16)(r.bottom - r.top); p->rect.right = (s16)(r.right - r.left);
    p->font = g_wmgrPort->font;
    p->fg = fg; p->bg = bg;
    /* frame geometry exactly as SCI's window manager: dims = rect grown by 1,
       plus 10 lines on top and 1 at the bottom for a title bar */
    f = r;
    if (!(style & 2) && !(style & 0x80)) {
        f.top -= 1; f.left -= 1; f.bottom += 1; f.right += 1;
        if (style & 4) { f.top -= 10; f.bottom += 1; }
    }
    {   /* window manager: keep the window on screen */
        int dx = 0, dy = 0;
        if (f.bottom > SCREEN_H) dy = SCREEN_H - f.bottom;
        if (f.top + dy < g_wmgrPort->top) dy = g_wmgrPort->top - f.top;
        if (f.right > SCREEN_W) dx = SCREEN_W - f.right;
        if (f.left + dx < 0) dx = -f.left;
        f.left += dx; f.right += dx; f.top += dy; f.bottom += dy;
        p->left += dx; p->top += dy;
    }
    if (f.left < 0) f.left = 0;
    if (f.top < 0) f.top = 0;
    if (f.right > SCREEN_W) f.right = SCREEN_W;
    if (f.bottom > SCREEN_H) f.bottom = SCREEN_H;
    if (f.right <= f.left) f.right = f.left + 1;
    if (f.bottom <= f.top) f.bottom = f.top + 1;
    p->frame = f;
    gfx_mark(f.left, f.top, f.right, f.bottom);
    w = f.right - f.left; h = f.bottom - f.top;
    p->buf = (u8 *)plat_alloc((u32)w * h);
    p->mask = (u8 *)plat_alloc(((u32)w * h + 7) >> 3);   /* 1 bit per pixel */
    memset(p->buf, 0, (u32)w * h);
    memset(p->mask, 0, ((u32)w * h + 7) >> 3);
    p->z = ++s_zCounter;
    if (title) {
        int l = strlen(title);
        p->title = (char *)plat_alloc(l + 1);
        memcpy(p->title, title, l + 1);
    }
    {
        /* draw in frame-local coordinates (SCI drawWindow order: shadow,
           frame, title bar, then the body over the rest) */
        Port *save = g_curPort;
        Port tmp = *p;
        Rect body;
        tmp.top = f.top; tmp.left = f.left;
        tmp.rect.top = 0; tmp.rect.left = 0;
        tmp.rect.bottom = (s16)h; tmp.rect.right = (s16)w;
        g_curPort = &tmp;
        body.top = 0; body.left = 0; body.bottom = (s16)h; body.right = (s16)w;
        if (!(style & 2) && !(style & 0x80)) {
            Rect fr;
            fr.top = 1; fr.left = 1; fr.bottom = (s16)h; fr.right = (s16)w;
            port_frame_rect(fr, 0);                         /* shadow */
            fr.top = 0; fr.left = 0; fr.bottom = (s16)(h - 1); fr.right = (s16)(w - 1);
            port_frame_rect(fr, 0);                         /* frame */
            body.top = 1; body.left = 1; body.bottom = (s16)(h - 2); body.right = (s16)(w - 2);
            if (style & 4) {
                port_fill_rect(body, 1, 0, 0, 0);           /* black title bar */
                if (title) port_draw_text(title, body, 1, 0, 255, 0, 0);
                body.top = 10;
            }
        }
        if (!(style & 1)) port_fill_rect(body, 1, bg, 0, 0);
        g_curPort = save;
    }
    return id;
}

void port_dispose_window(int id)
{
    Port *p = port_get(id);
    if (!p || !p->isWindow) return;
    gfx_mark(p->frame.left, p->frame.top, p->frame.right, p->frame.bottom);
    plat_free(p->buf); plat_free(p->mask);
    if (p->title) plat_free(p->title);
    memset(p, 0, sizeof(*p));
    /* like SCI's RemoveWindow: the topmost remaining window becomes active,
       falling back to the picture window */
    if (g_curPort == p || !g_curPort->inUse) {
        int i, bz = -1;
        g_curPort = g_picPort;
        for (i = 2; i < MAX_PORTS; i++)
            if (g_ports[i].inUse && g_ports[i].isWindow && g_ports[i].z > bz) { bz = g_ports[i].z; g_curPort = &g_ports[i]; }
    }
}

/* ======================= init / compose ======================= */

void gfx_init(void)
{
    int i;
    memset(g_ports, 0, sizeof(g_ports));
    memset(g_palette, 0, sizeof(g_palette));
    for (i = 0; i < 256; i++) g_palIntensity[i] = 100;
    g_palette[255 * 3] = g_palette[255 * 3 + 1] = g_palette[255 * 3 + 2] = 255;
    gfx_load_palette(999);

    g_wmgrPort = &g_ports[0];
    g_wmgrPort->inUse = 1; g_wmgrPort->id = 0;
    g_wmgrPort->top = 10; g_wmgrPort->left = 0;
    g_wmgrPort->rect.top = 0; g_wmgrPort->rect.left = 0;
    g_wmgrPort->rect.bottom = SCREEN_H - 10; g_wmgrPort->rect.right = SCREEN_W;

    /* menu-bar port (id -1): the only one with its origin at the very top */
    memset(g_menuPort, 0, sizeof(*g_menuPort));
    g_menuPort->inUse = 1; g_menuPort->id = 0xFFFF;
    g_menuPort->rect.bottom = SCREEN_H; g_menuPort->rect.right = SCREEN_W;
    g_menuPort->fg = 0; g_menuPort->bg = 255;
    g_wmgrPort->font = 0; g_wmgrPort->fg = 0; g_wmgrPort->bg = 255;

    g_picPort = &g_ports[1];
    g_picPort->inUse = 1; g_picPort->id = 1;
    g_picPort->top = 10; g_picPort->left = 0;
    g_picPort->rect.top = 0; g_picPort->rect.left = 0;
    g_picPort->rect.bottom = SCREEN_H - 10; g_picPort->rect.right = SCREEN_W;
    g_picPort->font = 0; g_picPort->fg = 0; g_picPort->bg = 255;

    g_curPort = g_picPort;
    gfx_set_bands(14, 42, 200);
    memset(g_visual, 0, sizeof(g_visual));
    memset(g_priority, 0, sizeof(g_priority));
    memset(g_control, 0, sizeof(g_control));
}

static int cmp_z(const void *a, const void *b)
{
    return (*(Port * const *)a)->z - (*(Port * const *)b)->z;
}

#ifdef TDO
extern u32 g_prof[4];
u32 plat_ms(void);
#endif
static void rect_union(Rect *a, const Rect *b)
{
    if (b->left < a->left) a->left = b->left;
    if (b->top < a->top) a->top = b->top;
    if (b->right > a->right) a->right = b->right;
    if (b->bottom > a->bottom) a->bottom = b->bottom;
}

#define MAX_DIRTY 24
Rect g_dirty[MAX_DIRTY];
int g_nDirty;
static CastDraw s_prevDrawn[128];
static Rect s_prevRect[128];
static int s_prevN = -1;

static void add_dirty(Rect r)
{
    int i;
    r.left &= ~7; r.right = (s16)((r.right + 7) & ~7);
    if (r.top & 1) r.top--;
    if (r.bottom & 1) r.bottom++;
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > SCREEN_W) r.right = SCREEN_W;
    if (r.bottom > SCREEN_H) r.bottom = SCREEN_H;
    if (r.right <= r.left || r.bottom <= r.top) return;
    /* merge with an overlapping rect */
    for (i = 0; i < g_nDirty; i++) {
        Rect *d = &g_dirty[i];
        if (r.left <= d->right && r.right >= d->left && r.top <= d->bottom && r.bottom >= d->top) {
            rect_union(d, &r);
            return;
        }
    }
    if (g_nDirty < MAX_DIRTY) g_dirty[g_nDirty++] = r;
    else rect_union(&g_dirty[MAX_DIRTY - 1], &r);
}

static void compose_rect(const Rect *dr, Port **wins, int n)
{
    Rect clip;
    int i, y;
    if (dr->left == 0 && dr->right == SCREEN_W) {
        copy32(g_frame + dr->top * SCREEN_W, g_visual + dr->top * SCREEN_W, (u32)(dr->bottom - dr->top) * SCREEN_W);
        copy32(s_tmpPri + dr->top * SCREEN_W, g_priority + dr->top * SCREEN_W, (u32)(dr->bottom - dr->top) * SCREEN_W);
    } else {
        for (y = dr->top; y < dr->bottom; y++) {
            memcpy(g_frame + y * SCREEN_W + dr->left, g_visual + y * SCREEN_W + dr->left, dr->right - dr->left);
            memcpy(s_tmpPri + y * SCREEN_W + dr->left, g_priority + y * SCREEN_W + dr->left, dr->right - dr->left);
        }
    }
    port_clip_global(g_picPort, &clip);
    if (clip.left < dr->left) clip.left = dr->left;
    if (clip.top < dr->top) clip.top = dr->top;
    if (clip.right > dr->right) clip.right = dr->right;
    if (clip.bottom > dr->bottom) clip.bottom = dr->bottom;
    if (clip.right > clip.left && clip.bottom > clip.top)
        for (i = 0; i < g_castCount; i++) {
            CastDraw *c = &g_cast[i];
            Rect *cr = &s_prevRect[i];
            if (cr->right <= clip.left || cr->left >= clip.right || cr->bottom <= clip.top || cr->top >= clip.bottom) continue;
            view_draw_cel(c->view, c->loop, c->cel, c->x, c->y, c->pri, g_frame, s_tmpPri, &clip, NULL);
        }
    if (s_ovAny) {
        int x;
        for (y = dr->top; y < dr->bottom; y++) {
            int o = y * SCREEN_W + dr->left;
            for (x = dr->left; x < dr->right; ) {
                if (!(o & 7) && x + 8 <= dr->right) {
                    u8 mb = s_ovMask[o >> 3];
                    if (!mb) { x += 8; o += 8; continue; }
                    if (mb == 0xFF) { memcpy(g_frame + o, s_ov + o, 8); x += 8; o += 8; continue; }
                }
                if (OV_GET(o)) g_frame[o] = s_ov[o];
                x++; o++;
            }
        }
    }
    for (i = 0; i < n; i++) {
        Port *p = wins[i];
        int pitch = p->frame.right - p->frame.left, x, y0, y1, x0, x1;
        y0 = p->frame.top > dr->top ? p->frame.top : dr->top;
        y1 = p->frame.bottom < dr->bottom ? p->frame.bottom : dr->bottom;
        x0 = p->frame.left > dr->left ? p->frame.left : dr->left;
        x1 = p->frame.right < dr->right ? p->frame.right : dr->right;
        for (y = y0; y < y1; y++) {
            const u8 *src = p->buf + (y - p->frame.top) * pitch - p->frame.left;
            long mb = (long)(y - p->frame.top) * pitch - p->frame.left;
            u8 *dst = g_frame + y * SCREEN_W;
            for (x = x0; x < x1; ) {
                long o = mb + x;
                u8 mbyte = p->mask[o >> 3];
                if (!(o & 7) && x + 8 <= x1) {         /* whole mask byte */
                    if (mbyte == 0xFF) { memcpy(dst + x, src + x, 8); x += 8; continue; }
                    if (!mbyte) { x += 8; continue; }
                }
                if (mbyte & (1 << (o & 7))) dst[x] = src[x];
                x++;
            }
        }
    }
}

void gfx_compose(void)
{
    int i, n = 0;
    Port *wins[MAX_PORTS];
    Rect cur[128];
#ifdef TDO
    u32 t0 = plat_ms();
#endif
#ifndef TDO
    if (DBG_ENV("CASTLOG")) {
        static int cnt; int k; long area = 0;
        if (++cnt % 50 == 0) {
            for (k = 0; k < g_castCount; k++) { CelInfo ci; if (view_get_cel(g_cast[k].view, g_cast[k].loop, g_cast[k].cel, &ci)) { fprintf(stderr, " v%d l%d c%d %dx%d @%d,%d p%d;", g_cast[k].view, g_cast[k].loop, g_cast[k].cel, ci.width, ci.height, g_cast[k].x, g_cast[k].y, g_cast[k].pri); area += ci.width * ci.height; } }
            fprintf(stderr, "\nCAST n=%d area=%ld dirty=%d\n", g_castCount, area, g_nDirty);
        }
    }
#endif
    for (i = 0; i < g_castCount; i++) {
        CelInfo ci;
        Rect *r = &cur[i];
        r->left = g_cast[i].x; r->top = g_cast[i].y;
        if (view_get_cel(g_cast[i].view, g_cast[i].loop, g_cast[i].cel, &ci)) {
            r->right = (s16)(r->left + ci.width); r->bottom = (s16)(r->top + ci.height);
        } else { r->right = r->left; r->bottom = r->top; }
    }
    g_nDirty = 0;
#ifdef FORCE_FULL
    g_fullDirty = 1;
#endif
    if (g_fullDirty || s_prevN < 0) {
        Rect f;
        f.left = 0; f.top = 0; f.right = SCREEN_W; f.bottom = SCREEN_H;
        g_dirty[0] = f; g_nDirty = 1;
    } else {
        int m = g_castCount > s_prevN ? g_castCount : s_prevN;
        for (i = 0; i < m; i++) {
            int same = i < g_castCount && i < s_prevN &&
                       !memcmp(&g_cast[i], &s_prevDrawn[i], sizeof(CastDraw));
            if (same) continue;
            if (i < s_prevN) add_dirty(s_prevRect[i]);
            if (i < g_castCount) add_dirty(cur[i]);
        }
        for (i = 0; i < s_npend; i++) add_dirty(s_pend[i]);
    }
    s_npend = 0;
    memcpy(s_prevDrawn, g_cast, sizeof(CastDraw) * g_castCount);
    memcpy(s_prevRect, cur, sizeof(Rect) * g_castCount);
    s_prevN = g_castCount;
    g_fullDirty = 0;
    for (i = 0; i < MAX_PORTS; i++)
        if (g_ports[i].inUse && g_ports[i].isWindow && g_ports[i].buf) wins[n++] = &g_ports[i];
    for (i = 1; i < n; i++) {
        Port *t = wins[i];
        int j = i - 1;
        while (j >= 0 && cmp_z(&wins[j], &t) > 0) { wins[j + 1] = wins[j]; j--; }
        wins[j + 1] = t;
    }
    g_dirtyTop = SCREEN_H; g_dirtyBottom = 0;
    for (i = 0; i < g_nDirty; i++) {
        compose_rect(&g_dirty[i], wins, n);
        if (g_dirty[i].top < g_dirtyTop) g_dirtyTop = g_dirty[i].top;
        if (g_dirty[i].bottom > g_dirtyBottom) g_dirtyBottom = g_dirty[i].bottom;
    }
#ifdef TDO
    g_prof[1] = plat_ms() - t0;
#endif
#ifndef TDO
    if (DBG_ENV("CASTLOG")) {
        static int cnt; long a = 0; int k;
        for (k = 0; k < g_nDirty; k++) a += (long)(g_dirty[k].right - g_dirty[k].left) * (g_dirty[k].bottom - g_dirty[k].top);
        if (++cnt % 25 == 0) { fprintf(stderr, "DIRTY n=%d area=%ld full=%d:", g_nDirty, a, g_fullDirty); for (k = 0; k < g_nDirty && k < 6; k++) fprintf(stderr, " %d,%d-%d,%d", g_dirty[k].left, g_dirty[k].top, g_dirty[k].right, g_dirty[k].bottom); fprintf(stderr, "\n"); }
    }
#endif
}

/* the palette as presented (intensity applied) */
static const u8 *present_pal(void)
{
    static u32 palW[192];
    u8 *pal = (u8 *)palW;
    int i;
    for (i = 0; i < 256; i++) {
        int k = g_palIntensity[i];
        if (k >= 100) {
            pal[i * 3] = g_palette[i * 3]; pal[i * 3 + 1] = g_palette[i * 3 + 1]; pal[i * 3 + 2] = g_palette[i * 3 + 2];
        } else {
            pal[i * 3] = (u8)(g_palette[i * 3] * k / 100);
            pal[i * 3 + 1] = (u8)(g_palette[i * 3 + 1] * k / 100);
            pal[i * 3 + 2] = (u8)(g_palette[i * 3 + 2] * k / 100);
        }
    }
    return pal;
}

void gfx_present(void)
{
    const u8 *pal;
    gfx_compose();
    pal = present_pal();
    if (g_picStyle >= 11 && g_picStyle <= 14) plat_transition(g_picStyle, g_frame, pal);
    g_picStyle = -1;
    plat_present(g_frame, pal);
}

/* ---- drawing straight onto the presented frame (full-screen platform UI
   such as the save-memory manager); gfx_redraw_all() puts the game back ---- */
int gfx_nearest(int r, int g, int b)
{
    int k, best = 0, bd = 1 << 30;
    for (k = 0; k < 256; k++) {
        int dr = g_palette[k * 3] - r, dg = g_palette[k * 3 + 1] - g, db = g_palette[k * 3 + 2] - b;
        int d = dr * dr + dg * dg + db * db;
        if (d < bd) { bd = d; best = k; }
    }
    return best;
}

void gfx_frame_fill(int l, int t, int r, int b, int col)
{
    int y;
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > SCREEN_W) r = SCREEN_W;
    if (b > SCREEN_H) b = SCREEN_H;
    for (y = t; y < b; y++) if (r > l) memset(g_frame + y * SCREEN_W + l, col, (u32)(r - l));
}

int gfx_frame_text(int x, int y, const char *s, int font, int col)
{
    for (; *s; s++) {
        int w, h, cx, cy, bpr;
        const u8 *bits = font_char(font, (u8)*s, &w, &h);
        if (!bits) continue;
        bpr = (w + 7) >> 3;
        for (cy = 0; cy < h; cy++) {
            int py = y + cy;
            if (py < 0 || py >= SCREEN_H) continue;
            for (cx = 0; cx < w; cx++) {
                int px = x + cx;
                if (px < 0 || px >= SCREEN_W) continue;
                if (bits[cy * bpr + (cx >> 3)] & (0x80 >> (cx & 7))) g_frame[py * SCREEN_W + px] = (u8)col;
            }
        }
        x += w;
    }
    return x;
}

void gfx_frame_show(void)
{
    /* the whole frame changed: the platform converts the dirty list */
    g_dirty[0].left = 0; g_dirty[0].top = 0; g_dirty[0].right = SCREEN_W; g_dirty[0].bottom = SCREEN_H;
    g_nDirty = 1;
    plat_present(g_frame, present_pal());
}

void gfx_redraw_all(void)
{
    g_fullDirty = 1;
    gfx_present();
}

/* ======================= cursor ======================= */

static void cursor_push(void)
{
    plat_set_cursor(s_cursorBits, s_cursorW, s_cursorH, s_cursorHX, s_cursorHY, s_cursorKey, s_cursorVisible);
}

void cursor_show(int on) { s_cursorVisible = on; cursor_push(); }

void cursor_set(int num, int visible)
{
    Res *r;
    int x, y;
    s_cursorVisible = visible;
    r = res_get(RES_CURSOR, num);
    if (!r || r->size < 68) { cursor_push(); return; }
    s_cursorW = 16; s_cursorH = 16;
    s_cursorHX = LES16(r->data); s_cursorHY = LES16(r->data + 2);
    s_cursorKey = 254;
    {
        /* SCI0/1 cursor: mask A set = transparent (or gray when B also set),
           otherwise B selects white/black */
        int gray = 7, k, bd = 1 << 30;
        for (k = 0; k < 254; k++) {
            int dr = g_palette[k * 3] - 160, dg = g_palette[k * 3 + 1] - 160, db = g_palette[k * 3 + 2] - 160;
            int d = dr * dr + dg * dg + db * db;
            if (d < bd) { bd = d; gray = k; }
        }
        for (y = 0; y < 16; y++) {
            u16 a = LE16(r->data + 4 + y * 2), b = LE16(r->data + 36 + y * 2);
            for (x = 0; x < 16; x++) {
                int bit = 0x8000 >> x;
                u8 col;
                if (a & bit) col = (u8)((b & bit) ? gray : 254);
                else col = (u8)((b & bit) ? 255 : 0);
                s_cursorBits[y * 16 + x] = col;
            }
        }
    }
    cursor_push();
}

void cursor_set_view(int view, int loop, int cel)
{
    CelInfo ci;
    Rect c;
    int w, h;
    if (!view_get_cel(view, loop, cel, &ci)) return;
    w = ci.width; h = ci.height;
    if (w > 32) w = 32;
    if (h > 32) h = 32;
    c.top = 0; c.left = 0; c.bottom = (s16)h; c.right = (s16)w;
    memset(s_cursorBits, ci.clearKey, sizeof(s_cursorBits));
    view_draw_cel_t(view, loop, cel, 0, 0, 255, s_cursorBits, w, 0, 0, NULL, &c, NULL);
    s_cursorW = w; s_cursorH = h; s_cursorKey = ci.clearKey;
    s_cursorHX = w / 2 - ci.dx; s_cursorHY = h - 1 - ci.dy;
    if (s_cursorHX < 0) s_cursorHX = 0;
    if (s_cursorHY < 0) s_cursorHY = 0;
    s_cursorVisible = 1;
    cursor_push();
}

/* after RestoreGame: windows, saved bits and draw caches belong to the old
   game state */
void gfx_restore_reset(void)
{
    int i;
    for (i = 2; i < MAX_PORTS; i++)
        if (g_ports[i].inUse && g_ports[i].isWindow) port_dispose_window(g_ports[i].id);
    for (i = 0; i < MAX_BITS; i++)
        if (s_bits[i].used) { if (s_bits[i].data) plat_free(s_bits[i].data); s_bits[i].used = 0; s_bits[i].data = NULL; }
    s_prevN = -1;
    s_havePrevCast = 0;
    ov_clear_all();
    g_curPort = g_picPort;
    gfx_mark(0, 0, SCREEN_W, SCREEN_H);
}
