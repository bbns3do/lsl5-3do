/* Pack rendered <n>.MUS files into one MUSIC.PAK for the 3DO.

   usage: muspack out.pak in1.MUS [in2.MUS ...]

   All music lives in one file so the player opens it once and keeps one
   read in flight for every stream.  Layout (big-endian):
     "MPAK", u32 count, u32 rate, u32 headerBlocks
     count entries of 5 u32: num, firstBlock, totalB, loopB, endB
   padded to whole 2048-byte blocks, then each song's SDX2 data (without the
   32-byte MUS header), each starting on a block boundary so reads of a
   stream never overlap a block already read. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLK 2048

static void put32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);  p[3] = (unsigned char)v;
}
static unsigned long get32(const unsigned char *p)
{
    return ((unsigned long)p[0] << 24) | ((unsigned long)p[1] << 16) | ((unsigned long)p[2] << 8) | p[3];
}
static const char *base(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

int main(int argc, char **argv)
{
    int n = argc - 2, i;
    unsigned long hdrBytes, hdrBlocks, block, rate = 0;
    unsigned char *hdr;
    FILE *out;
    static unsigned char zero[BLK];

    if (n < 1) { fprintf(stderr, "usage: muspack out.pak in.MUS...\n"); return 1; }
    hdrBytes = 16 + 20UL * n;
    hdrBlocks = (hdrBytes + BLK - 1) / BLK;
    hdr = calloc(hdrBlocks, BLK);
    memcpy(hdr, "MPAK", 4);
    put32(hdr + 4, n);
    put32(hdr + 12, hdrBlocks);
    out = fopen(argv[1], "wb");
    if (!out) { perror(argv[1]); return 1; }
    fwrite(hdr, BLK, hdrBlocks, out);          /* rewritten at the end */
    block = hdrBlocks;
    for (i = 0; i < n; i++) {
        FILE *f = fopen(argv[2 + i], "rb");
        unsigned char h[32], *e = hdr + 16 + 20 * i;
        unsigned long total, r;
        unsigned char *data;
        if (!f || fread(h, 1, 32, f) != 32 || memcmp(h, "MUS1", 4)) { fprintf(stderr, "bad %s\n", argv[2 + i]); return 1; }
        total = get32(h + 4);
        r = get32(h + 16);
        if (rate && r != rate) { fprintf(stderr, "%s: rate %lu != %lu\n", argv[2 + i], r, rate); return 1; }
        rate = r;
        data = malloc(total);
        if (fread(data, 1, total, f) != total) { fprintf(stderr, "short %s\n", argv[2 + i]); return 1; }
        fclose(f);
        put32(e, strtoul(base(argv[2 + i]), NULL, 10));
        put32(e + 4, block);
        put32(e + 8, total);
        memcpy(e + 12, h + 8, 8);               /* loopB, endB */
        fwrite(data, 1, total, out);
        if (total % BLK) fwrite(zero, 1, BLK - total % BLK, out);
        block += (total + BLK - 1) / BLK;
        free(data);
    }
    put32(hdr + 8, rate);
    fseek(out, 0, SEEK_SET);
    fwrite(hdr, BLK, hdrBlocks, out);
    fclose(out);
    printf("%s: %d songs, %lu blocks (%lu bytes), %lu Hz\n", argv[1], n, block, block * BLK, rate);
    return 0;
}
