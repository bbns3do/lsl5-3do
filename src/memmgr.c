/* Save-memory manager: takes the place of the control panel's QUIT button
   (a 3DO game is never quit).  Lists every file in NVRAM - any game's - with
   its size and the free space, and deletes the one picked after a yes/no.
   A = delete, B / Start / C = back.  Drawn straight onto the presented
   frame; the game screen is redrawn in full afterwards. */
#include <string.h>
#include <stdio.h>
#include "vm.h"

#define MAXF     48
#define FONT     0
#define TOPY     34
#define ROWS     13

static NvFile s_f[MAXF];
static int s_n;
static int s_bg, s_fg, s_dim, s_hi, s_hiFg, s_warn;

static int is_lsl5(const char *n) { return !strncmp(n, "LSL5", 4); }

static void describe(const char *n, char *out, int max)
{
    out[0] = 0;
    if (!strcmp(n, "LSL5SG.DIR")) { strcpy(out, "LSL5: list of saved games"); return; }
    if (!strcmp(n, "LSL5PREF")) { strcpy(out, "LSL5: pointer speed, volume"); return; }
    if (!strncmp(n, "LSL5SG.", 7)) {
        char d[40];
        if (save_describe(n, d, (int)sizeof(d))) sprintf(out, "LSL5: %.30s", d);
        else strcpy(out, "LSL5: saved game");
    }
}

static int text_w(const char *s)
{
    int w = 0;
    for (; *s; s++) w += font_char_width(FONT, (u8)*s);
    return w;
}

static void center(int y, const char *s, int col)
{
    gfx_frame_text((SCREEN_W - text_w(s)) / 2, y, s, FONT, col);
}

static void reload(void)
{
    s_n = plat_nv_list(s_f, MAXF);
}

static void draw(int sel, int top, int confirm)
{
    char line[64], d[48];
    u32 fr = 0, tot = 0, used = 0;
    int i, fh = font_height(FONT) + 2;
    gfx_frame_fill(0, 0, SCREEN_W, SCREEN_H, s_bg);
    center(4, "SAVE MEMORY", s_fg);
    for (i = 0; i < s_n; i++) used += s_f[i].bytes;
    plat_nv_space(&fr, &tot);
    if (tot) sprintf(line, "%lu bytes free of %lu", (unsigned long)fr, (unsigned long)tot);
    else sprintf(line, "%lu bytes used", (unsigned long)used);
    center(16, line, s_dim);
    gfx_frame_fill(8, TOPY - 4, SCREEN_W - 8, TOPY - 3, s_dim);
    if (!s_n) center(TOPY + 20, "No files in the 3DO's memory.", s_dim);
    for (i = top; i < s_n && i < top + ROWS; i++) {
        int y = TOPY + (i - top) * fh, col = s_fg;
        if (i == sel) {
            gfx_frame_fill(6, y - 1, SCREEN_W - 6, y + fh - 1, s_hi);
            col = s_hiFg;
        }
        gfx_frame_text(10, y, s_f[i].name, FONT, col);
        describe(s_f[i].name, d, (int)sizeof(d));
        if (d[0]) gfx_frame_text(92, y, d, FONT, i == sel ? col : s_dim);
        sprintf(line, "%lu", (unsigned long)s_f[i].bytes);
        gfx_frame_text(SCREEN_W - 10 - text_w(line), y, line, FONT, col);
    }
    if (top > 0) gfx_frame_text(SCREEN_W - 14, TOPY - 13, "^", FONT, s_dim);
    if (top + ROWS < s_n) gfx_frame_text(SCREEN_W - 14, TOPY + ROWS * fh, "v", FONT, s_dim);
    gfx_frame_fill(8, 178, SCREEN_W - 8, 179, s_dim);
    if (confirm && sel < s_n) {
        sprintf(line, "Delete %s?   A = yes   B = no", s_f[sel].name);
        center(184, line, s_warn);
    } else
        center(184, s_n ? "A = delete     B = back" : "B = back", s_fg);
    gfx_frame_show();
}

/* the next button: 1 A, 2 back/no, 3 up, 4 down */
static int next_button(void)
{
    PlatEvent ev;
    for (;;) {
        while (plat_poll(&ev)) {
            if (ev.type == 1) return ev.modifiers ? 2 : 1;
            if (ev.type == 4) {
                if (ev.message == KEY_UP) return 3;
                if (ev.message == KEY_DOWN) return 4;
                if (ev.message == 13 || ev.message == 27) return 2;
            }
        }
        plat_audio_poll();
        plat_sleep_ticks(1);
    }
}

static void delete_file(const char *name)
{
    if (is_lsl5(name)) {
        if (!strncmp(name, "LSL5SG.", 7) && strcmp(name, "LSL5SG.DIR")) save_forget(name);
        vfs_delete(name);          /* drops the cached copy as well */
    } else
        plat_delete_file_exact(name);
}

void memory_manager(void)
{
    PlatEvent ev;
    int sel = 0, top = 0, confirm = 0, b;
    s_bg = gfx_nearest(0, 0, 0);
    s_fg = gfx_nearest(255, 255, 255);
    s_dim = gfx_nearest(150, 150, 150);
    s_hi = gfx_nearest(230, 210, 90);
    s_hiFg = s_bg;
    s_warn = gfx_nearest(255, 110, 110);
    while (plat_poll(&ev)) {}                  /* the click that opened us */
    plat_menu_mode(1);
    cursor_show(0);
    reload();
    for (;;) {
        if (sel >= s_n) sel = s_n - 1;
        if (sel < 0) sel = 0;
        if (sel < top) top = sel;
        if (sel >= top + ROWS) top = sel - ROWS + 1;
        draw(sel, top, confirm);
        b = next_button();
        if (confirm) {
            if (b == 1) {
                delete_file(s_f[sel].name);
                reload();
            }
            confirm = 0;
            continue;
        }
        if (b == 2) break;
        if (b == 3 && sel > 0) sel--;
        if (b == 4 && sel < s_n - 1) sel++;
        if (b == 1 && s_n) confirm = 1;
    }
    plat_menu_mode(0);
    plat_sleep_ticks(2);
    while (plat_poll(&ev)) {}                  /* releases, repeats */
    cursor_show(1);
    gfx_redraw_all();
}
