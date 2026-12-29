/* In-memory file system for FileIO; files load from the data dir / save area and
   are written back through plat_save_file on close. */
#include <string.h>
#include <ctype.h>
#include "vm.h"

#define MAX_VFILES 16
#define MAX_HANDLES 8
typedef struct { char name[16]; u8 *data; u32 len, cap; int used; } VFile;
typedef struct { int file; u32 pos; int used, dirty; } VHandle;
static VFile s_files[MAX_VFILES];
static VHandle s_h[MAX_HANDLES];

static void upname(char *d, const char *s)
{
    int i;
    for (i = 0; s[i] && i < 15; i++) d[i] = (char)toupper((u8)s[i]);
    d[i] = 0;
}

static int vfind(const char *name, int create)
{
    char n[16];
    int i, fr = -1;
    u8 *buf;
    u32 len;
    upname(n, name);
    for (i = 0; i < MAX_VFILES; i++) {
        if (s_files[i].used && !strcmp(s_files[i].name, n)) return i;
        if (!s_files[i].used && fr < 0) fr = i;
    }
    if (fr < 0) return -1;
    buf = plat_load_file(n, &len);
    if (!buf && !create) return -1;
    memset(&s_files[fr], 0, sizeof(VFile));
    strcpy(s_files[fr].name, n);
    s_files[fr].used = 1;
    if (buf) { s_files[fr].data = buf; s_files[fr].len = len; s_files[fr].cap = len; }
    return fr;
}

static void vgrow(VFile *f, u32 need)
{
    if (need > f->cap) {
        u32 nc = need + 256;
        u8 *nb = (u8 *)plat_alloc(nc);
        if (f->data) { memcpy(nb, f->data, f->len); plat_free(f->data); }
        f->data = nb; f->cap = nc;
    }
}

/* helpers for the save system: share the cache with FileIO */
const u8 *vfs_get(const char *name, u32 *len)
{
    int fi = vfind(name, 0);
    if (fi < 0 || !s_files[fi].len) return NULL;
    *len = s_files[fi].len;
    return s_files[fi].data;
}

int vfs_put(const char *name, const u8 *d, u32 len)
{
    int fi = vfind(name, 1);
    if (fi < 0) return plat_save_file(name, d, len);
    vgrow(&s_files[fi], len);
    memcpy(s_files[fi].data, d, len);
    s_files[fi].len = len;
    if (plat_save_file(s_files[fi].name, d, len)) return 1;
    /* failed (storage full): forget the cached copy */
    s_files[fi].len = 0;
    return 0;
}

void vfs_delete(const char *name)
{
    char n[16];
    int i;
    upname(n, name);
    for (i = 0; i < MAX_VFILES; i++)
        if (s_files[i].used && !strcmp(s_files[i].name, n)) {
            int k;
            for (k = 0; k < MAX_HANDLES; k++) if (s_h[k].used && s_h[k].file == i) s_h[k].used = 0;
            if (s_files[i].data) plat_free(s_files[i].data);
            memset(&s_files[i], 0, sizeof(VFile));
        }
    plat_delete_file(n);
}

u16 k_FileIO(int argc, u16 *argv)
{
    int h;
    VHandle *vh;
    VFile *f;
    switch (argv[0]) {
    case 0: { /* open name mode */
        int mode = argc > 2 ? argv[2] : 0, fi, i;
        fi = vfind(HSTR(argv[1]), mode != 1);
        if (fi < 0) return 0xFFFF;
        if (mode == 2) s_files[fi].len = 0;
        for (i = 0; i < MAX_HANDLES; i++) if (!s_h[i].used) break;
        if (i == MAX_HANDLES) return 0xFFFF;
        s_h[i].used = 1; s_h[i].file = fi; s_h[i].dirty = (mode == 2);
        s_h[i].pos = (mode == 0) ? s_files[fi].len : 0;
        return (u16)(i + 1);
    }
    case 10: return (u16)(vfind(HSTR(argv[1]), 0) >= 0);
    case 4: /* unlink */
        vfs_delete(HSTR(argv[1]));
        return 0;
    case 8: case 9: return 0;
    }
    /* handle-based ops */
    h = (argv[0] == 5) ? (argc > 3 ? argv[3] : 0) : (argc > 1 ? argv[1] : 0);
    if (h < 1 || h > MAX_HANDLES || !s_h[h - 1].used) return 0;
    vh = &s_h[h - 1];
    f = &s_files[vh->file];
    switch (argv[0]) {
    case 1: /* close */
        if (vh->dirty) plat_save_file(f->name, f->data, f->len);
        vh->used = 0;
        return 0;
    case 2: { /* read h buf n */
        u32 n = argv[3];
        if (vh->pos + n > f->len) n = f->len - vh->pos;
        memcpy(g_heap + argv[2], f->data + vh->pos, n);
        vh->pos += n;
        return (u16)n;
    }
    case 3: case 6: { /* write h buf n / fputs h str */
        u32 n = argv[0] == 3 ? argv[3] : (u32)strlen(HSTR(argv[2]));
        vgrow(f, vh->pos + n);
        memcpy(f->data + vh->pos, g_heap + argv[2], n);
        vh->pos += n;
        if (vh->pos > f->len) f->len = vh->pos;
        vh->dirty = 1;
        return (u16)n;
    }
    case 5: { /* fgets buf max h */
        char *d = HSTR(argv[1]);
        int max = argv[2], k = 0;
        if (vh->pos >= f->len) { d[0] = 0; return 0; }
        while (vh->pos < f->len && k < max - 1) {
            char c = (char)f->data[vh->pos++];
            if (c == '\n') break;
            if (c != '\r') d[k++] = c;
        }
        d[k] = 0;
        return argv[1];
    }
    case 7: { /* seek h off whence */
        s32 off = (s16)argv[2], base = argv[3] == 0 ? 0 : argv[3] == 1 ? (s32)vh->pos : (s32)f->len;
        base += off;
        if (base < 0) base = 0;
        if ((u32)base > f->len) base = f->len;
        vh->pos = (u32)base;
        return (u16)base;
    }
    }
    return 0;
}
