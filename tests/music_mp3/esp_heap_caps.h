#pragma once
#include <stdlib.h>

#define heap_caps_malloc(size, caps) malloc(size)
#define heap_caps_free(ptr) free(ptr)
#if defined(_MSC_VER) && !defined(__clang__)
#define __attribute__(x)
#endif

// Portable equivalents of Helix's target-specific assembly primitives.
#define _ASSEMBLY_H
typedef long long Word64;
static inline int MULSHIFT32(int x, int y) { return (int)(((Word64)x * y) >> 32); }
static inline Word64 MADD64(Word64 sum, int x, int y) { return sum + (Word64)x * y; }
static inline Word64 SAR64(Word64 x, int bits) { return x >> bits; }
static inline int FASTABS(int x) { return abs(x); }
static inline int CLZ(unsigned x)
{
    int n = 32;
    for (; x; x >>= 1) --n;
    return n;
}
