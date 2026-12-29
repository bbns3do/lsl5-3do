/* lzrc: small LZ77 + adaptive binary range coder for saved games.
   4 KB window, matches of 3..258 bytes; every bit is coded with an adaptive
   12-bit probability (LZMA style), carry-less 32-bit coder (no 64-bit maths).
   Work memory: about 20 KB while packing, under 3 KB while unpacking. */
#ifndef LZRC_H
#define LZRC_H
#include "sci.h"

/* returns the packed size, or 0 if it doesn't fit in cap (or no memory) */
u32 lzrc_pack(const u8 *src, u32 n, u8 *dst, u32 cap);
/* returns 1 if exactly rawLen bytes were rebuilt from src[0..n) */
int lzrc_unpack(const u8 *src, u32 n, u8 *dst, u32 rawLen);

#endif
