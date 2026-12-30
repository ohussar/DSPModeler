/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 GerbilHamster Records (base platform); tankg-fx-base contributors
 * tg_types.h: freestanding integer types and inline fixed-point helpers (no float, no libc, no 64-bit div).
 */
#ifndef TG_TYPES_H
#define TG_TYPES_H

typedef unsigned int u32;
typedef int s32;
typedef unsigned short u16;
typedef short s16;
typedef unsigned char u8;

static inline s32 s24(u32 x)
{
    return ((s32)(x << 8)) >> 8;
}

static inline s32 clamp_s(s32 x, s32 lim)
{
    if (x > lim) return lim;
    if (x < -lim) return -lim;
    return x;
}

static inline s32 mq12(s32 a, s32 b)
{
    return (s32)(((long long)a * (long long)b) >> 12);
}

static inline s32 mq15(s32 a, s32 b)
{
    return (s32)(((long long)a * (long long)b) >> 15);
}

/* Gentle soft-clipper: linear up to +/-24576 (~ -2.5 dBFS), smooth knee approaching +/-32767. */
static inline s32 soft_clip(s32 x)
{
    s32 neg = x < 0;
    s32 ax = neg ? -x : x;
    if (ax <= 24576) return x;
    if (ax >= 40960) return neg ? -32767 : 32767;
    {
        s32 d = ax - 24576;                /* 0..16384 */
        s32 y = 24576 + d - ((d * d) >> 15);
        if (y > 32767) y = 32767;
        return neg ? -y : y;
    }
}

/* Volatile word/byte loop so clang -O2 -fno-builtin never emits an implicit memset call. */
static inline void mem_zero(void *dst, u32 bytes)
{
    u32 i;
    if ((((u32)dst | bytes) & 3u) == 0u) {
        volatile u32 *w = (volatile u32 *)dst;
        u32 n = bytes >> 2;
        for (i = 0; i < n; i++) w[i] = 0u;
    } else {
        volatile u8 *p = (volatile u8 *)dst;
        for (i = 0; i < bytes; i++) p[i] = 0u;
    }
}

#endif /* TG_TYPES_H */
