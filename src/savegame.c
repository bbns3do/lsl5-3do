/* Save / restore for the console port.

   Saved games use the same names as Sierra's interpreter so the game's own
   save dialog (SAVE.SC) works unchanged, including its Delete button:
     LSL5SG.DIR   directory: { u16 num, description, '\n' } ... u16 0xFFFF
                  (most recent first)
     LSL5SG.nnn   one saved game:
                    "L5SZ", description[36], u32 rawLen, then lzrc-packed:
                    u32 soundLen, sound state, VM snapshot (script table +
                    heap delta, see vm.c).  NVRAM is 32 KB for every game, so
                    packing makes saves about a third smaller.  Older saves
                    ("L5SV", the same without packing) still load.

   There is no keyboard, so the dialog's name box is pre-filled with a fresh
   "Save N - Place" (script 990 is patched to call SaveDefaultName instead of
   copying the newest save's name). */
#include <string.h>
#include <stdio.h>
#include "vm.h"
#include "lzrc.h"

#define COMMENT   36
#define MAXSAVES  20
#define GLOBAL_CUR_ROOM 11

typedef struct { int num; char desc[COMMENT]; } DirEnt;

static void file_name(char *d, int num) { sprintf(d, "LSL5SG.%03d", num); }

static int dir_read(DirEnt *e)
{
    u32 len, p = 0;
    const u8 *d = vfs_get("LSL5SG.DIR", &len);
    int n = 0;
    if (!d) return 0;
    while (p + 2 <= len && n < MAXSAVES) {
        u16 num = (u16)(d[p] | (d[p + 1] << 8));
        int k = 0;
        if (num == 0xFFFF) break;
        p += 2;
        while (p < len && d[p] != '\n' && d[p]) {
            if (k < COMMENT - 1) e[n].desc[k++] = (char)d[p];
            p++;
        }
        p++;
        e[n].desc[k] = 0;
        e[n].num = num;
        n++;
    }
    return n;
}

static int dir_write(const DirEnt *e, int n)
{
    u8 buf[MAXSAVES * (COMMENT + 3) + 2];
    u32 o = 0;
    int i;
    for (i = 0; i < n; i++) {
        u32 l = (u32)strlen(e[i].desc);
        buf[o++] = (u8)e[i].num; buf[o++] = (u8)(e[i].num >> 8);
        memcpy(buf + o, e[i].desc, l); o += l;
        buf[o++] = '\n';
    }
    buf[o++] = 0xFF; buf[o++] = 0xFF;
    return vfs_put("LSL5SG.DIR", buf, o);
}

/* for the save-memory manager: "LSL5SG.nnn" -> its description */
int save_describe(const char *fname, char *out, int max)
{
    DirEnt e[MAXSAVES];
    int n = dir_read(e), i;
    char fn[16];
    for (i = 0; i < n; i++) {
        file_name(fn, e[i].num);
        if (!strcmp(fn, fname)) {
            strncpy(out, e[i].desc, (u32)max - 1); out[max - 1] = 0;
            return 1;
        }
    }
    return 0;
}

/* the manager deleted "LSL5SG.nnn": take it out of the directory too */
void save_forget(const char *fname)
{
    DirEnt e[MAXSAVES];
    int n = dir_read(e), i, k = 0;
    char fn[16];
    for (i = 0; i < n; i++) {
        file_name(fn, e[i].num);
        if (strcmp(fn, fname)) e[k++] = e[i];
    }
    if (k == n) return;
    if (k) dir_write(e, k); else vfs_delete("LSL5SG.DIR");
}

/* GetSaveFiles gameName names nums -> count */
u16 k_GetSaveFiles(int argc, u16 *argv)
{
    DirEnt e[MAXSAVES];
    int n = dir_read(e), i;
    u16 names = argc > 1 ? argv[1] : 0, nums = argc > 2 ? argv[2] : 0;
    for (i = 0; i < n; i++) {
        if (names) { strncpy(HSTR(names + i * COMMENT), e[i].desc, COMMENT - 1); HSTR(names + i * COMMENT)[COMMENT - 1] = 0; }
        if (nums) HW(nums + i * 2, e[i].num);
    }
    if (names) HSTR(names + n * COMMENT)[0] = 0;
    return (u16)n;
}

/* "Save N - ..." -> N, else -1 (parsed by hand: the 3DO has no sscanf) */
static int auto_save_num(const char *d)
{
    int n = 0, digits = 0;
    if (strncmp(d, "Save ", 5)) return -1;
    d += 5;
    while (*d >= '0' && *d <= '9' && digits < 5) { n = n * 10 + (*d++ - '0'); digits++; }
    if (!digits || strncmp(d, " - ", 3)) return -1;
    return n;
}

static int highest_save_num(void)
{
    DirEnt e[MAXSAVES];
    int n = dir_read(e), i, hi = 0, k;
    for (i = 0; i < n; i++) if ((k = auto_save_num(e[i].desc)) > hi) hi = k;
    return hi;
}

static const char *place_name(int room);

/* SaveGame gameName num description version -> TRUE if saved */
/* Game::save sets the wait cursor before SaveGame and only puts the old one
   back after its "disk full" message (Sierra's order), so that message would
   show with the wait cursor: on failure, back to the normal cursor first */
#define GLOBAL_NORMAL_CURSOR 20
static u16 save_failed(void)
{
    u16 a[2];
    a[0] = HR(vm_globals() + GLOBAL_NORMAL_CURSOR * 2);
    a[1] = 1;
    if (S.setCursor >= 0) vm_invoke(vm_script_export(0, 0), S.setCursor, 2, a);
    return 0;
}

u16 k_SaveGame(int argc, u16 *argv)
{
    char fname[16], desc[COMMENT];
    DirEnt e[MAXSAVES];
    u32 max = 0x2000, o, n;      /* saves are ~3KB; grow only if needed */
    u8 *buf;
    int num = argc > 1 ? argv[1] : 0, ne, i, ok;
    memset(desc, 0, sizeof(desc));
    if (argc > 2 && argv[2]) strncpy(desc, HSTR(argv[2]), COMMENT - 1);
    {   /* overwriting an automatically named save: it becomes the newest, so
           give it the next number and the current place */
        DirEnt d[MAXSAVES];
        int nd = dir_read(d), k;
        for (k = 0; k < nd; k++)
            if (d[k].num == num && auto_save_num(desc) >= 0) {
                sprintf(desc, "Save %d - %s", highest_save_num() + 1,
                        place_name((s16)HR(vm_globals() + GLOBAL_CUR_ROOM * 2)));
                break;
            }
    }
    for (;;) {
        buf = (u8 *)plat_alloc(max);
        memcpy(buf, "L5SV", 4);
        memcpy(buf + 4, desc, COMMENT);
        o = 4 + COMMENT + 4;
        n = snd_save(buf + o, 512);
        buf[o - 4] = (u8)n; buf[o - 3] = (u8)(n >> 8); buf[o - 2] = 0; buf[o - 1] = 0;
        o += n;
        n = vm_snapshot(buf + o, max - o);
        if (n) break;
        plat_free(buf);
        if (max >= 0x12000) return save_failed();
        max *= 3;
    }
    o += n;
    {   /* pack everything after the description */
        u32 raw = o - (4 + COMMENT);
        u8 *z = (u8 *)plat_alloc(o);
        if (z) {
            u32 zn = lzrc_pack(buf + 4 + COMMENT, raw, z + 4 + COMMENT + 4, o - (4 + COMMENT + 4));
#ifdef AUTOTEST
            if (zn) {
                u8 *chk = (u8 *)plat_alloc(raw);
                int okk = chk && lzrc_unpack(z + 4 + COMMENT + 4, zn, chk, raw);
                printf("lzrc self-test: raw %lu packed %lu unpack %d same %d\n", (unsigned long)raw, (unsigned long)zn,
                       okk, okk && !memcmp(chk, buf + 4 + COMMENT, raw));
                if (chk) plat_free(chk);
            }
#endif
            if (zn) {
                memcpy(z, "L5SZ", 4);
                memcpy(z + 4, desc, COMMENT);
                z[4 + COMMENT] = (u8)raw; z[4 + COMMENT + 1] = (u8)(raw >> 8);
                z[4 + COMMENT + 2] = (u8)(raw >> 16); z[4 + COMMENT + 3] = (u8)(raw >> 24);
                plat_free(buf);
                buf = z;
                o = 4 + COMMENT + 4 + zn;
            } else
                plat_free(z);
        }
    }
    file_name(fname, num);
    ok = vfs_put(fname, buf, o);
    plat_log("SaveGame %s \"%s\": %lu bytes%s\n", fname, desc, (unsigned long)o, ok ? "" : " FAILED");
    plat_free(buf);
    if (!ok) return save_failed();
    /* directory: this game moves to the top */
    ne = dir_read(e);
    for (i = 0; i < ne; i++)
        if (e[i].num == num) { memmove(&e[i], &e[i + 1], sizeof(DirEnt) * (ne - i - 1)); ne--; break; }
    if (ne >= MAXSAVES) ne = MAXSAVES - 1;
    memmove(&e[1], &e[0], sizeof(DirEnt) * ne);
    e[0].num = num;
    strcpy(e[0].desc, desc);
    if (!dir_write(e, ne + 1)) {
        vfs_delete(fname);
        return save_failed();
    }
    return 1;
}

/* a save as "L5SV" + description + raw data, unpacking an "L5SZ" one */
static u8 *s_unpacked;
static const u8 *load_save(int num, u32 *len)
{
    char fname[16];
    const u8 *d;
    u32 raw;
    file_name(fname, num);
    d = vfs_get(fname, len);
    if (!d || *len < 4 + COMMENT + 4) return NULL;
    if (!memcmp(d, "L5SV", 4)) return d;
    if (memcmp(d, "L5SZ", 4)) return NULL;
    raw = d[4 + COMMENT] | ((u32)d[4 + COMMENT + 1] << 8) | ((u32)d[4 + COMMENT + 2] << 16) | ((u32)d[4 + COMMENT + 3] << 24);
    if (raw < 4 || raw > 0x40000UL) return NULL;
    if (s_unpacked) { plat_free(s_unpacked); s_unpacked = NULL; }
    s_unpacked = (u8 *)plat_alloc(4 + COMMENT + raw);
    if (!s_unpacked) return NULL;
    memcpy(s_unpacked, "L5SV", 4);
    memcpy(s_unpacked + 4, d + 4, COMMENT);
#ifdef AUTOTEST
    printf("load_save %s: file %lu raw %lu\n", fname, (unsigned long)*len, (unsigned long)raw);
#endif
    if (!lzrc_unpack(d + 4 + COMMENT + 4, *len - (4 + COMMENT + 4), s_unpacked + 4 + COMMENT, raw)) {
        plat_free(s_unpacked); s_unpacked = NULL;
        return NULL;
    }
    *len = 4 + COMMENT + raw;
    return s_unpacked;
}

/* CheckSaveGame gameName num version */
u16 k_CheckSaveGame(int argc, u16 *argv)
{
    u32 len, sl;
    const u8 *d = load_save(argc > 1 ? argv[1] : 0, &len);
#ifdef AUTOTEST
    printf("CheckSaveGame %d: %s\n", argc > 1 ? argv[1] : 0, d ? "loaded" : "NOT loaded");
#endif
    if (!d) return 0;
    sl = d[4 + COMMENT] | (d[4 + COMMENT + 1] << 8);
    if (4 + COMMENT + 4 + sl > len) return 0;
    return (u16)vm_snapshot_valid(d + 4 + COMMENT + 4 + sl, len - (4 + COMMENT + 4 + sl));
}

static u8 *s_pendingSnd;
static u8 *s_startupScreen;   /* office screen kept during the startup restore */
static u32 s_pendingSndLen;

/* RestoreGame gameName num version: does not return on success */
u16 k_RestoreGame(int argc, u16 *argv)
{
    u32 len, sl, off;
    const u8 *d;
    u8 *copy;
    if (!k_CheckSaveGame(argc, argv)) return 0;
    d = load_save(argc > 1 ? argv[1] : 0, &len);
    copy = (u8 *)plat_alloc(len);
    memcpy(copy, d, len);
    sl = copy[4 + COMMENT] | (copy[4 + COMMENT + 1] << 8);
    off = 4 + COMMENT + 4;
    if (s_pendingSnd) plat_free(s_pendingSnd);
    s_pendingSnd = (u8 *)plat_alloc(sl + 1);
    memcpy(s_pendingSnd, copy + off, sl);
    s_pendingSndLen = sl;
    snd_init();
    gfx_restore_reset();
    vm_restore_snapshot(copy + off + sl, len - off - sl);   /* longjmps */
    return 0;
}

/* called by the VM once the heap is back, before theGame::replay */
void kernel_after_restore(void)
{
    kernel_flush_events();
    if (s_startupScreen) { plat_free(s_startupScreen); s_startupScreen = NULL; }
    g_freezeAnimate = 0;
    if (s_pendingSnd) {
        snd_restore(s_pendingSnd, s_pendingSndLen);
        plat_free(s_pendingSnd);
        s_pendingSnd = NULL;
    }
}

/* where the player is, for save names */
static const char *place_name(int room)
{
    if (room < 200) return "Hollywood";
    if (room < 250) return "Limousine";
    if (room < 310) return "Airport";
    if (room < 400) return "Airplane";
    if (room < 460) return "Patti";
    if (room < 500) return "Finale";
    if (room < 600) return "New York";
    if (room < 700) return "Baltimore";
    if (room < 800) return "Atlantic City";
    if (room < 900) return "Philadelphia";
    return "Miami";
}

/* SaveDefaultName dest names: write "Save N - Place" (N not used by any
   existing save name) into dest; replaces the dialog's StrCpy */
u16 k_SaveDefaultName(int argc, u16 *argv)
{
    u16 dest = argc > 0 ? argv[0] : 0, names = argc > 1 ? argv[1] : 0;
    int n, i, used;
    char tmp[16];
    if (!dest) return 0;
    /* the newest save always has the highest number */
    n = 0;
    for (i = 0; names && i < MAXSAVES && HSTR(names + i * COMMENT)[0]; i++)
        if ((used = auto_save_num(HSTR(names + i * COMMENT))) > n) n = used;
    n++;
    (void)tmp;
    sprintf(HSTR(dest), "Save %d - %s", n, place_name((s16)HR(vm_globals() + GLOBAL_CUR_ROOM * 2)));
    return dest;
}

/* HaveSaves -> number of saved games (used by the patched password room) */
u16 k_HaveSaves(int argc, u16 *argv)
{
    DirEnt e[MAXSAVES];
    (void)argc; (void)argv;
    return (u16)dir_read(e);
}

/* Once per power-on, if there are saved games, open the game's restore
   dialog (as the PC release does after the title).  Shown over the password
   room's open folder; Cancel puts the screen back and carries on. */
static void offer_startup_restore(void)
{
    static int done;
    DirEnt e[MAXSAVES];
    if (!done) {
        done = 1;
#ifdef FORCE_STARTUP_RESTORE
        if (1) {
#else
        if (dir_read(e) > 0) {
#endif
            /* show it over the password room's open folder, not the office;
               keep the office screen to put back if the player cancels */
            u32 n = SCREEN_W * SCREEN_H;
            int cast = g_castCount;
            u8 *sv = (u8 *)plat_alloc(n * 3 + 768 + 256);
            s_startupScreen = sv;
            memcpy(sv, g_visual, n); memcpy(sv + n, g_priority, n); memcpy(sv + 2 * n, g_control, n);
            memcpy(sv + 3 * n, g_palette, 768); memcpy(sv + 3 * n + 768, g_palUsed, 256);
            g_castCount = 0;
            gfx_draw_pic(111, 1, 0);
            gfx_mark(0, 0, SCREEN_W, SCREEN_H);
            gfx_present();
            g_freezeAnimate = 1;     /* the room's actors stay off the folder */
            vm_send0(vm_script_export(0, 0), S.restore);   /* longjmps if restored */
            g_freezeAnimate = 0;
            memcpy(g_visual, sv, n); memcpy(g_priority, sv + n, n); memcpy(g_control, sv + 2 * n, n);
            memcpy(g_palette, sv + 3 * n, 768); memcpy(g_palUsed, sv + 3 * n + 768, 256);
            g_castCount = cast;
            plat_free(sv);
            s_startupScreen = NULL;
            gfx_mark(0, 0, SCREEN_W, SCREEN_H);
            gfx_present();
            kernel_flush_events();
        }
    }
}

/* replaces room 120's (SetFFRoom 155): reached when the intro is skipped */
u16 k_StartupRestore(int argc, u16 *argv)
{
    vm_call_export(0, 13, argc, argv);            /* SetFFRoom */
    offer_startup_restore();
    return 0;
}

/* replaces room 110's last (TPrint 110 1) "An East Coast meeting is not
   going too well...": the end of the credits when the intro plays out */
u16 k_StartupRestoreTPrint(int argc, u16 *argv)
{
    offer_startup_restore();
    return vm_call_export(0, 14, argc, argv);     /* TPrint */
}

/* pointer speed and volume survive power-off: a 6-byte file in NVRAM,
   written when a control panel slider drag ends and a value changed.  Not
   part of saved games, so restoring a game leaves them alone. */
#define PREFS_NAME "LSL5PREF"
static u8 s_prefs[6];

static void prefs_make(u8 *d)
{
    d[0] = 'L'; d[1] = '5'; d[2] = 'P'; d[3] = 1;
    d[4] = (u8)plat_get_pointer_speed();
    d[5] = (u8)snd_get_master();
}

void prefs_load(void)
{
    u32 len = 0;
    const u8 *d = vfs_get(PREFS_NAME, &len);
    if (d && len == 6 && d[0] == 'L' && d[1] == '5' && d[2] == 'P' && d[3] == 1) {
        plat_set_pointer_speed(d[4]);
        snd_set_master(d[5]);
    }
    prefs_make(s_prefs);
}

void prefs_save_if_changed(void)
{
    u8 d[6];
    prefs_make(d);
    if (!memcmp(d, s_prefs, 6)) return;
    if (vfs_put(PREFS_NAME, d, 6)) memcpy(s_prefs, d, 6);
}
