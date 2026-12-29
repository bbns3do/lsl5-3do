/* Byte-safe string/memory routines used instead of the 3DO C library's
   (which is slow and suspected of mishandling misaligned addresses). */
#include "sci.h"

void *sci_memmove(void *d, const void *s, u32 n)
{
    u8 *dp = (u8 *)d;
    const u8 *sp = (const u8 *)s;
    if (dp == sp || n == 0) return d;
    if (dp < sp || dp >= sp + n) {
        while (n--) *dp++ = *sp++;
    } else {
        dp += n; sp += n;
        while (n--) *--dp = *--sp;
    }
    return d;
}

void *sci_memset(void *d, int c, u32 n)
{
    u8 *p = (u8 *)d;
    u32 w = (u8)c;
    w |= w << 8; w |= w << 16;
    while (n && ((u32)p & 3)) { *p++ = (u8)c; n--; }
    while (n >= 16) {
        ((u32 *)p)[0] = w; ((u32 *)p)[1] = w; ((u32 *)p)[2] = w; ((u32 *)p)[3] = w;
        p += 16; n -= 16;
    }
    while (n >= 4) { *(u32 *)p = w; p += 4; n -= 4; }
    while (n--) *p++ = (u8)c;
    return d;
}

u32 sci_strlen(const char *s)
{
    const char *p = s;
    while (*p) p++;
    return (u32)(p - s);
}

char *sci_strcpy(char *d, const char *s)
{
    sci_memmove(d, s, sci_strlen(s) + 1);
    return d;
}

char *sci_strncpy(char *d, const char *s, u32 n)
{
    u32 i = 0;
    while (i < n && s[i]) { d[i] = s[i]; i++; }
    while (i < n) d[i++] = 0;
    return d;
}

char *sci_strcat(char *d, const char *s)
{
    sci_strcpy(d + sci_strlen(d), s);
    return d;
}

int sci_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)(u8)*a - (int)(u8)*b;
}

int sci_strncmp(const char *a, const char *b, u32 n)
{
    while (n && *a && *a == *b) { a++; b++; n--; }
    if (!n) return 0;
    return (int)(u8)*a - (int)(u8)*b;
}
