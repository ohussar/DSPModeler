/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 tankg-fx-base contributors
 *
 * fx_dsp.h — blocos de construção de DSP em ponto fixo para efeitos novos.
 *
 * Tudo aqui é inteiro, static inline (sem custo se não for usado) e tem um espelho
 * idêntico em Python (tools/tankgfx/fixed.py), usado pelo protótipo `tgfx.py proto`.
 * Os efeitos Posthaze e Harmonist têm cópias locais equivalentes e não dependem deste arquivo.
 *
 * Convenções: Qn significa "valor * 2^n". Áudio em Q15 (+-32767 = fundo de escala).
 *   Q12: 4096  = 1,0   (ganhos, janelas, senoides)
 *   Q15: 32768 = 1,0   (coeficientes de filtro)
 *   Q4 : 16    = 1,0   (índice de delay com fração de 1/16 de amostra)
 */
#ifndef FX_DSP_H
#define FX_DSP_H

#include "tg_types.h"

/* Suavização de parâmetro (evita estalos ao girar um knob).
 * 'cur_x256' guarda o valor atual multiplicado por 256 (8 bits extras de precisão);
 * 'target' é o alvo na escala normal. Devolve o novo cur_x256.
 * shift 7 ~= 3 ms, shift 10 ~= 23 ms (a 44,1 kHz, atualizando 1x por amostra). */
static inline s32 fx_glide8(s32 cur_x256, s32 target, u32 shift)
{
    return cur_x256 + (((target << 8) - cur_x256) >> shift);
}

/* Valor absoluto (s32). */
static inline s32 fx_abs(s32 x)
{
    return x < 0 ? -x : x;
}

/* Senoide bipolar [-4096 .. +4096] a partir de uma fase de 32 bits (0 .. 2^32 = 1 ciclo).
 * Aproximação parabólica: sem tabela, sem float. Fase 0 = mínimo; fase 0x80000000 = máximo. */
static inline s32 fx_sin_q12(u32 phase)
{
    u32 sector = phase >> 19;                                   /* 0..8191 */
    s32 triangle = (sector < 4096u) ? ((s32)sector - 2048) : (6144 - (s32)sector);
    s32 scaled = triangle << 1;                                 /* -4096..+4096 */
    s32 abs_scaled = scaled < 0 ? -scaled : scaled;
    return (scaled * (8192 - abs_scaled)) >> 12;
}

/* Janela suave (smoothstep) [0 .. 4096] para fase de 16 bits; w(p) + w(p + 32768) ~= 4096.
 * Usada para fazer crossfade entre "grãos" (pitch-shifter, granular). */
static inline s32 fx_hann_q12(u32 phase_16)
{
    u32 mirrored = (phase_16 < 32768u) ? phase_16 : (65535u - phase_16);
    u32 norm = mirrored >> 3;                                   /* 0..4095 */
    u32 norm_sq = (norm * norm) >> 12;
    return (s32)((norm_sq * (12288u - 2u * norm)) >> 12);
}

/* Leitura de buffer circular de s16 com interpolação linear.
 * 'mask' = tamanho - 1 (o tamanho precisa ser potência de 2).
 * 'write_idx' = próxima posição de escrita. 'delay_q4' = atraso em 1/16 de amostra
 * (atraso mínimo útil: 16 = 1 amostra; máximo: (tamanho - 2) * 16). */
static inline s32 fx_read_delay_s16_q4(const s16 *buf, u32 mask, u32 write_idx, u32 delay_q4)
{
    u32 idx0 = (write_idx - 1u - (delay_q4 >> 4)) & mask;
    u32 idx1 = (idx0 - 1u) & mask;
    s32 frac = (s32)(delay_q4 & 15u);
    s32 sample0 = buf[idx0];
    return sample0 + (((buf[idx1] - sample0) * frac) >> 4);
}

/* Filtro passa-baixa de 1 polo: *state += (x - *state) * coeff.
 * coeff em Q15: ~600 (130 Hz) .. ~16700 (5 kHz) .. 32768 (aberto). Devolve a saída filtrada. */
static inline s32 fx_lp1(s32 *state, s32 input, s32 coeff_q15)
{
    *state += mq15(input - *state, coeff_q15);
    return *state;
}

/* Filtro Biquad Peaking / Dip (corte ou reforço em frequência específica), 100% inteiro em Q12.
 * Sem float, sem libc e sem divisão de 64 bits. Permite variar freq_hz e gain_db em tempo real! */
struct fx_biquad {
    s32 b0, b1, b2, a1, a2;          /* coeficientes normalizados em Q12 (4096 = 1,0) */
    s32 x1_l, x2_l, y1_l, y2_l;      /* memória canal esquerdo */
    s32 x1_r, x2_r, y1_r, y2_r;      /* memória canal direito */
};

/* Calcula os coeficientes de peaking/dip:
 *   freq_hz: 50 .. 16000 Hz
 *   gain_db: -18 .. +18 dB (negativo = dip/corte, positivo = boost/reforço)
 *   q_x10  : 5 .. 100 (largura Q * 10; ex.: 15 = Q 1,5, 20 = Q 2,0, 40 = corte estreito) */
static inline void fx_biquad_peaking(struct fx_biquad *bq, u32 freq_hz, s32 gain_db, u32 q_x10)
{
    static const u16 EQ_A_Q12[37] = {
        1453, 1539, 1631, 1727, 1830, 1938, 2053, 2175, 2303, 2440,
        2584, 2738, 2900, 3072, 3254, 3446, 3651, 3867, 4096, 4339,
        4596, 4868, 5157, 5462, 5786, 6129, 6492, 6876, 7284, 7715,
        8173, 8657, 9170, 9713, 10289, 10898, 11544
    };
    u32 phase;
    s32 amp_q12, cos_w0, sin_w0, alpha, a_term, b0, b1, b2, a0, a1, a2;

    if (freq_hz < 50u) freq_hz = 50u;
    if (freq_hz > 16000u) freq_hz = 16000u;
    if (gain_db < -18) gain_db = -18;
    if (gain_db > 18) gain_db = 18;
    if (q_x10 < 5u) q_x10 = 5u;
    if (q_x10 > 100u) q_x10 = 100u;

    phase = freq_hz * 97391u;                            /* 2^32 / 44100 ~= 97391 */
    amp_q12 = (s32)EQ_A_Q12[gain_db + 18];
    cos_w0 = -fx_sin_q12(phase);
    sin_w0 = fx_sin_q12(phase + 0x40000000u);
    alpha = (sin_w0 * 5) / (s32)q_x10;                   /* sin(w0) / (2 * Q) em Q12 */
    a_term = (alpha << 12) / amp_q12;

    b0 = 4096 + mq12(alpha, amp_q12);
    b1 = -2 * cos_w0;
    b2 = 4096 - mq12(alpha, amp_q12);
    a0 = 4096 + a_term;
    a1 = -2 * cos_w0;
    a2 = 4096 - a_term;

    bq->b0 = (b0 << 12) / a0;
    bq->b1 = (b1 << 12) / a0;
    bq->b2 = (b2 << 12) / a0;
    bq->a1 = (a1 << 12) / a0;
    bq->a2 = (a2 << 12) / a0;
}

/* Aplica o biquad em estéreo (L e R modificados no lugar). */
static inline void fx_biquad_process_lr(struct fx_biquad *bq, s32 *left, s32 *right)
{
    s32 xl = *left;
    s32 xr = *right;
    s32 yl = mq12(bq->b0, xl) + mq12(bq->b1, bq->x1_l) + mq12(bq->b2, bq->x2_l)
           - mq12(bq->a1, bq->y1_l) - mq12(bq->a2, bq->y2_l);
    s32 yr = mq12(bq->b0, xr) + mq12(bq->b1, bq->x1_r) + mq12(bq->b2, bq->x2_r)
           - mq12(bq->a1, bq->y1_r) - mq12(bq->a2, bq->y2_r);
    bq->x2_l = bq->x1_l; bq->x1_l = xl; bq->y2_l = bq->y1_l; bq->y1_l = yl;
    bq->x2_r = bq->x1_r; bq->x1_r = xr; bq->y2_r = bq->y1_r; bq->y1_r = yr;
    *left = yl;
    *right = yr;
}

#endif /* FX_DSP_H */
