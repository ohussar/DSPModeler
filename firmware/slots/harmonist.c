/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 tankg-fx-base contributors
 *
 * harmonist.c — Motor DSP do Harmonizador Diatônico (Banco 2 'H')
 *
 * Arquitetura de processamento:
 *   1. Áudio principal em 44,1 kHz (latência média do pitch-shifter ~= 24 ms):
 *      - Duas vozes independentes usam deslocamento granular dual-head com janela Hann
 *        complementar (w0 + w1 = 1,0) acoplada a uma fase de 27 bits, evitando cliques
 *        tanto para cima quanto para baixo.
 *      - S-Bend (botão D) multiplica suavemente a razão das vozes ativas até 2,0x (+1 oct).
 *        Se ambas as vozes estiverem desligadas ou em '-', atua como pitch-glide standalone (+1 oct).
 *   2. Detector de altura monofônico YIN (L1-CMNDF) decimado 4x para 11,025 kHz:
 *      - Filtro passa-baixa de 2 polos (~850 Hz) isola a fundamental da guitarra.
 *      - A busca de lags (8..154 amostras ~= 71,6 Hz .. 1378 Hz) é fatiada em 4 blocos de
 *        áudio consecutivos (~5,8 ms por leitura completa), mantendo a CPU baixa e uniforme.
 *      - A comparação do limiar CMNDF usa multiplicação cruzada em 64 bits (sem divisão 64-bit).
 *      - Interpolação parabólica refina o período em Q4 (1/16 de amostra), convertido em nota
 *        MIDI (36..90) por busca binária e estabilizado por filtro mediana de 3 leituras.
 *   3. Solucionador diatônico:
 *      - Encontra o grau mais próximo na escala selecionada (em relação à tonalidade), avança
 *        os graus do intervalo pedido, converte para semitons (-12..+12) e consulta a razão
 *        exata em Q16 (SEMITONE_RATIO_Q16).
 *      - Na escala Blues Menor ('u'), a blue note b5 é harmonizada sobre os 5 graus estáveis
 *        da pentatônica menor para evitar trítonos acidentais.
 *
 * Convenções de ponto fixo (sem float, sem divisão de 64 bits, sem libc, .data = 00000000):
 *   - Q4  : 16    = 1,0 (índices fracionários do pitch-shifter e período YIN).
 *   - Q12 : 4096  = 1,0 (ganhos, janelas Hann, crossfeed estéreo).
 *   - Q15 : 32768 = 1,0 (coeficientes dos filtros passa-baixa).
 *   - Q16 : 65536 = 1,0 (razões de afinação/pitch-shift e rampa do S-Bend).
 *   - Q20 : (Q12 << 8) = ganhos suavizados (gliding) contra zipper noise.
 *
 * Uso de memória (exclusiva do banco ativo):
 *   - ctx->state : struct harmonist_state (bem abaixo de FX_STATE_SIZE = 2 KiB).
 *   - ctx->ram_a : struct harmonist_ram_a (~9,8 KiB de 160 KiB disponíveis).
 */
#include "harmonist.h"

/* ------------------------------------------------------------------ dimensões e máscaras */
#define PITCH_BUF_LEN       4096u               /* buffer circular do pitch-shifter @ 44,1 kHz */
#define PITCH_BUF_MASK      (PITCH_BUF_LEN - 1u)
#define GRAIN_WINDOW_MASK   0x07FFFFFFu         /* fase de 27 bits ~= 2048 amostras (46,4 ms) */
#define GRAIN_HALF_WINDOW   0x04000000u         /* defasagem de 180° entre as duas cabeças */

#define TRACKER_BUF_LEN     512u                /* buffer de detecção @ 11,025 kHz (s16) */
#define TRACKER_BUF_MASK    (TRACKER_BUF_LEN - 1u)
#define TRACKER_MIN_LAG     8u                  /* ~1378 Hz (F6) */
#define TRACKER_MAX_LAG     154u                /* ~71,6 Hz (abaixo do Mi grave = 82,4 Hz) */

/* ------------------------------------------------------------------ estruturas de memória */

/* Buffers grandes alocados em ctx->ram_a (160 KiB disponíveis). */
struct harmonist_ram_a {
    s16 pitch_buf[PITCH_BUF_LEN];
    s16 tracker_buf[TRACKER_BUF_LEN];
    u32 lag_diff[TRACKER_MAX_LAG + 2u];         /* soma das diferenças absolutas por lag */
};

/* Estado mutável alocado em ctx->state (zerado automaticamente antes de harmonist_init). */
struct harmonist_state {
    /* Alvos de ganho (Q12) e ganhos suavizados (Q20 = Q12 << 8) */
    s32 target_dry_q12;
    s32 target_voice1_q12;
    s32 target_voice2_q12;
    s32 dry_gain_q20;
    s32 voice1_gain_q20;
    s32 voice2_gain_q20;

    /* Tone das harmonias, abertura estéreo e rampa do S-Bend (+1 oitava) */
    s32 tone_coeff_q15;
    s32 stereo_spread_q12;
    u32 sbend_ratio_q16;                        /* 65536 (1,0x) .. 131072 (2,0x) */
    u32 sbend_step_q16;                         /* velocidade da rampa por amostra */

    /* Seletores quantizados com histerese e chaves dos botões B, C e D */
    u8  key_index;                              /* 0..11 (C .. B) */
    u8  scale_index;                            /* 0..12 (12 escalas + cromático fixo) */
    u8  voice1_interval;                        /* 0..11 (-, 8., 6., 5., 4., 3., 0, 3..8) */
    u8  voice2_interval;                        /* 0..11 */
    u8  voice1_enabled;
    u8  voice2_enabled;
    u8  sbend_enabled;
    u8  controls_initialized;                   /* evita exibir popup antes do primeiro giro */

    /* Estado do pitch-shifter dual-voice (44,1 kHz) */
    u32 pitch_write_idx;
    u32 grain_phase_q16[2];                     /* fase de 27 bits de cada voz */
    s32 voice_ratio_cur_q16[2];                 /* razão atual suavizada (Q16) */
    s32 voice_ratio_target_q16[2];              /* razão alvo calculada pela escala (Q16) */
    s32 voice_tone_lp[2];                       /* filtro Tone passa-baixa individual por voz */

    /* Estado do detector de nota YIN fatiado em 4 blocos (11,025 kHz) */
    s32 tracker_lp_stage1;                      /* passa-baixa 2 polos (~850 Hz) para fundamental */
    s32 tracker_lp_stage2;
    s32 tracker_energy_env;                     /* envelope de entrada para silenciar ruído */
    u32 tracker_write_idx;
    u32 tracker_anchor_idx;                     /* snapshot fixo durante as 4 fatias do mesmo quadro */
    u8  decimate_counter;                       /* conta 0..3 para decimação 4x */
    u8  tracker_slice_phase;                    /* fatia atual (0..3) */
    u8  detected_midi_note;                     /* nota estável após mediana de 3 amostras */
    u8  midi_median_buf[3];
    u8  midi_median_idx;
};

typedef char harmonist_ram_a_fits[(sizeof(struct harmonist_ram_a) <= FX_RAM_A_SIZE) ? 1 : -1];
typedef char harmonist_state_fits[(sizeof(struct harmonist_state) <= FX_STATE_SIZE) ? 1 : -1];

/* ------------------------------------------------------------------ tabelas constantes (.rodata) */

struct scale_def {
    u8 num_notes;
    u8 semitones[7];
};

/* Display 7-seg das 12 tonalidades: C, C., d, d., E, F, F., G, G., A, A., b (bit 7 = #) */
static const u8 KEY_DISPLAY_SEG[12] = {
    0x39u, 0xB9u, 0x5Eu, 0xDEu, 0x79u, 0x71u, 0xF1u, 0x3Du, 0xBDu, 0x77u, 0xF7u, 0x7Cu
};

/* Display 7-seg das 13 escalas: 1..9, A, b, u, c */
static const u8 SCALE_DISPLAY_SEG[13] = {
    0x06u, 0x5Bu, 0x4Fu, 0x66u, 0x6Du, 0x7Du, 0x07u, 0x7Fu, 0x6Fu, 0x77u, 0x7Cu, 0x1Cu, 0x58u
};

/* Display 7-seg dos 12 intervalos: -, 8., 6., 5., 4., 3., 0, 3, 4, 5, 6, 8 (bit 7 = abaixo) */
static const u8 INTERVAL_DISPLAY_SEG[12] = {
    0x40u, 0xFFu, 0xFDu, 0xEDu, 0xE6u, 0xCFu, 0x3Fu, 0x4Fu, 0x66u, 0x6Du, 0x7Du, 0x7Fu
};

/* Semitons relativos à tônica para cada escala (índice 12 = Cromático fixo, fora da tabela). */
static const struct scale_def SCALES[12] = {
    { 7u, { 0u, 2u, 4u, 5u, 7u, 9u, 11u } }, /* 0 (1): Maior */
    { 7u, { 0u, 2u, 3u, 5u, 7u, 8u, 10u } }, /* 1 (2): Menor Natural */
    { 7u, { 0u, 2u, 3u, 5u, 7u, 8u, 11u } }, /* 2 (3): Menor Harmônica */
    { 7u, { 0u, 2u, 3u, 5u, 7u, 9u, 11u } }, /* 3 (4): Menor Melódica */
    { 7u, { 0u, 2u, 3u, 5u, 7u, 9u, 10u } }, /* 4 (5): Dórico */
    { 7u, { 0u, 2u, 4u, 5u, 7u, 9u, 10u } }, /* 5 (6): Mixolídio */
    { 7u, { 0u, 1u, 3u, 5u, 7u, 8u, 10u } }, /* 6 (7): Frígio */
    { 7u, { 0u, 2u, 4u, 6u, 7u, 9u, 11u } }, /* 7 (8): Lídio */
    { 7u, { 0u, 1u, 4u, 5u, 7u, 8u, 10u } }, /* 8 (9): Frígio Dominante */
    { 5u, { 0u, 2u, 4u, 7u, 9u, 0u,  0u } }, /* 9 (A): Pentatônica Maior */
    { 5u, { 0u, 3u, 5u, 7u, 10u, 0u, 0u } }, /* 10 (b): Pentatônica Menor */
    { 6u, { 0u, 3u, 5u, 6u, 7u, 10u, 0u } }, /* 11 (u): Blues Menor */
};

/* Razões de pitch 2^(s/12) em Q16 para deslocamentos de -12 até +24 semitons. */
static const u32 SEMITONE_RATIO_Q16[37] = {
    32768u, 34716u, 36781u, 38968u, 41285u, 43740u, 46341u, 49097u, 52016u, 55109u, 58386u, 61858u,
    65536u,
    69433u, 73562u, 77936u, 82570u, 87480u, 92682u, 98193u, 104032u, 110218u, 116772u, 123715u, 131072u,
    138866u, 147123u, 155872u, 165140u, 174960u, 185364u, 196386u, 208064u, 220436u, 233544u, 247431u, 262144u
};

/* Fronteiras entre semitons (em período Q4 @ 11,025 kHz) para mapear MIDI 36..90 (C2..F#6) sem log2. */
static const u16 MIDI_MIDPOINT_PERIOD_Q4[54] = {
    2619u, 2472u, 2333u, 2202u, 2079u, 1962u, 1852u, 1748u, 1650u, 1557u, 1470u, 1387u,
    1309u, 1236u, 1167u, 1101u, 1039u,  981u,  926u,  874u,  825u,  779u,  735u,  694u,
     655u,  618u,  583u,  551u,  520u,  490u,  463u,  437u,  412u,  389u,  367u,  347u,
     327u,  309u,  292u,  275u,  260u,  245u,  231u,  218u,  206u,  195u,  184u,  173u,
     164u,  154u,  146u,  138u,  130u,  123u
};

/* ------------------------------------------------------------------ utilitários DSP e teoria musical */

/* Janela smoothstep/Hann complementar [0 .. 4096]: w(p) + w(p + 32768) == 4096. */
static inline s32 hann_window_q12(u16 phase_16)
{
    u32 mirrored = (phase_16 < 32768u) ? phase_16 : (65535u - phase_16);
    u32 norm = mirrored >> 3;
    u32 norm_sq = (norm * norm) >> 12;
    return (s32)((norm_sq * (12288u - 2u * norm)) >> 12);
}

/* Leitura circular em s16 com interpolação linear fracionária em Q4 (1/16 de amostra). */
static inline s32 read_delay_s16_q4(const s16 *buf, u32 mask, u32 write_idx, u32 delay_q4)
{
    u32 idx0 = (write_idx - 1u - (delay_q4 >> 4)) & mask;
    u32 idx1 = (idx0 - 1u) & mask;
    s32 frac = (s32)(delay_q4 & 15u);
    s32 sample0 = buf[idx0];
    return sample0 + (((buf[idx1] - sample0) * frac) >> 4);
}

/* Converte leitura analógica (0..1023) em índice discreto (0..num_steps-1) com histerese
 * de +-10 passos ADC para evitar oscilações quando o knob fica na borda entre duas opções. */
static u32 quantize_knob_with_hyst(u32 adc_val, u32 num_steps, u32 prev_step)
{
    u32 candidate = (adc_val * num_steps) >> 10;
    u32 center, half_width;
    if (candidate >= num_steps) candidate = num_steps - 1u;
    if (candidate == prev_step) return prev_step;
    center = ((prev_step * 2u + 1u) * 512u) / num_steps;
    half_width = 512u / num_steps;
    if ((adc_val > center + half_width + 10u)
        || (center > half_width + 10u && adc_val < center - half_width - 10u))
        return candidate;
    return prev_step;
}

/* Busca binária na tabela decrescente MIDI_MIDPOINT_PERIOD_Q4 para obter a nota MIDI 36..90. */
static u8 period_q4_to_midi_note(u32 period_q4)
{
    u32 lo = 0u, hi = 53u;
    if (period_q4 > MIDI_MIDPOINT_PERIOD_Q4[0]) return 36u;
    if (period_q4 <= MIDI_MIDPOINT_PERIOD_Q4[53]) return 90u;
    while (lo < hi) {
        u32 mid = (lo + hi + 1u) >> 1;
        if (period_q4 <= MIDI_MIDPOINT_PERIOD_Q4[mid]) lo = mid;
        else hi = mid - 1u;
    }
    return (u8)(37u + lo);
}

/* Filtro mediana de 3 leituras: descarta saltos isolados de oitava do detector YIN. */
static u8 median_of_three_u8(u8 a, u8 b, u8 c)
{
    if (a > b) { u8 tmp = a; a = b; b = tmp; }
    if (b > c) { u8 tmp = b; b = c; c = tmp; }
    if (a > b) b = a;
    return b;
}

/* Calcula a razão de pitch em Q16 (65536 = uníssono) para a voz solicitada. */
static u32 compute_harmony_ratio_q16(u8 interval_idx, u8 midi_note, u8 key_idx, u8 scale_idx, u32 voice_id)
{
    /* Deslocamentos fixos usados no modo Cromático (escala 12) */
    static const signed char CHROMATIC_SEMITONES[12] = { 0, -12, -8, -7, -5, -4, 0, 4, 5, 7, 9, 12 };
    /* Passos em graus da escala para escalas de 7 notas (heptatônicas) */
    static const signed char DEGREE_STEP_7[12]       = { 0, 0, -5, -4, -3, -2, 0, 2, 3, 4, 5, 0 };
    /* Passos em graus da escala para escalas de 5 notas (pentatônicas / Blues) */
    static const signed char DEGREE_STEP_5[12]       = { 0, 0, -4, -3, -2, -1, 0, 1, 2, 3, 4, 0 };

    if (interval_idx == 0u)  return 0u;
    if (interval_idx == 1u)  return 32768u;                             /* -1 oitava */
    if (interval_idx == 6u)  return voice_id ? 65008u : 66068u;         /* Detune -14 / +14 cents */
    if (interval_idx == 11u) return 131072u;                            /* +1 oitava */

    if (scale_idx >= 12u)
        return SEMITONE_RATIO_Q16[12 + CHROMATIC_SEMITONES[interval_idx]];

    {
        /* Na Blues Menor (11), harmoniza sobre os 5 tons estáveis da pentatônica menor (10) */
        const struct scale_def *scale = (scale_idx == 11u) ? &SCALES[10] : &SCALES[scale_idx];
        s32 scale_len = (s32)scale->num_notes;
        s32 rel_semitone = ((s32)midi_note - (s32)key_idx) % 12;
        s32 nearest_degree = 0, min_dist = 99;
        s32 i, deg_step, target_degree, octave_offset = 0, shift_semitones;
        if (rel_semitone < 0) rel_semitone += 12;

        if (scale_idx == 11u && rel_semitone == 6) {
            /* Blue note (b5 = 6) resolve para a 4ª (grau 2) subindo ou 5ª (grau 3) descendo */
            nearest_degree = (interval_idx >= 7u) ? 2 : 3;
        } else {
            for (i = 0; i < scale_len; i++) {
                s32 dist = (s32)scale->semitones[i] - rel_semitone;
                if (dist < 0) dist = -dist;
                if (dist > 6) dist = 12 - dist;
                if (dist < min_dist) { min_dist = dist; nearest_degree = i; }
            }
        }

        deg_step = (scale_len == 7) ? DEGREE_STEP_7[interval_idx] : DEGREE_STEP_5[interval_idx];
        target_degree = nearest_degree + deg_step;
        while (target_degree >= scale_len) { target_degree -= scale_len; octave_offset++; }
        while (target_degree < 0)          { target_degree += scale_len; octave_offset--; }

        shift_semitones = clamp_s(octave_offset * 12 + (s32)scale->semitones[target_degree] - rel_semitone, 12);
        return SEMITONE_RATIO_Q16[12 + shift_semitones];
    }
}

/* Executa 1/4 do cálculo YIN L1-CMNDF por bloco de áudio para distribuir o custo de CPU. */
static void pitch_tracker_run_slice(struct harmonist_state *st, struct harmonist_ram_a *mem)
{
    u32 lag_start, lag_end, lag, sample_k, anchor;

    /* Na fatia 0 trava o ponteiro atual para que as 4 fatias analisem a mesma janela de sinal */
    if (st->tracker_slice_phase == 0u)
        st->tracker_anchor_idx = (st->tracker_write_idx - 1u) & TRACKER_BUF_MASK;
    anchor = st->tracker_anchor_idx;

    switch (st->tracker_slice_phase) {
    case 0u: lag_start = TRACKER_MIN_LAG; lag_end = 44u;             break;
    case 1u: lag_start = 45u;             lag_end = 81u;             break;
    case 2u: lag_start = 82u;             lag_end = 118u;            break;
    default: lag_start = 119u;            lag_end = TRACKER_MAX_LAG; break;
    }

    for (lag = lag_start; lag <= lag_end; lag++) {
        u32 abs_diff_sum = 0u;
        for (sample_k = 0u; sample_k < 64u; sample_k++) {
            s32 sample_a = mem->tracker_buf[(anchor - 2u * sample_k) & TRACKER_BUF_MASK];
            s32 sample_b = mem->tracker_buf[(anchor - 2u * sample_k - lag) & TRACKER_BUF_MASK];
            s32 diff = sample_a - sample_b;
            abs_diff_sum += (u32)(diff < 0 ? -diff : diff);
        }
        mem->lag_diff[lag] = abs_diff_sum;
    }

    /* Ao concluir a fatia 3, se houver nível suficiente, escolhe o melhor período e refina */
    if (st->tracker_slice_phase == 3u && st->tracker_energy_env > 180) {
        u32 running_sum = 0u, selected_lag = 0u;
        u32 best_global_lag = 0u, best_global_num = 0xFFFFFFFFu, best_global_den = 1u;

        for (lag = TRACKER_MIN_LAG; lag < TRACKER_MAX_LAG; lag++) {
            u32 diff_val = mem->lag_diff[lag];
            running_sum += diff_val;
            if (lag > TRACKER_MIN_LAG && running_sum > 0u) {
                /* Comparação cruzada em 64 bits: evita divisão 64-bit inexistente no bare-metal.
                 * 56/256 ~= 0,22 (limiar estrito); 90/256 ~= 0,35 (fallback mínimo global). */
                unsigned long long scaled_diff = (unsigned long long)diff_val * (u32)(lag << 8);
                unsigned long long strict_limit = (unsigned long long)running_sum * 56u;
                if (diff_val <= mem->lag_diff[lag - 1u] && diff_val < mem->lag_diff[lag + 1u]) {
                    if (scaled_diff < strict_limit) { selected_lag = lag; break; }
                    if (scaled_diff < (unsigned long long)running_sum * 90u) {
                        if ((unsigned long long)diff_val * lag * best_global_den
                            < (unsigned long long)best_global_num * running_sum) {
                            best_global_lag = lag;
                            best_global_num = diff_val * lag;
                            best_global_den = running_sum;
                        }
                    }
                }
            }
        }
        if (selected_lag == 0u) selected_lag = best_global_lag;

        /* Interpolação parabólica de 3 pontos -> precisão de 1/16 de amostra (Q4) */
        if (selected_lag > TRACKER_MIN_LAG && selected_lag < TRACKER_MAX_LAG) {
            s32 prev_diff = (s32)mem->lag_diff[selected_lag - 1u];
            s32 cur_diff  = (s32)mem->lag_diff[selected_lag];
            s32 next_diff = (s32)mem->lag_diff[selected_lag + 1u];
            s32 curvature = prev_diff - 2 * cur_diff + next_diff;
            s32 offset_q4 = 0;
            if (curvature > 0)
                offset_q4 = clamp_s(((prev_diff - next_diff) * 8) / curvature, 8);
            {
                u32 refined_period_q4 = (u32)((s32)(selected_lag << 4) + offset_q4);
                u8 raw_midi = period_q4_to_midi_note(refined_period_q4);
                st->midi_median_buf[st->midi_median_idx] = raw_midi;
                st->midi_median_idx = (u8)((st->midi_median_idx + 1u) % 3u);
                st->detected_midi_note = median_of_three_u8(
                    st->midi_median_buf[0], st->midi_median_buf[1], st->midi_median_buf[2]);
            }
        }
    }
    st->tracker_slice_phase = (u8)((st->tracker_slice_phase + 1u) & 3u);
}

/* Atualiza as cores dos 4 anéis RGB conforme bypass/vozes/S-Bend. */
static void harmonist_update_rings(struct fx_ctx *ctx, const struct harmonist_state *st)
{
    /* Anel A: verde esmeralda */
    ctx->rgb[0][0] = 8u; ctx->rgb[0][1] = 56u; ctx->rgb[0][2] = 18u;
    /* Anel B: verde-água se a Voz 1 estiver ligada e com intervalo diferente de Off */
    if (st->voice1_enabled && st->voice1_interval != 0u) {
        ctx->rgb[1][0] = 0u; ctx->rgb[1][1] = 48u; ctx->rgb[1][2] = 36u;
    } else {
        ctx->rgb[1][0] = 0u; ctx->rgb[1][1] = 0u;  ctx->rgb[1][2] = 0u;
    }
    /* Anel C: azul se a Voz 2 estiver ligada e com intervalo diferente de Off */
    if (st->voice2_enabled && st->voice2_interval != 0u) {
        ctx->rgb[2][0] = 8u; ctx->rgb[2][1] = 20u; ctx->rgb[2][2] = 64u;
    } else {
        ctx->rgb[2][0] = 0u; ctx->rgb[2][1] = 0u;  ctx->rgb[2][2] = 0u;
    }
    /* Anel D: vermelho-laranja quando S-Bend (+1 oitava) está ativo */
    if (st->sbend_enabled) {
        ctx->rgb[3][0] = 64u; ctx->rgb[3][1] = 14u; ctx->rgb[3][2] = 4u;
    } else {
        ctx->rgb[3][0] = 0u;  ctx->rgb[3][1] = 0u;  ctx->rgb[3][2] = 0u;
    }
}

/* ------------------------------------------------------------------ callbacks do banco */

void harmonist_init(struct fx_ctx *ctx)
{
    struct harmonist_state *st = (struct harmonist_state *)ctx->state;
    fx_zero(ctx->ram_a, sizeof(struct harmonist_ram_a));

    st->dry_gain_q20             = 4096 << 8;
    st->sbend_ratio_q16          = 65536u;
    st->sbend_step_q16           = 320u;
    st->tone_coeff_q15           = 20000;
    st->voice_ratio_cur_q16[0]   = 65536;
    st->voice_ratio_target_q16[0]= 65536;
    st->voice_ratio_cur_q16[1]   = 65536;
    st->voice_ratio_target_q16[1]= 65536;
    st->detected_midi_note       = 60u;         /* Dó central (C4) até a primeira nota */
    st->midi_median_buf[0]       = 60u;
    st->midi_median_buf[1]       = 60u;
    st->midi_median_buf[2]       = 60u;
    st->voice1_enabled           = 1u;
    st->voice2_enabled           = 1u;

    harmonist_update_rings(ctx, st);
}

void harmonist_on_tap(struct fx_ctx *ctx, u32 button)
{
    struct harmonist_state *st = (struct harmonist_state *)ctx->state;
    switch (button) {
    case FX_BTN_A:
        ctx->bypassed ^= 1u;
        break;
    case FX_BTN_B:
        if (!ctx->bypassed) {
            st->voice1_enabled ^= 1u;
            if (st->voice1_enabled && st->voice1_interval == 0u) {
                ctx->popup_seg = INTERVAL_DISPLAY_SEG[0];   /* avisa '-' se o knob estiver em Off */
                ctx->popup_t = 900u;
            }
            harmonist_update_rings(ctx, st);
        }
        break;
    case FX_BTN_C:
        if (!ctx->bypassed) {
            st->voice2_enabled ^= 1u;
            if (st->voice2_enabled && st->voice2_interval == 0u) {
                ctx->popup_seg = INTERVAL_DISPLAY_SEG[0];
                ctx->popup_t = 900u;
            }
            harmonist_update_rings(ctx, st);
        }
        break;
    case FX_BTN_D:
        if (!ctx->bypassed) {
            st->sbend_enabled ^= 1u;
            harmonist_update_rings(ctx, st);
        }
        break;
    default:
        break;
    }
}

void harmonist_on_hold(struct fx_ctx *ctx, u32 button)
{
    struct harmonist_state *st = (struct harmonist_state *)ctx->state;
    if (button == FX_BTN_D) {
        st->sbend_enabled ^= 1u;
        harmonist_update_rings(ctx, st);
    }
}

void harmonist_control(struct fx_ctx *ctx)
{
    struct harmonist_state *st = (struct harmonist_state *)ctx->state;
    u32 gain_q12   = fx_knob_q12(ctx, KNOB_GAIN);
    u32 tone_raw   = ctx->knob[KNOB_TREBLE];
    u32 glide_raw  = ctx->knob[KNOB_NOISE_GATE];

    u8 next_key   = (u8)quantize_knob_with_hyst(ctx->knob[KNOB_TYPE],      12u, st->key_index);
    u8 next_scale = (u8)quantize_knob_with_hyst(ctx->knob[KNOB_MOD_FX],    13u, st->scale_index);
    u8 next_v1    = (u8)quantize_knob_with_hyst(ctx->knob[KNOB_DLY_TIME],  12u, st->voice1_interval);
    u8 next_v2    = (u8)quantize_knob_with_hyst(ctx->knob[KNOB_RVB_DECAY], 12u, st->voice2_interval);

    /* Exibe o código correspondente no display de 7 segmentos (~1,3 s) ao trocar qualquer seletor */
    if (st->controls_initialized) {
        if (next_key != st->key_index)           { ctx->popup_seg = KEY_DISPLAY_SEG[next_key];   ctx->popup_t = 900u; }
        else if (next_scale != st->scale_index)  { ctx->popup_seg = SCALE_DISPLAY_SEG[next_scale]; ctx->popup_t = 900u; }
        else if (next_v1 != st->voice1_interval) { ctx->popup_seg = INTERVAL_DISPLAY_SEG[next_v1]; ctx->popup_t = 900u; }
        else if (next_v2 != st->voice2_interval) { ctx->popup_seg = INTERVAL_DISPLAY_SEG[next_v2]; ctx->popup_t = 900u; }
    } else {
        st->controls_initialized = 1u;
    }
    st->key_index       = next_key;
    st->scale_index     = next_scale;
    st->voice1_interval = next_v1;
    st->voice2_interval = next_v2;

    st->target_dry_q12    = (gain_q12 < 2048u) ? (s32)(gain_q12 << 1) : 4096;
    st->target_voice1_q12 = (st->voice1_enabled && st->voice1_interval != 0u)
                          ? (s32)fx_knob_q12(ctx, KNOB_DLY_MIX) : 0;
    st->target_voice2_q12 = (st->voice2_enabled && st->voice2_interval != 0u)
                          ? (s32)fx_knob_q12(ctx, KNOB_RVB_MIX) : 0;
    st->tone_coeff_q15    = 5000 + (s32)(((tone_raw * tone_raw) >> 10) * 26000u >> 10);
    st->stereo_spread_q12 = (s32)fx_knob_q12(ctx, KNOB_MOD_SPEED);
    st->sbend_step_q16    = 65536u / (1760u + ((glide_raw * glide_raw) >> 10) * 60u);
    harmonist_update_rings(ctx, st);

    /* Modo pitch-glide standalone (+1 oct) caso S-Bend seja ligado sem nenhuma voz ativa */
    if (st->sbend_enabled
        && (!st->voice1_enabled || st->voice1_interval == 0u)
        && (!st->voice2_enabled || st->voice2_interval == 0u)) {
        st->voice_ratio_target_q16[0] = (s32)st->sbend_ratio_q16;
        st->target_voice1_q12 = 4096;
    } else {
        u32 base_ratio0 = compute_harmony_ratio_q16(
            st->voice1_interval, st->detected_midi_note, st->key_index, st->scale_index, 0u);
        u32 base_ratio1 = compute_harmony_ratio_q16(
            st->voice2_interval, st->detected_midi_note, st->key_index, st->scale_index, 1u);

        if (base_ratio0) {
            u32 bent0 = (u32)(((unsigned long long)base_ratio0 * st->sbend_ratio_q16) >> 16);
            st->voice_ratio_target_q16[0] = (s32)(bent0 > 262144u ? 262144u : bent0);
        }
        if (base_ratio1) {
            u32 bent1 = (u32)(((unsigned long long)base_ratio1 * st->sbend_ratio_q16) >> 16);
            st->voice_ratio_target_q16[1] = (s32)(bent1 > 262144u ? 262144u : bent1);
        }
    }

    /* Telemetria exportada para o 4_READ_REPORT.bat */
    ctx->dbg[0] = (u32)st->detected_midi_note | ((u32)st->sbend_enabled << 8);
    ctx->dbg[1] = (u32)st->key_index
                | ((u32)st->scale_index << 8)
                | ((u32)st->voice1_interval << 16)
                | ((u32)st->voice2_interval << 24);
    ctx->dbg[2] = (u32)st->voice_ratio_cur_q16[0];
    ctx->dbg[3] = (u32)st->voice_ratio_cur_q16[1];
}

void harmonist_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames)
{
    struct harmonist_state *st = (struct harmonist_state *)ctx->state;
    struct harmonist_ram_a *mem = (struct harmonist_ram_a *)ctx->ram_a;
    u32 frame_idx, voice_idx;

    /* crossfeed_q12: 4096 em dual-mono -> 1436 (~35%) no máximo para não perder voz em mono */
    s32 crossfeed_q12 = 4096 - ((st->stereo_spread_q12 * 2660) >> 12);
    s32 level_norm_q12 = 4096 - (((4096 - st->stereo_spread_q12) * 1024) >> 12);

    for (frame_idx = 0u; frame_idx < num_frames; frame_idx++) {
        s32 input_sample = left_buf[frame_idx];
        s32 abs_input = input_sample < 0 ? -input_sample : input_sample;
        s32 voice_out[2] = { 0, 0 };

        /* --- 1. Rampa suave do S-Bend (1,0x <-> 2,0x) --- */
        if (st->sbend_enabled) {
            u32 next_ratio = st->sbend_ratio_q16 + st->sbend_step_q16;
            st->sbend_ratio_q16 = (next_ratio > 131072u) ? 131072u : next_ratio;
        } else if (st->sbend_ratio_q16 > 65536u) {
            u32 step = st->sbend_step_q16;
            st->sbend_ratio_q16 = (st->sbend_ratio_q16 - 65536u > step)
                                ? (st->sbend_ratio_q16 - step) : 65536u;
        }

        /* --- 2. Filtra fundamental (~850 Hz) e decima 4x para o detector YIN (11,025 kHz) --- */
        st->tracker_lp_stage1 += mq15(input_sample - st->tracker_lp_stage1, 3800);
        st->tracker_lp_stage2 += mq15(st->tracker_lp_stage1 - st->tracker_lp_stage2, 3800);
        st->tracker_energy_env += (abs_input - st->tracker_energy_env) >> 9;
        if ((++st->decimate_counter & 3u) == 0u) {
            mem->tracker_buf[st->tracker_write_idx] = (s16)clamp_s(st->tracker_lp_stage2, 32767);
            st->tracker_write_idx = (st->tracker_write_idx + 1u) & TRACKER_BUF_MASK;
        }

        /* --- 3. Grava áudio em taxa cheia (44,1 kHz) no buffer dos pitch-shifters --- */
        mem->pitch_buf[st->pitch_write_idx] = (s16)clamp_s(input_sample, 32767);
        st->pitch_write_idx = (st->pitch_write_idx + 1u) & PITCH_BUF_MASK;

        st->dry_gain_q20    += ((st->target_dry_q12    << 8) - st->dry_gain_q20)    >> 7;
        st->voice1_gain_q20 += ((st->target_voice1_q12 << 8) - st->voice1_gain_q20) >> 7;
        st->voice2_gain_q20 += ((st->target_voice2_q12 << 8) - st->voice2_gain_q20) >> 7;

        /* --- 4. Pitch-shifter dual-head acoplado em 27 bits para cada voz ativa --- */
        for (voice_idx = 0u; voice_idx < 2u; voice_idx++) {
            s32 voice_gain = voice_idx ? (st->voice2_gain_q20 >> 8) : (st->voice1_gain_q20 >> 8);
            s32 phase_delta, win0, win1, head0, head1, shifted;
            u32 delay_phase0, delay_phase1;

            if (voice_gain <= 4) continue;

            st->voice_ratio_cur_q16[voice_idx] +=
                (st->voice_ratio_target_q16[voice_idx] - st->voice_ratio_cur_q16[voice_idx]) >> 8;

            /* phase_delta = 1,0 - razão: positivo atrasa (pitch abaixo), negativo avança (pitch acima) */
            phase_delta = 65536 - st->voice_ratio_cur_q16[voice_idx];
            st->grain_phase_q16[voice_idx] =
                (st->grain_phase_q16[voice_idx] + (u32)phase_delta) & GRAIN_WINDOW_MASK;

            delay_phase0 = st->grain_phase_q16[voice_idx];
            delay_phase1 = (delay_phase0 + GRAIN_HALF_WINDOW) & GRAIN_WINDOW_MASK;
            win0 = hann_window_q12((u16)(delay_phase0 >> 11));
            win1 = 4096 - win0;

            head0 = read_delay_s16_q4(mem->pitch_buf, PITCH_BUF_MASK, st->pitch_write_idx,
                                      (32u << 4) + (delay_phase0 >> 12));
            head1 = read_delay_s16_q4(mem->pitch_buf, PITCH_BUF_MASK, st->pitch_write_idx,
                                      (32u << 4) + (delay_phase1 >> 12));

            shifted = mq12(head0, win0) + mq12(head1, win1);
            st->voice_tone_lp[voice_idx] += mq15(shifted - st->voice_tone_lp[voice_idx], st->tone_coeff_q15);
            voice_out[voice_idx] = mq12(st->voice_tone_lp[voice_idx], voice_gain);
        }

        /* --- 5. Mixagem estéreo balanceada com o sinal seco --- */
        {
            s32 dry_out = mq12(input_sample, st->dry_gain_q20 >> 8);
            s32 wet_l = mq12(voice_out[0] + mq12(voice_out[1], crossfeed_q12), level_norm_q12);
            s32 wet_r = mq12(voice_out[1] + mq12(voice_out[0], crossfeed_q12), level_norm_q12);
            left_buf[frame_idx]  = dry_out + wet_l;
            right_buf[frame_idx] = dry_out + wet_r;
        }
    }

    /* Avança 1/4 da varredura de pitch YIN ao final do bloco */
    pitch_tracker_run_slice(st, mem);
}
