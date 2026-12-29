/* Headless Linux host platform: virtual clock, scripted input, PPM frame dumps. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "../src/sci.h"

static const char *s_dataDir = "data";
static u32 s_ticks;
static int s_mouseX = 160, s_mouseY = 100;
static u8 s_lastFrame[SCREEN_W * SCREEN_H];
static u8 s_lastPal[768];
static int s_presents;
int g_hostVerbose = 0;
const char *g_dumpDir = "frames";
int g_dumpEvery = 0;

/* scripted input: lines "<tick> click <x> <y>" | "<tick> rclick x y" | "<tick> key <code>" | "<tick> dump <name>" | "<tick> quit" */
typedef struct { u32 tick; char cmd[16]; int a, b; char name[64]; } InEv;
static InEv s_in[512];
static int s_inCount, s_inPos;
static PlatEvent s_queue[16];
static int s_qn;

void host_set_data_dir(const char *d) { s_dataDir = d; }

void host_load_input(const char *file)
{
    FILE *f = fopen(file, "r");
    char line[256];
    if (!f) return;
    while (fgets(line, sizeof(line), f) && s_inCount < 512) {
        InEv *e = &s_in[s_inCount];
        unsigned long t;
        memset(e, 0, sizeof(*e));
        if (line[0] == '#' || line[0] == '\n') continue;
        if (sscanf(line, "%lu %15s", &t, e->cmd) < 2) continue;
        e->tick = t;
        if (!strcmp(e->cmd, "dump")) sscanf(line, "%*lu %*s %63s", e->name);
        else sscanf(line, "%*lu %*s %d %d", &e->a, &e->b);
        s_inCount++;
    }
    fclose(f);
}

static u8 s_cur[32 * 32];
static int s_cw, s_ch, s_chx, s_chy, s_ckey, s_cvis;
void plat_set_cursor(const u8 *bits, int w, int h, int hx, int hy, int key, int visible)
{
    if (w > 32) w = 32;
    if (h > 32) h = 32;
    memcpy(s_cur, bits, w * h);
    s_cw = w; s_ch = h; s_chx = hx; s_chy = hy; s_ckey = key; s_cvis = visible;
}
void plat_warp_mouse(int x, int y) { s_mouseX = x; s_mouseY = y; }

void host_dump(const char *name)
{
    char path[256];
    FILE *f;
    int i;
    sprintf(path, "%s/%s.ppm", g_dumpDir, name);
    f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", SCREEN_W, SCREEN_H);
    for (i = 0; i < SCREEN_W * SCREEN_H; i++) {
        int px = i % SCREEN_W - (s_mouseX - s_chx), py = i / SCREEN_W - (s_mouseY - s_chy);
        u8 idx = s_lastFrame[i];
        const u8 *c;
        if (s_cvis && px >= 0 && py >= 0 && px < s_cw && py < s_ch && s_cur[py * s_cw + px] != s_ckey) idx = s_cur[py * s_cw + px];
        c = s_lastPal + idx * 3;
        fputc(c[0], f); fputc(c[1], f); fputc(c[2], f);
    }
    fclose(f);
    fprintf(stderr, "[host] dumped %s at tick %lu\n", path, (unsigned long)s_ticks);
}

void plat_init(void) {}
void plat_shutdown(void) {}

void plat_present(const u8 *frame, const u8 *pal)
{
    memcpy(s_lastFrame, frame, sizeof(s_lastFrame));
    memcpy(s_lastPal, pal, sizeof(s_lastPal));
    s_presents++;
    if (g_dumpEvery && (s_presents % g_dumpEvery) == 0) {
        char n[32];
        sprintf(n, "f%06d", s_presents);
        host_dump(n);
    }
}

void plat_audio_poll(void) { }

static int s_ptrSpeed = 3;
int plat_get_pointer_speed(void) { return s_ptrSpeed; }
void plat_lock_pointer(int x, int y0, int y1) { (void)x; (void)y0; (void)y1; }
void plat_set_pointer_speed(int v) { s_ptrSpeed = v < 0 ? 0 : v > 6 ? 6 : v; }

void plat_transition(int style, const u8 *frame, const u8 *pal)
{
    (void)frame; (void)pal;
    if (getenv("SNDLOG")) fprintf(stderr, "[transition %d at %lu]\n", style, (unsigned long)s_ticks);
}

void plat_shake(int dx, int dy)
{
    if (getenv("SNDLOG")) fprintf(stderr, "[shake %d,%d at %lu]\n", dx, dy, (unsigned long)s_ticks);
}

static void process_input(void)
{
    while (s_inPos < s_inCount && s_in[s_inPos].tick <= s_ticks) {
        InEv *e = &s_in[s_inPos++];
        if (!strcmp(e->cmd, "click") || !strcmp(e->cmd, "rclick")) {
            int mod = !strcmp(e->cmd, "rclick") ? 3 : 0;
            s_mouseX = e->a; s_mouseY = e->b;
            if (s_qn < 14) {
                s_queue[s_qn].type = 1; s_queue[s_qn].message = 0; s_queue[s_qn].modifiers = mod;
                s_queue[s_qn].x = e->a; s_queue[s_qn].y = e->b; s_qn++;
                s_queue[s_qn].type = 2; s_queue[s_qn].message = 0; s_queue[s_qn].modifiers = mod;
                s_queue[s_qn].x = e->a; s_queue[s_qn].y = e->b; s_qn++;
            }
        } else if (!strcmp(e->cmd, "down") || !strcmp(e->cmd, "up")) {
            s_mouseX = e->a; s_mouseY = e->b;
            if (s_qn < 16) {
                s_queue[s_qn].type = !strcmp(e->cmd, "down") ? 1 : 2; s_queue[s_qn].message = 0; s_queue[s_qn].modifiers = 0;
                s_queue[s_qn].x = e->a; s_queue[s_qn].y = e->b; s_qn++;
            }
        } else if (!strcmp(e->cmd, "move")) {
            s_mouseX = e->a; s_mouseY = e->b;
        } else if (!strcmp(e->cmd, "key")) {
            if (s_qn < 16) {
                s_queue[s_qn].type = 4; s_queue[s_qn].message = e->a; s_queue[s_qn].modifiers = 0;
                s_queue[s_qn].x = s_mouseX; s_queue[s_qn].y = s_mouseY; s_qn++;
            }
        } else if (!strcmp(e->cmd, "dump")) {
            host_dump(e->name);
        } else if (!strcmp(e->cmd, "quit")) {
            { extern u8 *g_heap; FILE *hf; if (getenv("HEAPDUMP") && (hf = fopen(getenv("HEAPDUMP"), "wb"))) { fwrite(g_heap, 1, 0x10000, hf); fclose(hf); } }
            fprintf(stderr, "[host] quit at tick %lu\n", (unsigned long)s_ticks);
            exit(0);
        }
    }
}

int plat_poll(PlatEvent *ev)
{
    /* a modal dialog polls without ever waiting: let simulated time pass */
    static unsigned long lastTick, spins;
    if (s_ticks != lastTick) { lastTick = s_ticks; spins = 0; }
    else if (++spins > 200) { s_ticks++; spins = 0; }
    process_input();
    if (s_qn > 0) {
        *ev = s_queue[0];
        memmove(s_queue, s_queue + 1, sizeof(PlatEvent) * (s_qn - 1));
        s_qn--;
        return 1;
    }
    return 0;
}

void plat_mouse(int *x, int *y) { *x = s_mouseX; *y = s_mouseY; }
static void process_input(void);
u32 plat_ticks(void)
{
    /* busy-waits on the clock (dialogs do this) must see time pass */
    static unsigned long lastTick, reads;
    if (s_ticks != lastTick) { lastTick = s_ticks; reads = 0; }
    else if (++reads > 400) { s_ticks++; reads = 0; process_input(); }
    return s_ticks;
}
void plat_sleep_ticks(int n)
{
    if (n < 1) n = 1;
    s_ticks += n;
    process_input();
}
void *plat_alloc(u32 size) { void *p = malloc(size ? size : 1); if (!p) plat_fatal("oom %lu", (unsigned long)size); return p; }
void plat_free(void *p) { free(p); }

u8 *plat_load_file(const char *name, u32 *len)
{
    char path[512];
    FILE *f;
    long n;
    u8 *buf;
    sprintf(path, "save/%s", name);
    f = fopen(path, "rb");
    if (!f) { sprintf(path, "%s/%s", s_dataDir, name); f = fopen(path, "rb"); }
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    buf = (u8 *)malloc(n ? n : 1);
    if (fread(buf, 1, n, f) != (size_t)n) { fclose(f); free(buf); return NULL; }
    fclose(f);
    *len = (u32)n;
    return buf;
}

int plat_save_file(const char *name, const u8 *data, u32 len)
{
    char path[512];
    FILE *f;
    sprintf(path, "save/%s", name);
    f = fopen(path, "wb");
    if (!f) return 0;
    fwrite(data, 1, len, f);
    fclose(f);
    return 1;
}

/* save-memory manager: the save/ folder stands in for NVRAM (32 KB) */
#include <dirent.h>
#include <sys/stat.h>
int plat_nv_list(NvFile *out, int max)
{
    DIR *d = opendir("save");
    struct dirent *e;
    int n = 0;
    if (!d) return 0;
    while ((e = readdir(d)) && n < max) {
        char path[512];
        struct stat st;
        if (e->d_name[0] == '.') continue;
        sprintf(path, "save/%s", e->d_name);
        if (stat(path, &st) || !S_ISREG(st.st_mode)) continue;
        strncpy(out[n].name, e->d_name, 31); out[n].name[31] = 0;
        out[n].bytes = (u32)st.st_size;
        n++;
    }
    closedir(d);
    {   /* sorted, like a directory listing */
        int i, j;
        for (i = 1; i < n; i++)
            for (j = i; j > 0 && strcmp(out[j - 1].name, out[j].name) > 0; j--) {
                NvFile t = out[j]; out[j] = out[j - 1]; out[j - 1] = t;
            }
    }
    return n;
}
void plat_nv_space(u32 *freeB, u32 *totalB)
{
    NvFile f[64];
    int n = plat_nv_list(f, 64), i;
    u32 used = 0;
    for (i = 0; i < n; i++) used += (f[i].bytes + 63) & ~63u;
    *totalB = 32768;
    *freeB = used > 32768 ? 0 : 32768 - used;
}
void plat_delete_file_exact(const char *name)
{
    char path[512];
    sprintf(path, "save/%s", name);
    remove(path);
}
void plat_menu_mode(int on) { (void)on; }

void plat_delete_file(const char *name)
{
    char path[512];
    sprintf(path, "save/%s", name);
    remove(path);
}

void plat_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

void plat_fatal(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "FATAL: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    host_dump("fatal");
    exit(1);
}

/* ---- audio: logged only (for verifying the sound logic) ---- */
static int s_sndlog = -1;
static int sndlog(void) { if (s_sndlog < 0) s_sndlog = getenv("SNDLOG") != NULL; return s_sndlog; }
static int s_musNum[MUSIC_STREAMS] = { -1, -1, -1 };
void plat_audio_init(void) {}
void plat_audio_service(void) {}
int plat_sfx_play(int voice, const u8 *pcm, u32 len, int rate, int vol, int loop)
{
    (void)pcm;
    if (sndlog()) fprintf(stderr, "[snd %lu] sfx v%d len %lu rate %d vol %d loop %d\n", (unsigned long)s_ticks, voice, (unsigned long)len, rate, vol, loop);
    return 1;
}
void plat_sfx_stop(int voice) { if (sndlog()) fprintf(stderr, "[snd %lu] sfx stop v%d\n", (unsigned long)s_ticks, voice); }
void plat_sfx_volume(int voice, int vol) { (void)voice; (void)vol; }
int plat_music_play(int st, int num, u32 startTick, int vol, int loop)
{
    /* songs live in MUSIC.PAK (see tools/muspack.c): look the number up */
    static unsigned char *idx;
    static int n = -1;
    int i, found = 0;
    if (n < 0) {
        char path[512];
        unsigned char h[16];
        FILE *f;
        n = 0;
        sprintf(path, "%s/MUSIC.PAK", s_dataDir);
        f = fopen(path, "rb");
        if (f && fread(h, 1, 16, f) == 16 && !memcmp(h, "MPAK", 4)) {
            n = (h[4] << 24) | (h[5] << 16) | (h[6] << 8) | h[7];
            idx = malloc(20 * n);
            if (fread(idx, 20, n, f) != (size_t)n) n = 0;
        }
        if (f) fclose(f);
    }
    for (i = 0; i < n; i++)
        if (((idx[i * 20] << 24) | (idx[i * 20 + 1] << 16) | (idx[i * 20 + 2] << 8) | idx[i * 20 + 3]) == num) { found = 1; break; }
    if (!found) { if (sndlog()) fprintf(stderr, "[snd %lu] music %d: no file\n", (unsigned long)s_ticks, num); return 0; }
    s_musNum[st] = num;
    if (sndlog()) fprintf(stderr, "[snd %lu] music s%d play %d at tick %lu vol %d loop %d\n", (unsigned long)s_ticks, st, num, (unsigned long)startTick, vol, loop);
    return 1;
}
void plat_music_stop(int st) { if (sndlog() && s_musNum[st] >= 0) fprintf(stderr, "[snd %lu] music s%d stop %d\n", (unsigned long)s_ticks, st, s_musNum[st]); s_musNum[st] = -1; }
void plat_music_volume(int st, int vol) { (void)st; (void)vol; }
void plat_music_pause(int st, int p) { if (sndlog()) fprintf(stderr, "[snd %lu] music s%d pause %d\n", (unsigned long)s_ticks, st, p); }
int plat_music_playing(int st) { return s_musNum[st] >= 0; }
