/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 GerbilHamster Records (plataforma base); tankg-fx-base contributors
 *
 * tg_types.h: tipos inteiros freestanding e utilitários inline de ponto fixo.
 * O firmware roda bare-metal sem libc, sem ponto flutuante e sem divisão de 64 bits.
 */
#ifndef TG_TYPES_H
#define TG_TYPES_H

/* Tipos inteiros curtos com largura fixa para a arquitetura pi32v2 (32 bits). */
typedef unsigned int   u32;
typedef int            s32;
typedef unsigned short u16;
typedef short          s16;
typedef unsigned char  u8;

/* Converte uma amostra de 24 bits com sinal (alinhada nos 24 LSBs de uma u32)
 * para s32 com extensão de sinal. */
static inline s32 s24(u32 x)
{
    return ((s32)(x << 8)) >> 8;
}

/* Limita x ao intervalo simétrico [-lim, +lim]. */
static inline s32 clamp_s(s32 x, s32 lim)
{
    if (x > lim)  return lim;
    if (x < -lim) return -lim;
    return x;
}

/* Multiplicação em ponto fixo Q12: (a * b) / 2^12 (4096 representa 1,0).
 * Usa produto intermediário de 64 bits para evitar overflow. */
static inline s32 mq12(s32 a, s32 b)
{
    return (s32)(((long long)a * (long long)b) >> 12);
}

/* Multiplicação em ponto fixo Q15: (a * b) / 2^15 (32768 representa 1,0).
 * Usa produto intermediário de 64 bits para evitar overflow. */
static inline s32 mq15(s32 a, s32 b)
{
    return (s32)(((long long)a * (long long)b) >> 15);
}

/* Soft-clipper suave:
 *   - linear até +/-24576 (~ -2,5 dBFS);
 *   - curva parabólica suave entre 24576 e 40960;
 *   - teto rígido em +/-32767 (fundo de escala de áudio Q15). */
static inline s32 soft_clip(s32 x)
{
    s32 neg = x < 0;
    s32 ax  = neg ? -x : x;

    if (ax <= 24576) return x;
    if (ax >= 40960) return neg ? -32767 : 32767;
    {
        s32 d = ax - 24576;                     /* excesso acima do joelho: 0..16384 */
        s32 y = 24576 + d - ((d * d) >> 15);
        if (y > 32767) y = 32767;
        return neg ? -y : y;
    }
}

/* Zera uma região de memória sem depender da libc.
 * O qualificador volatile impede que o clang com -O2 -fno-builtin transforme
 * o laço em uma chamada implícita para memset() (que não existe neste build). */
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
