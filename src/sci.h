/* LSL5 port - SCI1 VGA engine core.  Portable C89 (Norcroft ARM C / gcc). */
#ifndef SCI_H
#define SCI_H
/* diagnostics switched on by environment variables: PC test build only */
#ifdef TDO
#define DBG_ENV(name) 0
#else
#include <stdlib.h>
#define DBG_ENV(name) (getenv(name) != NULL)
#endif

#define Rect SciRect

/* own string/memory routines on 3DO (libc ones are slow / misalignment-unsafe) */
#ifdef TDO
#include "string.h"
#define memcpy  sci_memcpy
#define memmove sci_memmove
#define memset  sci_memset
#define strlen  sci_strlen
#define strcpy  sci_strcpy
#define strncpy sci_strncpy
#define strcat  sci_strcat
#define strcmp  sci_strcmp
#define strncmp sci_strncmp
#endif

#ifdef TDO
#include "types.h"
#else
typedef unsigned char  u8;
typedef signed char    s8;
typedef unsigned short u16;
typedef short          s16;
typedef unsigned int   u32;
typedef int            s32;
#endif

void *sci_memmove(void *d, const void *s, u32 n);
#ifdef TDO
void *sci_memcpy(void *d, const void *s, u32 n);   /* 3do/mem.s (from the MK3 port) */
#endif
void *sci_memset(void *d, int c, u32 n);
u32   sci_strlen(const char *s);
char *sci_strcpy(char *d, const char *s);
char *sci_strncpy(char *d, const char *s, u32 n);
char *sci_strcat(char *d, const char *s);
int   sci_strcmp(const char *a, const char *b);
int   sci_strncmp(const char *a, const char *b, u32 n);

#define SCREEN_W 320
#define SCREEN_H 200

/* ---------------- platform interface (plat_*.c) ---------------- */
typedef struct {
    int type;       /* SCI event type bits (1 mouseDown,2 mouseUp,4 keyDown) */
    int message;    /* key code */
    int modifiers;
    int x, y;       /* global screen coords */
} PlatEvent;

void  plat_init(void);
void  plat_shutdown(void);
/* present a 320x200 8bpp frame with a 256-entry RGB palette (r,g,b bytes) */
void  plat_present(const u8 *frame, const u8 *pal);
void  plat_shake(int dx, int dy);   /* offset the displayed picture (0,0 = normal) */
int   plat_get_pointer_speed(void);   /* 0..6, 3 = default */
void  plat_set_pointer_speed(int v);
void  plat_lock_pointer(int x, int y0, int y1);   /* x < 0 releases */
void  plat_audio_poll(void);       /* cheap: refills music if 4+ vblanks passed */
void  plat_transition(int style, const u8 *frame, const u8 *pal);  /* SCROLLxxx pic styles */
extern int g_picStyle;
int   plat_poll(PlatEvent *ev);        /* returns 1 if an event was produced */
void  plat_mouse(int *x, int *y);      /* current pointer position */
void  plat_warp_mouse(int x, int y);
/* cursor overlay drawn by the platform on top of presented frames */
void  plat_set_cursor(const u8 *bits, int w, int h, int hx, int hy, int key, int visible);
u32   plat_ticks(void);                /* 60Hz tick counter */
void  plat_sleep_ticks(int n);
void *plat_alloc(u32 size);
void  plat_free(void *p);
/* whole-file loader: returns malloc'd buffer, size in *len, or NULL */
u8   *plat_load_file(const char *name, u32 *len);
int   plat_save_file(const char *name, const u8 *data, u32 len);
void  plat_delete_file(const char *name);
void  plat_log(const char *fmt, ...);
void  plat_fatal(const char *fmt, ...);

/* audio (plat_*.c). Volumes are 0..127 already combined with master volume. */
void  plat_audio_init(void);
void  plat_audio_service(void);                 /* call often: refills music stream */
int   plat_sfx_play(int voice, const u8 *pcm, u32 len, int rate, int vol, int loop); /* unsigned 8-bit mono; 0 on failure */
void  plat_sfx_stop(int voice);
void  plat_sfx_volume(int voice, int vol);
#define MUSIC_STREAMS 3
int   plat_music_play(int st, int num, u32 startTick, int vol, int loop);  /* 1 if the song file exists */
void  plat_music_stop(int st);
void  plat_music_volume(int st, int vol);
void  plat_music_pause(int st, int paused);
int   plat_music_playing(int st);

/* ---------------- resources (res.c) ---------------- */
enum {
    RES_VIEW = 0, RES_PIC, RES_SCRIPT, RES_TEXT, RES_SOUND, RES_MEMORY,
    RES_VOCAB, RES_FONT, RES_CURSOR, RES_PATCH, RES_BITMAP, RES_PALETTE,
    RES_NTYPES
};
typedef struct {
    u8  *data;      /* payload (patch header stripped) */
    u32  size;
    u8  *raw;       /* allocation */
} Res;

void res_init(void);
void kernel_before_load(void);        /* show a finished frame before a disc read */
Res *res_get(int type, int num);       /* cached; NULL if missing */
int  res_exists(int type, int num);
void res_unload(int type, int num);
void res_flush(void);

/* little-endian helpers for resource bytes */
#define LE16(p)  ((u16)((p)[0] | ((p)[1] << 8)))
#define LES16(p) ((s16)LE16(p))

/* ---------------- graphics (gfx.c) ---------------- */
typedef struct { s16 top, left, bottom, right; } Rect;

extern u8 g_visual[SCREEN_W * SCREEN_H];   /* background layer (pic + direct draws) */
extern u8 g_priority[SCREEN_W * SCREEN_H];
extern u8 g_control[SCREEN_W * SCREEN_H];
extern u8 g_frame[SCREEN_W * SCREEN_H];    /* composited output */
extern u8 g_palette[256 * 3];              /* current system palette, 8-bit rgb */
extern u8 g_palUsed[256];
extern int g_palIntensity[256];            /* percent */
extern int g_picNotValid;

/* fast word copy/compare (both pointers 4-byte aligned, bytes multiple of 32) */
void copy32(void *d, const void *s, u32 bytes);
int  eq32(const void *a, const void *b, u32 bytes);
void gfx_init(void);
void gfx_draw_pic(int num, int clear, int mirror);
int  gfx_coord_to_pri(int y);
int  gfx_pri_to_coord(int pri);
void gfx_set_bands(int count, int top, int bottom);
void gfx_load_palette(int num);
void gfx_apply_pal_data(const u8 *pal);     /* SCI1 256-map + 4 + 1024 */
void gfx_reset_pal_usage(void);

/* views */
typedef struct {
    s16 width, height;
    s16 dx, dy;
    u8  clearKey;
    int mirror;
    const u8 *rle;          /* cel stream */
} CelInfo;
int  view_num_loops(int view);
int  view_num_cels(int view, int loop);
int  view_get_cel(int view, int loop, int cel, CelInfo *ci);
void view_apply_palette(int view);
/* draw a cel with upper-left at (x,y) in global coords.
   pri: priority to test/write (0..15) or 255 for always/visual only.
   dst/dpri: target buffers (dpri may be NULL). clip: global clip rect */
void view_draw_cel_t(int view, int loop, int cel, int x, int y, int pri,
                     u8 *dst, int pitch, int ox, int oy, u8 *dpri, const Rect *clip, u8 *mask);
void view_draw_cel(int view, int loop, int cel, int x, int y, int pri,
                   u8 *dst, u8 *dpri, const Rect *clip, u8 *mask);

/* fonts / text */
int  font_height(int font);
int  font_char_width(int font, int ch);
int  text_width(int font, const char *s, int len);
/* wraps text to maxw; returns height; writes width to *w */
int  text_size(int font, const char *s, int maxw, int *w);

/* ports / windows */
typedef struct Port {
    int id;
    int inUse;
    Rect rect;          /* local clip rect (port coords) */
    s16 top, left;      /* origin in global screen coords */
    s16 penY, penX;
    int font;
    int fg, bg;
    int greyed;
    /* window data */
    int isWindow;
    int style;
    int priority;
    Rect frame;         /* global rect covered by the window layer */
    u8 *buf;            /* layer pixels (frame size) or NULL => background */
    u8 *mask;           /* coverage mask */
    char *title;
    int z;              /* stacking order */
} Port;

#define MAX_PORTS 24
extern Port g_ports[MAX_PORTS];
extern Port *g_curPort;
extern Port *g_wmgrPort;
extern Port *g_menuPort;
extern Port *g_picPort;

Port *port_get(int id);
int   port_new_window(Rect r, const char *title, int style, int pri, int fg, int bg);
void  port_dispose_window(int id);
/* draw primitives into current port (port-local coords) */
int   res_evict_lru(void);
void  port_fill_rect(Rect r, int maps, int color, int pri, int ctl);
void  port_draw_line(int x0, int y0, int x1, int y1, int maps, int color, int pri, int ctl);
void  port_frame_rect(Rect r, int color);
void  port_invert_rect(Rect r);
void  port_draw_text(const char *s, Rect r, int align, int font, int fg, int bg, int fillBg);
void  port_draw_cel(int view, int loop, int cel, int x, int y, int pri);
int   port_save_bits(Rect r, int maps);
void  port_restore_bits(int handle);
void  port_free_bits(int handle);
u8   *port_target(Port *p, int *pitch, int *ox, int *oy);

/* compositing */
typedef struct {
    int view, loop, cel, pri;
    s16 x, y;               /* global upper-left */
} CastDraw;
extern CastDraw g_cast[128];
extern int g_castCount;
void gfx_compose(void);
void gfx_mark(int l, int t, int r, int b);   /* background/window region changed */
void gfx_present(void);

/* cursor */
void cursor_set(int num, int visible);
void cursor_set_view(int view, int loop, int cel);
void cursor_show(int on);
/* full-screen platform UI drawn straight onto the presented frame */
int   gfx_nearest(int r, int g, int b);
void  gfx_frame_fill(int l, int t, int r, int b, int col);
int   gfx_frame_text(int x, int y, const char *s, int font, int col);
void  gfx_frame_show(void);
void  gfx_redraw_all(void);

/* save-memory manager (memmgr.c): replaces the control panel's QUIT */
typedef struct { char name[32]; u32 bytes; } NvFile;
int   plat_nv_list(NvFile *out, int max);           /* every file in NVRAM */
void  plat_nv_space(u32 *freeB, u32 *totalB);       /* totalB 0 = unknown */
void  plat_delete_file_exact(const char *name);
void  plat_menu_mode(int on);    /* d-pad sends KEY_UP/KEY_DOWN, not pointer moves */
#define KEY_UP   0x4800
#define KEY_DOWN 0x5000
void  memory_manager(void);
extern int g_cursorX, g_cursorY;

#endif
