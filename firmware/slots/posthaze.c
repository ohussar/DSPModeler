/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 tankg-fx-base contributors
 *
 * posthaze.c — Motor DSP do efeito Ambient Ensemble (Banco 1 'P')
 *
 * Arquitetura de processamento:
 *   1. Entrada 44,1 kHz -> decimação 2x (filtro passa-baixa anti-aliasing + corte DC) -> 22,05 kHz.
 *      Cada bloco de 64 frames (44,1 kHz) equivale a 32 ticks internos do caminho wet (22,05 kHz).
 *   2. Compressor descendente pre-swell (teto fixo 2,2x abaixo do limiar, ~3:1 acima) para nivelar
 *      ataques sem jamais explodir o volume quando a corda para de vibrar.
 *   3. Crescendo (auto-swell) com buffer look-ahead de 46 ms e detector de envelope assimétrico
 *      (decaimento de ~23 ms, maior que meio ciclo da corda Mi grave, evitando redisparos).
 *   4. Gerador de vozes de cordas: pitch-shifter dual-head com janela Hann complementar para
 *      oitava acima (+1 oct) e oitava abaixo (-1 oct), somadas ao uníssono e filtradas por Tone.
 *   5. Drone infinito: grava continuamente o sinal de cordas quando desligado; ao congelar (botão B),
 *      reproduz 4 grãos defasados e levemente desafinados sobre o trecho capturado.
 *   6. Chorus Ensemble de 3 fases (BBD): 3 leituras moduladas a 0°, 120° e 240°
 *      abertas em estéreo L/R.
 *   7. Eco analógico paralelo (até ~1,45 s): delay fracionário modulado com tap secundário 3/4,
 *      filtro passa-baixa no feedback, corte DC e saturação suave (soft_clip).
 *   8. Reverb estéreo nebuloso ("hazy") paralelo: 2 difusores allpass em série alimentando uma
 *      rede FDN Hadamard unitária de 4 linhas com modulação interpolada em Q8 e damping por Tone.
 *   9. Soma do caminho wet, remoção de DC, filtro passa-baixa de reconstrução e upsample 2x linear
 *      de volta para 44,1 kHz somado ao sinal seco (em 44,1 kHz).
 *
 * Convenções de ponto fixo (sem float, sem divisão de 64 bits, sem libc, .data = 00000000):
 *   - Áudio em s32 na escala Q15 (-32767 .. +32767 = fundo de escala 0 dBFS).
 *   - Q4  : 16   = 1,0 (índices fracionários de delay e envelope do compressor).
 *   - Q8  : 256  = 1,0 (estados internos de filtros DC e tempos de delay/modulação FDN).
 *   - Q12 : 4096 = 1,0 (ganhos, janelas Hann, senoides LFO).
 *   - Q15 : 32768 = 1,0 (coeficientes de filtros passa-baixa, feedback do reverb e allpass).
 *   - Q20 : (Q12 << 8) = ganhos suavizados (gliding) para eliminar estalos ao girar knobs.
 *   - Q24 : (Q12 << 12) = rampa de alta resolução do auto-swell (Crescendo).
 *
 * Uso de memória (exclusiva do banco ativo):
 *   - ctx->state : struct posthaze_state (bem abaixo de FX_STATE_SIZE = 2 KiB, zerada antes de init).
 *   - ctx->ram_a : struct posthaze_ram_a (~105,8 KiB de 160 KiB disponíveis).
 *   - ctx->ram_b : buffer circular do Drone em s16 (128 KiB de 192 KiB disponíveis).
 */
#include "posthaze.h"

/* ------------------------------------------------------------------ dimensões dos buffers (22,05 kHz) */
#define DRONE_BUF_LEN       65536u                      /* ~2,97 s de memória para o Drone (s16) */
#define DRONE_BUF_MASK      (DRONE_BUF_LEN - 1u)
#define ECHO_BUF_LEN        32768u                      /* ~1,48 s de eco analógico (s16) */
#define ECHO_BUF_MASK       (ECHO_BUF_LEN - 1u)
#define PITCH_BUF_LEN       4096u                       /* buffer do pitch-shifter +/-1 oct (s16) */
#define PITCH_BUF_MASK      (PITCH_BUF_LEN - 1u)
#define ENSEMBLE_BUF_LEN    512u                        /* ~23 ms para o chorus de 3 fases (s16) */
#define ENSEMBLE_BUF_MASK   (ENSEMBLE_BUF_LEN - 1u)
#define LOOKAHEAD_BUF_LEN   1024u                       /* ~46 ms de look-ahead do Crescendo (s16) */
#define LOOKAHEAD_BUF_MASK  (LOOKAHEAD_BUF_LEN - 1u)

/* Comprimentos primos (em amostras @ 22,05 kHz) para difusão suave e sem ressonâncias metálicas */
#define ALLPASS0_LEN        173u                        /* ~7,8 ms */
#define ALLPASS1_LEN        337u                        /* ~15,3 ms */
#define FDN0_BASE_LEN       1187u                       /* ~53,8 ms (linha modulada) */
#define FDN1_BASE_LEN       1493u                       /* ~67,7 ms */
#define FDN2_BASE_LEN       1789u                       /* ~81,1 ms (linha modulada) */
#define FDN3_BASE_LEN       2137u                       /* ~96,9 ms */
#define FDN_MOD_PAD         64u                         /* folga para excursão do LFO sem invadir memória */
#define FDN0_TOTAL_LEN      (FDN0_BASE_LEN + FDN_MOD_PAD)
#define FDN2_TOTAL_LEN      (FDN2_BASE_LEN + FDN_MOD_PAD)

#define DRONE_NUM_GRAINS    4u                          /* grãos sobrepostos na textura congelada */

/* ------------------------------------------------------------------ estruturas de memória */

/* Buffers grandes alocados em ctx->ram_a (160 KiB disponíveis). */
struct posthaze_ram_a {
    s16 echo_buf[ECHO_BUF_LEN];
    s16 pitch_buf[PITCH_BUF_LEN];
    s16 ensemble_buf[ENSEMBLE_BUF_LEN];
    s16 lookahead_buf[LOOKAHEAD_BUF_LEN];
    s32 allpass0_buf[ALLPASS0_LEN];
    s32 allpass1_buf[ALLPASS1_LEN];
    s32 fdn0_buf[FDN0_TOTAL_LEN];
    s32 fdn1_buf[FDN1_BASE_LEN];
    s32 fdn2_buf[FDN2_TOTAL_LEN];
    s32 fdn3_buf[FDN3_BASE_LEN];
};

/* Um grão individual do Drone infinito. */
struct drone_grain {
    u32 offset_q12;     /* posição relativa dentro da janela congelada (Q12) */
    u32 step_q12;       /* velocidade de leitura (4096 = 1,0x; leve detune entre grãos) */
    u16 window_phase;   /* fase 0..65535 da janela Hann */
    u16 window_step;    /* avanço da fase da janela por tick */
};

/* Todo o estado mutável do efeito (alocado em ctx->state, zerado antes de posthaze_init). */
struct posthaze_state {
    /* Alvos de ganho lidos em posthaze_control() (escala Q12) */
    s32 target_dry_q12;
    s32 target_strings_q12;
    s32 target_drone_q12;
    s32 target_oct_up_q12;
    s32 target_oct_down_q12;
    s32 target_echo_q12;
    s32 target_echo_fb_q12;
    s32 target_reverb_q12;

    /* Ganhos suavizados por tick para evitar zipper noise (escala Q20 = Q12 << 8) */
    s32 dry_gain_q20;
    s32 strings_gain_q20;
    s32 drone_gain_q20;
    s32 echo_gain_q20;
    s32 echo_fb_q20;
    s32 reverb_gain_q20;

    /* Coeficientes globais do reverb e do filtro Tone compartilhado */
    s32 reverb_fb_q15;      /* realimentação das linhas FDN (17000..31400 em Q15) */
    s32 reverb_trim_q12;    /* compensação de nível para caudas muito longas (Q12) */
    s32 tone_coeff_q15;     /* passa-baixa compartilhado: cordas, eco e damping do reverb */

    /* Estágio de entrada: anti-aliasing, bloqueio DC, compressor pre-swell e auto-swell */
    s32 antialias_lp;       /* filtro passa-baixa 44,1 -> 22,05 kHz */
    s32 input_dc_q8;        /* rastreador de offset DC da entrada (Q8) */
    s32 comp_env_q4;        /* envelope de pico do compressor descendente (Q4) */
    s32 comp_gain_q20;      /* ganho atual suavizado do compressor (Q20) */
    s32 comp_target_q12;    /* ganho alvo do compressor (Q12, teto fixo 9011 = ~2,2x) */
    s32 swell_fast_env;     /* envelope rápido assimétrico de detecção de ataque */
    s32 swell_slow_env_q4;  /* média móvel lenta usada como referência do ataque (Q4) */
    s32 swell_makeup_q12;   /* leve reposição de ganho para ataques longos (Q12) */
    u32 swell_gain_q24;     /* envelope multiplicativo do Crescendo (Q24) */
    u32 swell_rate_q24;     /* taxa de subida por tick (0 = Crescendo desligado) */
    u32 swell_duck_ticks;   /* contagem regressiva de duck durante os 46 ms de look-ahead */
    u32 swell_holdoff_ticks;/* tempo refratário que evita redisparo na mesma nota */
    u32 lookahead_write_idx;/* ponteiro circular do buffer look-ahead */
    u8  swell_gate_open;    /* 0 = aguardando nota em silêncio (swell fechado em 0) */

    /* Gerador de cordas: filtro final e fases dos pitch-shifters +/-1 oitava */
    s32 strings_tone_lp;
    u32 pitch_write_idx;
    u16 oct_up_phase;       /* decrementa 32/tick -> leitura a 2,0x (+1 oct) */
    u16 oct_down_phase;     /* incrementa 16/tick -> leitura a 0,5x (-1 oct) */

    /* Drone infinito e flags de ativação dos submódulos (botões A..D) */
    u32 drone_write_idx;
    u32 drone_recorded_samples;
    u32 drone_loop_start;   /* índice absoluto onde inicia a janela congelada */
    u32 drone_loop_len;     /* tamanho da janela congelada (3072..44100 amostras) */
    u32 drone_rejoin_fade;  /* fade-in 0..256 ao voltar a gravar após soltar o Drone */
    s32 drone_fade_q20;     /* crossfade suave do Drone ao ligar/desligar (Q20) */
    u8  drone_enabled;
    u8  wet_only_enabled;
    u8  echo_enabled;
    u8  echo_infinite_enabled;
    u8  strings_enabled;
    struct drone_grain grains[DRONE_NUM_GRAINS];

    /* Chorus ensemble de 3 fases (BBD) */
    u32 ensemble_write_idx;
    u32 lfo_slow_phase;     /* LFO lento de varredura larga */
    u32 lfo_fast_phase;     /* LFO rápido de brilho/vibrato */
    u32 lfo_slow_step;
    u32 lfo_fast_step;
    s32 ensemble_depth_q4;  /* profundidade de modulação em dezesseis avos de amostra */

    /* Eco analógico paralelo */
    u32 echo_write_idx;
    u32 echo_target_len_q8; /* tempo alvo do delay em amostras Q8 */
    u32 echo_cur_len_q8;    /* tempo atual suavizado (transição pitch-bend ao girar knob) */
    s32 echo_damp_lp;
    s32 echo_dc_q8;

    /* Reverb estéreo FDN Hadamard de 4 linhas */
    u32 allpass_idx[2];
    u32 fdn_idx[4];
    u32 reverb_lfo_phase;
    s32 reverb_hp_q8;       /* passa-alta na entrada do reverb para evitar embolar graves */
    s32 fdn_damp_lp[4];     /* filtro de amortecimento de agudos em cada linha FDN */

    /* Estágio de saída wet (bloqueio DC, filtro de reconstrução e upsample 2x) */
    s32 output_dc_l_q8;
    s32 output_dc_r_q8;
    s32 output_lp_l;
    s32 output_lp_r;
    s32 upsample_prev_l;
    s32 upsample_prev_r;
};

/* Verificações em tempo de compilação: garantem que nada excede a RAM reservada */
typedef char posthaze_ram_a_fits[(sizeof(struct posthaze_ram_a) <= FX_RAM_A_SIZE) ? 1 : -1];
typedef char posthaze_ram_a_decl_ok[(sizeof(struct posthaze_ram_a) <= POSTHAZE_RAM_A_BYTES) ? 1 : -1];
typedef char posthaze_ram_b_fits[(DRONE_BUF_LEN * sizeof(s16) <= FX_RAM_B_SIZE) ? 1 : -1];
typedef char posthaze_ram_b_decl_ok[(DRONE_BUF_LEN * sizeof(s16) <= POSTHAZE_RAM_B_BYTES) ? 1 : -1];
typedef char posthaze_state_fits[(sizeof(struct posthaze_state) <= FX_STATE_SIZE) ? 1 : -1];

/* ------------------------------------------------------------------ utilitários DSP inline */

/* Aproxima smoothed_q20 de (target_q12 << 8) via filtro de 1ª ordem (shift 7). */
#define GLIDE_Q8(smoothed_q20, target_q12) \
    ((smoothed_q20) += (((target_q12) << 8) - (smoothed_q20)) >> 7)

/* Senoide bipolar suave [-4096 .. +4096] por aproximação parabólica (sem tabela/float). */
static inline s32 sin_q12(u32 phase)
{
    u32 sector = phase >> 19;                                   /* 0..8191 */
    s32 triangle = (sector < 4096u) ? ((s32)sector - 2048) : (6144 - (s32)sector);
    s32 scaled = triangle << 1;                                 /* -4096..+4096 */
    s32 abs_scaled = scaled < 0 ? -scaled : scaled;
    return (scaled * (8192 - abs_scaled)) >> 12;
}

/* Janela smoothstep/Hann complementar [0 .. 4096]: w(p) + w(p + 32768) == 4096. */
static inline s32 hann_q12(u32 phase_16)
{
    u32 mirrored = (phase_16 < 32768u) ? phase_16 : (65535u - phase_16);
    u32 norm = mirrored >> 3;                                   /* 0..4095 */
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

/* Filtro allpass Schroeder (g = 19000/32768 ~= 0,58) usado na difusão do reverb. */
static inline s32 allpass_process(s32 *buf, u32 len, u32 *index_ptr, s32 input)
{
    u32 idx = *index_ptr;
    s32 delayed = buf[idx];
    s32 output = delayed - mq15(input, 19000);
    buf[idx] = clamp_s(input + mq15(output, 19000), 1 << 21);
    if (++idx >= len) idx = 0u;
    *index_ptr = idx;
    return output;
}

/* Atualiza as cores dos 4 anéis RGB conforme o estado atual de cada submódulo. */
static void posthaze_update_rings(struct fx_ctx *ctx, const struct posthaze_state *st)
{
    /* Anel A: azul nebuloso normal ou magenta quando Wet-Only está ativo */
    if (st->wet_only_enabled) {
        ctx->rgb[0][0] = 56u; ctx->rgb[0][1] = 8u;  ctx->rgb[0][2] = 48u;
    } else {
        ctx->rgb[0][0] = 16u; ctx->rgb[0][1] = 36u; ctx->rgb[0][2] = 64u;
    }
    /* Anel B: rosa quente quando o Drone infinito está congelado */
    if (st->drone_enabled) {
        ctx->rgb[1][0] = 64u; ctx->rgb[1][1] = 18u; ctx->rgb[1][2] = 40u;
    } else {
        ctx->rgb[1][0] = 0u;  ctx->rgb[1][1] = 0u;  ctx->rgb[1][2] = 0u;
    }
    /* Anel C: ciano brilhante em feedback infinito, azul quando eco ligado */
    if (st->echo_enabled && st->echo_infinite_enabled) {
        ctx->rgb[2][0] = 20u; ctx->rgb[2][1] = 56u; ctx->rgb[2][2] = 64u;
    } else if (st->echo_enabled) {
        ctx->rgb[2][0] = 6u;  ctx->rgb[2][1] = 20u; ctx->rgb[2][2] = 56u;
    } else {
        ctx->rgb[2][0] = 0u;  ctx->rgb[2][1] = 0u;  ctx->rgb[2][2] = 0u;
    }
    /* Anel D: violeta quando as vozes de cordas estão ligadas */
    if (st->strings_enabled) {
        ctx->rgb[3][0] = 32u; ctx->rgb[3][1] = 14u; ctx->rgb[3][2] = 60u;
    } else {
        ctx->rgb[3][0] = 0u;  ctx->rgb[3][1] = 0u;  ctx->rgb[3][2] = 0u;
    }
}

/* Congela os últimos ~2 s capturados em 4 grãos defasados ou retorna ao modo gravação. */
static void posthaze_toggle_drone(struct fx_ctx *ctx, struct posthaze_state *st)
{
    u32 grain_idx, loop_len, max_offset;
    st->drone_enabled ^= 1u;
    if (st->drone_enabled) {
        loop_len = (st->drone_recorded_samples > 24000u) ? 22050u
                 : (st->drone_recorded_samples > 4096u)  ? (st->drone_recorded_samples - 1024u)
                                                         : 3072u;
        st->drone_loop_len = loop_len;
        st->drone_loop_start = (st->drone_write_idx - loop_len) & DRONE_BUF_MASK;
        max_offset = loop_len - 512u;
        for (grain_idx = 0u; grain_idx < DRONE_NUM_GRAINS; grain_idx++) {
            st->grains[grain_idx].offset_q12   = ((grain_idx * max_offset) / DRONE_NUM_GRAINS) << 12;
            st->grains[grain_idx].step_q12     = 4084u + grain_idx * 8u;  /* leve desafinação orgânica */
            st->grains[grain_idx].window_phase = (u16)(grain_idx * 16384u);
            st->grains[grain_idx].window_step  = (u16)(24u + grain_idx * 2u);
        }
    } else {
        /* Ao descongelar, reentra gravando com fade-in de 256 ticks para evitar clique */
        st->drone_rejoin_fade = 0u;
    }
    posthaze_update_rings(ctx, st);
}

/* ------------------------------------------------------------------ callbacks do banco */

void posthaze_init(struct fx_ctx *ctx)
{
    struct posthaze_state *st = (struct posthaze_state *)ctx->state;

    /* Limpa apenas a faixa efetivamente usada de ram_a e ram_b (evita overrun na troca de banco) */
    fx_zero(ctx->ram_a, sizeof(struct posthaze_ram_a));
    fx_zero(ctx->ram_b, DRONE_BUF_LEN * sizeof(s16));

    st->comp_gain_q20      = 9011 << 8;     /* ~2,2x abaixo do limiar */
    st->comp_target_q12    = 9011;
    st->swell_gain_q24     = 0u;            /* abre em 100% se Crescendo estiver desligado */
    st->swell_makeup_q12   = 4096;
    st->echo_cur_len_q8    = 8000u << 8;    /* ~360 ms inicial */
    st->echo_target_len_q8 = 8000u << 8;
    st->drone_rejoin_fade  = 256u;
    st->reverb_fb_q15      = 26000;
    st->reverb_trim_q12    = 4096;
    st->tone_coeff_q15     = 18000;
    st->lfo_slow_step      = 130000u;
    st->lfo_fast_step      = 1100000u;
    st->ensemble_depth_q4  = 72;
    st->dry_gain_q20       = 4096 << 8;
    st->echo_enabled       = 1u;
    st->strings_enabled    = 1u;

    posthaze_update_rings(ctx, st);
}

void posthaze_on_tap(struct fx_ctx *ctx, u32 button)
{
    struct posthaze_state *st = (struct posthaze_state *)ctx->state;
    switch (button) {
    case FX_BTN_A:
        ctx->bypassed ^= 1u;
        break;
    case FX_BTN_B:
        if (!ctx->bypassed) posthaze_toggle_drone(ctx, st);
        break;
    case FX_BTN_C:
        if (!ctx->bypassed) {
            st->echo_enabled ^= 1u;
            if (!st->echo_enabled) st->echo_infinite_enabled = 0u;
            posthaze_update_rings(ctx, st);
        }
        break;
    case FX_BTN_D:
        if (!ctx->bypassed) {
            st->strings_enabled ^= 1u;
            posthaze_update_rings(ctx, st);
        }
        break;
    default:
        break;
    }
}

void posthaze_on_hold(struct fx_ctx *ctx, u32 button)
{
    struct posthaze_state *st = (struct posthaze_state *)ctx->state;
    switch (button) {
    case FX_BTN_A:
        st->wet_only_enabled ^= 1u;
        break;
    case FX_BTN_B:
        posthaze_toggle_drone(ctx, st);
        return;
    case FX_BTN_C:
        if (st->echo_enabled) {
            st->echo_infinite_enabled ^= 1u;
        } else {
            st->echo_enabled = 1u;
            st->echo_infinite_enabled = 1u;
        }
        break;
    case FX_BTN_D:
        st->strings_enabled ^= 1u;
        break;
    default:
        return;
    }
    posthaze_update_rings(ctx, st);
}

void posthaze_control(struct fx_ctx *ctx)
{
    struct posthaze_state *st = (struct posthaze_state *)ctx->state;
    u32 gain_q12       = fx_knob_q12(ctx, KNOB_GAIN);
    u32 voicing_q12    = fx_knob_q12(ctx, KNOB_TYPE);
    u32 swell_raw      = ctx->knob[KNOB_NOISE_GATE];
    u32 speed_raw      = ctx->knob[KNOB_MOD_SPEED];
    u32 depth_raw      = ctx->knob[KNOB_MOD_FX];
    u32 echo_time_raw  = ctx->knob[KNOB_DLY_TIME];
    u32 rvb_decay_raw  = ctx->knob[KNOB_RVB_DECAY];
    u32 tone_raw       = ctx->knob[KNOB_TREBLE];

    /* Seco: 0 = somente wet, meio..máx. = unidade (4096). Cordas e Drone: 0..2x. */
    st->target_dry_q12     = st->wet_only_enabled ? 0 : ((gain_q12 < 2048u) ? (s32)(gain_q12 << 1) : 4096);
    st->target_strings_q12 = st->strings_enabled ? (s32)(fx_knob_q12(ctx, KNOB_VOLUME) << 1) : 0;
    st->target_drone_q12   = (s32)(fx_knob_q12(ctx, KNOB_BASS) << 1);

    /* Voicing das cordas via TYPE: metade esquerda puxa -1 oct; metade direita puxa +1 oct (shimmer) */
    if (voicing_q12 < 2048u) {
        st->target_oct_down_q12 = 2800 - (s32)((voicing_q12 * 1800u) >> 11);
        st->target_oct_up_q12   = (s32)((voicing_q12 * 900u) >> 11);
    } else {
        u32 upper_half = voicing_q12 - 2048u;
        st->target_oct_down_q12 = 1000 + (s32)((upper_half * 400u) >> 11);
        st->target_oct_up_q12   = 900  + (s32)((upper_half * 2100u) >> 11);
    }

    /* Crescendo (auto-swell): abaixo de 24 desliga (latência zero); acima usa curva quadrática */
    st->swell_rate_q24   = (swell_raw < 24u) ? 0u : (1u << 24) / (660u + ((swell_raw * swell_raw) >> 10) * 48u);
    st->swell_makeup_q12 = (swell_raw < 24u) ? 4096 : (4096 + (s32)(swell_raw * 3u));

    /* Velocidade e profundidade do chorus ensemble de 3 fases */
    st->lfo_slow_step     = 68000u  + ((speed_raw * 204000u) >> 10);
    st->lfo_fast_step     = 876000u + ((speed_raw * 584000u) >> 10);
    st->ensemble_depth_q4 = 16 + (s32)((depth_raw * 124u) >> 10);

    /* Eco analógico paralelo (~70 ms .. 1,45 s); hold no botão C trava feedback em ~92% */
    st->echo_target_len_q8 = (1543u + ((echo_time_raw * 30400u) >> 10)) << 8;
    st->target_echo_q12    = (s32)fx_knob_q12(ctx, KNOB_DLY_MIX);
    st->target_echo_fb_q12 = st->echo_infinite_enabled
                           ? 3768
                           : (s32)((fx_knob_q12(ctx, KNOB_MIDDLE) * 3400u) >> 12);

    /* Reverb estéreo: feedback entre 0,52 e 0,958 com redução progressiva de nível em caudas longas */
    st->reverb_fb_q15    = 17000 + (s32)((rvb_decay_raw * 14400u) >> 10);
    st->reverb_trim_q12  = 4096  - (s32)((rvb_decay_raw * 2400u)  >> 10);
    st->target_reverb_q12 = (s32)fx_knob_q12(ctx, KNOB_RVB_MIX);

    /* Filtro Tone compartilhado (curva quadrática para resposta musical) */
    st->tone_coeff_q15 = 4500 + (s32)(((tone_raw * tone_raw) >> 10) * 25000u >> 10);

    /* Telemetria exportada para o 4_READ_REPORT.bat */
    ctx->dbg[0] = (u32)st->drone_enabled | ((u32)(st->drone_fade_q20 >> 8) << 8);
    ctx->dbg[1] = st->drone_recorded_samples;
    ctx->dbg[2] = st->swell_gain_q24 >> 12;
    ctx->dbg[3] = (u32)(st->comp_gain_q20 >> 8);
}

void posthaze_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames)
{
    struct posthaze_state *st = (struct posthaze_state *)ctx->state;
    struct posthaze_ram_a *mem = (struct posthaze_ram_a *)ctx->ram_a;
    s16 *drone_buf = (s16 *)ctx->ram_b;
    u32 tick, num_ticks = num_frames >> 1;      /* 2 frames @ 44,1 kHz por tick @ 22,05 kHz */

    for (tick = 0u; tick < num_ticks; tick++) {
        s32 dry_sample0 = left_buf[2u * tick];
        s32 dry_sample1 = left_buf[2u * tick + 1u];
        s32 wet_in, abs_in, swelled_in, live_strings, drone_out = 0;
        s32 ensemble_in, ensemble_l, ensemble_r;
        s32 space_in, echo_l, echo_r, reverb_l, reverb_r, wet_l, wet_r;

        /* --- 1. Decimação 44,1 kHz -> 22,05 kHz com anti-aliasing e remoção de DC --- */
        st->antialias_lp += mq15(dry_sample0 - st->antialias_lp, 16700);
        wet_in = st->antialias_lp;
        st->antialias_lp += mq15(dry_sample1 - st->antialias_lp, 16700);
        wet_in = (wet_in + st->antialias_lp) >> 1;
        st->input_dc_q8 += (wet_in * 256 - st->input_dc_q8) >> 10;
        wet_in -= st->input_dc_q8 >> 8;

        /* Suavização dos parâmetros contínuos */
        GLIDE_Q8(st->dry_gain_q20,     st->target_dry_q12);
        GLIDE_Q8(st->strings_gain_q20, st->target_strings_q12);
        GLIDE_Q8(st->drone_gain_q20,   st->target_drone_q12);
        GLIDE_Q8(st->echo_gain_q20,    st->target_echo_q12);
        GLIDE_Q8(st->echo_fb_q20,      st->target_echo_fb_q12);
        GLIDE_Q8(st->reverb_gain_q20,  st->target_reverb_q12);
        GLIDE_Q8(st->drone_fade_q20,   st->drone_enabled ? 4096 : 0);
        st->echo_cur_len_q8 += ((s32)st->echo_target_len_q8 - (s32)st->echo_cur_len_q8) >> 9;

        /* --- 2. Compressor descendente pre-swell + 3. Crescendo (auto-swell) --- */
        abs_in = wet_in < 0 ? -wet_in : wet_in;
        {
            s32 abs_q4 = abs_in << 4;
            s32 compressed_in, delayed_in;

            /* Detector assimétrico: ataque rápido (~1,4 ms) e release lento (~185 ms) */
            if (abs_q4 > st->comp_env_q4) st->comp_env_q4 += (abs_q4 - st->comp_env_q4) >> 5;
            else                          st->comp_env_q4 -= st->comp_env_q4 >> 12;

            /* Recalcula alvo de compressão a cada 4 ticks para economizar divisões */
            if ((tick & 3u) == 0u) {
                u32 env_lin = (u32)(st->comp_env_q4 >> 4);
                st->comp_target_q12 = (env_lin <= 2800u)
                                    ? 9011
                                    : (s32)((9011u * 2800u) / (700u + ((env_lin * 3u) >> 2)));
            }
            st->comp_gain_q20 += ((st->comp_target_q12 << 8) - st->comp_gain_q20) >> 6;
            compressed_in = soft_clip(mq12(wet_in, st->comp_gain_q20 >> 8));

            /* Mantém o buffer look-ahead de 46 ms sempre preenchido */
            delayed_in = mem->lookahead_buf[st->lookahead_write_idx];
            mem->lookahead_buf[st->lookahead_write_idx] = (s16)compressed_in;
            st->lookahead_write_idx = (st->lookahead_write_idx + 1u) & LOOKAHEAD_BUF_MASK;

            /* Envelope assimétrico (decaimento ~23 ms) para não oscilar com a onda da corda */
            if (abs_in > st->swell_fast_env) st->swell_fast_env += (abs_in - st->swell_fast_env) >> 4;
            else                             st->swell_fast_env -= st->swell_fast_env >> 9;
            st->swell_slow_env_q4 += ((st->swell_fast_env << 4) - st->swell_slow_env_q4) >> 11;

            if (st->swell_rate_q24 == 0u) {
                st->swell_gain_q24      = 4096u << 12;
                st->swell_duck_ticks    = 0u;
                st->swell_holdoff_ticks = 0u;
                st->swell_gate_open     = 1u;
                swelled_in              = compressed_in;
            } else {
                if (!st->swell_gate_open) {
                    /* Em silêncio, mantém o swell fechado em 0 para nenhuma palhetada sutil passar direto */
                    st->swell_gain_q24 -= st->swell_gain_q24 >> 7;
                    if (st->swell_gain_q24 < 128u) st->swell_gain_q24 = 0u;
                    if (st->swell_fast_env >= 110) {
                        st->swell_gate_open     = 1u;
                        st->swell_duck_ticks    = LOOKAHEAD_BUF_LEN;
                        st->swell_holdoff_ticks = 1500u;
                    }
                } else if (st->swell_fast_env < 70) {
                    /* Voltou ao silêncio: fecha suavemente e rearma para a próxima nota */
                    st->swell_gate_open     = 0u;
                    st->swell_duck_ticks    = 0u;
                    st->swell_holdoff_ticks = 0u;
                } else {
                    if (st->swell_holdoff_ticks) {
                        st->swell_holdoff_ticks--;
                    } else if (st->swell_fast_env > (st->swell_slow_env_q4 >> 4) + (st->swell_slow_env_q4 >> 5) + 80
                               && st->swell_fast_env > 150) {
                        st->swell_duck_ticks    = LOOKAHEAD_BUF_LEN;
                        st->swell_holdoff_ticks = 1500u;
                    }

                    if (st->swell_duck_ticks) {
                        st->swell_duck_ticks--;
                        st->swell_gain_q24 -= st->swell_gain_q24 >> 6;
                        if (st->swell_gain_q24 < 64u) st->swell_gain_q24 = 0u;
                    } else if (st->swell_gain_q24 < (4096u << 12)) {
                        u32 next_gain = st->swell_gain_q24 + st->swell_rate_q24;
                        st->swell_gain_q24 = (next_gain > (4096u << 12)) ? (4096u << 12) : next_gain;
                    }
                }
                {
                    /* Curva entre linear e quadrática para sensação natural de pedal de volume */
                    s32 g_lin = (s32)(st->swell_gain_q24 >> 12);
                    s32 g_curved = (g_lin + ((g_lin * g_lin) >> 12)) >> 1;
                    swelled_in = soft_clip(mq12(mq12(delayed_in, g_curved), st->swell_makeup_q12));
                }
            }
        }

        /* --- 4. Vozes de cordas: pitch-shifter dual-head (-1 oct / uníssono / +1 oct) --- */
        mem->pitch_buf[st->pitch_write_idx] = (s16)clamp_s(swelled_in, 32767);
        st->pitch_write_idx = (st->pitch_write_idx + 1u) & PITCH_BUF_MASK;
        {
            /* Oitava acima (+1 oct): fase decrementa 32/tick -> ponteiro lê a 2,0x */
            u16 phase0 = st->oct_up_phase;
            u16 phase1 = (u16)(phase0 + 32768u);
            s32 win0 = hann_q12(phase0);
            s32 win1 = hann_q12(phase1);
            s32 head0 = read_delay_s16_q4(mem->pitch_buf, PITCH_BUF_MASK, st->pitch_write_idx,
                                          (16u << 4) + ((u32)phase0 >> 1));
            s32 head1 = read_delay_s16_q4(mem->pitch_buf, PITCH_BUF_MASK, st->pitch_write_idx,
                                          (16u << 4) + ((u32)phase1 >> 1));
            s32 oct_up = mq12(head0, win0) + mq12(head1, win1);
            st->oct_up_phase = (u16)(phase0 - 32u);

            /* Oitava abaixo (-1 oct): fase incrementa 16/tick -> ponteiro lê a 0,5x */
            phase0 = st->oct_down_phase;
            phase1 = (u16)(phase0 + 32768u);
            win0 = hann_q12(phase0);
            win1 = hann_q12(phase1);
            head0 = read_delay_s16_q4(mem->pitch_buf, PITCH_BUF_MASK, st->pitch_write_idx,
                                      (16u << 4) + ((u32)phase0 >> 1));
            head1 = read_delay_s16_q4(mem->pitch_buf, PITCH_BUF_MASK, st->pitch_write_idx,
                                      (16u << 4) + ((u32)phase1 >> 1));
            s32 oct_down = mq12(head0, win0) + mq12(head1, win1);
            st->oct_down_phase = (u16)(phase0 + 16u);

            live_strings = swelled_in
                         + mq12(oct_up,   st->target_oct_up_q12)
                         + mq12(oct_down, st->target_oct_down_q12);
            st->strings_tone_lp += mq15(live_strings - st->strings_tone_lp, st->tone_coeff_q15);
            live_strings = st->strings_tone_lp;
        }

        /* --- 5. Drone granular infinito (grava o sinal de cordas desligado, congela 4 grãos ligado) --- */
        if (!st->drone_enabled && (st->drone_fade_q20 >> 8) < 8) {
            /* ~0,7x (2867/4096) + soft_clip evita saturar o buffer s16 com as oitavas somadas */
            s32 rec_sample = soft_clip(mq12(live_strings, 2867));
            if (st->drone_rejoin_fade < 256u) {
                rec_sample = (rec_sample * (s32)st->drone_rejoin_fade) >> 8;
                st->drone_rejoin_fade++;
            }
            drone_buf[st->drone_write_idx] = (s16)rec_sample;
            st->drone_write_idx = (st->drone_write_idx + 1u) & DRONE_BUF_MASK;
            if (st->drone_recorded_samples < DRONE_BUF_LEN - 1u) st->drone_recorded_samples++;
        } else {
            s32 grain_sum = 0;
            u32 grain_idx;
            u32 max_offset_q12 = (st->drone_loop_len > 512u ? st->drone_loop_len - 512u : 512u) << 12;

            for (grain_idx = 0u; grain_idx < DRONE_NUM_GRAINS; grain_idx++) {
                struct drone_grain *grain = &st->grains[grain_idx];
                u32 idx0 = (st->drone_loop_start + (grain->offset_q12 >> 12)) & DRONE_BUF_MASK;
                u32 idx1 = (idx0 + 1u) & DRONE_BUF_MASK;
                s32 frac = (s32)(grain->offset_q12 & 4095u);
                s32 sample0 = drone_buf[idx0];
                s32 interp = sample0 + (((drone_buf[idx1] - sample0) * frac) >> 12);
                grain_sum += mq12(interp, hann_q12(grain->window_phase));

                grain->offset_q12 += grain->step_q12;
                if (grain->offset_q12 >= max_offset_q12) grain->offset_q12 -= max_offset_q12;
                {
                    u16 next_phase = (u16)(grain->window_phase + grain->window_step);
                    if (next_phase < grain->window_phase)
                        grain->offset_q12 = grain_idx * (max_offset_q12 >> 2);
                    grain->window_phase = next_phase;
                }
            }
            drone_out = mq12(mq12(grain_sum, st->drone_fade_q20 >> 8), st->drone_gain_q20 >> 8);
        }

        /* --- 6. Chorus Ensemble de 3 fases (0°, 120°, 240°) aberto em estéreo --- */
        ensemble_in = mq12(live_strings, st->strings_gain_q20 >> 8) + drone_out;
        mem->ensemble_buf[st->ensemble_write_idx] = (s16)soft_clip(ensemble_in);
        st->ensemble_write_idx = (st->ensemble_write_idx + 1u) & ENSEMBLE_BUF_MASK;
        st->lfo_slow_phase += st->lfo_slow_step;
        st->lfo_fast_phase += st->lfo_fast_step;
        {
            s32 depth = st->ensemble_depth_q4;
            s32 mod0 = ((sin_q12(st->lfo_slow_phase) * 3
                       + sin_q12(st->lfo_fast_phase)) >> 2) * depth >> 12;
            s32 mod1 = ((sin_q12(st->lfo_slow_phase + 0x55555555u) * 3
                       + sin_q12(st->lfo_fast_phase + 0x55555555u)) >> 2) * depth >> 12;
            s32 mod2 = ((sin_q12(st->lfo_slow_phase + 0xAAAAAAAAu) * 3
                       + sin_q12(st->lfo_fast_phase + 0xAAAAAAAAu)) >> 2) * depth >> 12;
            s32 tap0 = read_delay_s16_q4(mem->ensemble_buf, ENSEMBLE_BUF_MASK, st->ensemble_write_idx, (u32)(192 + mod0));
            s32 tap1 = read_delay_s16_q4(mem->ensemble_buf, ENSEMBLE_BUF_MASK, st->ensemble_write_idx, (u32)(192 + mod1));
            s32 tap2 = read_delay_s16_q4(mem->ensemble_buf, ENSEMBLE_BUF_MASK, st->ensemble_write_idx, (u32)(192 + mod2));
            ensemble_l = tap0 + (tap2 >> 1);
            ensemble_r = tap1 + (tap2 >> 1);
        }

        /* --- 7. Eco analógico paralelo (com tap 3/4 para imagem estéreo) --- */
        space_in = (wet_in >> 1) + ((ensemble_l + ensemble_r) >> 2);
        {
            s32 lfo_mod_q4 = (sin_q12(st->lfo_slow_phase) * 40) >> 12;
            s32 delay_signed_q4 = (s32)(st->echo_cur_len_q8 >> 4) + lfo_mod_q4;
            u32 delay_q4 = (delay_signed_q4 < 64) ? 64u : (u32)delay_signed_q4;
            s32 main_tap = read_delay_s16_q4(mem->echo_buf, ECHO_BUF_MASK, st->echo_write_idx, delay_q4);
            s32 stereo_tap = read_delay_s16_q4(mem->echo_buf, ECHO_BUF_MASK, st->echo_write_idx, (delay_q4 * 3u) >> 2);
            s32 echo_feed = st->echo_enabled ? space_in : 0;
            s32 fb_sum = echo_feed + mq12(main_tap, st->echo_fb_q20 >> 8);

            st->echo_damp_lp += mq15(fb_sum - st->echo_damp_lp, st->tone_coeff_q15);
            st->echo_dc_q8 += (st->echo_damp_lp * 256 - st->echo_dc_q8) >> 10;
            mem->echo_buf[st->echo_write_idx] = (s16)soft_clip(st->echo_damp_lp - (st->echo_dc_q8 >> 8));
            st->echo_write_idx = (st->echo_write_idx + 1u) & ECHO_BUF_MASK;

            echo_l = mq12(main_tap, st->echo_gain_q20 >> 8);
            /* 2730 em Q12 ~= 2/3, compensando a soma de main_tap/2 + stereo_tap */
            echo_r = mq12(stereo_tap + (main_tap >> 1), mq12(st->echo_gain_q20 >> 8, 2730));
        }

        /* --- 8. Reverb estéreo FDN Hadamard de 4 linhas + 2 difusores allpass --- */
        {
            s32 rvb_in = space_in + ((echo_l + echo_r) >> 2);
            s32 tap0, tap1, tap2, tap3;
            s32 sum0, sum1, sum2, sum3;
            s32 had0, had1, had2, had3;
            s32 mod_q8, interp0, interp2;
            u32 delay0_q8, delay0_int, delay0_frac, rd0, rd0_prev;
            u32 delay2_q8, delay2_int, delay2_frac, rd2, rd2_prev;
            u32 idx0 = st->fdn_idx[0], idx1 = st->fdn_idx[1];
            u32 idx2 = st->fdn_idx[2], idx3 = st->fdn_idx[3];

            /* Passa-alta suave (~55 Hz) evita acúmulo de subgraves na cauda */
            st->reverb_hp_q8 += (rvb_in * 256 - st->reverb_hp_q8) >> 6;
            rvb_in = (rvb_in - (st->reverb_hp_q8 >> 8)) >> 2;
            rvb_in = allpass_process(mem->allpass0_buf, ALLPASS0_LEN, &st->allpass_idx[0], rvb_in);
            rvb_in = allpass_process(mem->allpass1_buf, ALLPASS1_LEN, &st->allpass_idx[1], rvb_in);

            /* Modulação interpolada em Q8 nas linhas 0 e 2 (opostas entre si, sem estalos) */
            st->reverb_lfo_phase += 72000u;
            mod_q8 = (sin_q12(st->reverb_lfo_phase) * 20) >> 4;

            delay0_q8   = (u32)((s32)(FDN0_BASE_LEN << 8) + mod_q8);
            delay0_int  = delay0_q8 >> 8;
            delay0_frac = delay0_q8 & 255u;
            rd0         = (idx0 >= delay0_int) ? (idx0 - delay0_int) : (idx0 + FDN0_TOTAL_LEN - delay0_int);
            rd0_prev    = rd0 ? (rd0 - 1u) : (FDN0_TOTAL_LEN - 1u);
            interp0     = mem->fdn0_buf[rd0] + (((mem->fdn0_buf[rd0_prev] - mem->fdn0_buf[rd0]) * (s32)delay0_frac) >> 8);

            delay2_q8   = (u32)((s32)(FDN2_BASE_LEN << 8) - mod_q8);
            delay2_int  = delay2_q8 >> 8;
            delay2_frac = delay2_q8 & 255u;
            rd2         = (idx2 >= delay2_int) ? (idx2 - delay2_int) : (idx2 + FDN2_TOTAL_LEN - delay2_int);
            rd2_prev    = rd2 ? (rd2 - 1u) : (FDN2_TOTAL_LEN - 1u);
            interp2     = mem->fdn2_buf[rd2] + (((mem->fdn2_buf[rd2_prev] - mem->fdn2_buf[rd2]) * (s32)delay2_frac) >> 8);

            st->fdn_damp_lp[0] += mq15(interp0            - st->fdn_damp_lp[0], st->tone_coeff_q15);
            st->fdn_damp_lp[1] += mq15(mem->fdn1_buf[idx1] - st->fdn_damp_lp[1], st->tone_coeff_q15);
            st->fdn_damp_lp[2] += mq15(interp2            - st->fdn_damp_lp[2], st->tone_coeff_q15);
            st->fdn_damp_lp[3] += mq15(mem->fdn3_buf[idx3] - st->fdn_damp_lp[3], st->tone_coeff_q15);
            tap0 = st->fdn_damp_lp[0]; tap1 = st->fdn_damp_lp[1];
            tap2 = st->fdn_damp_lp[2]; tap3 = st->fdn_damp_lp[3];

            /* Matriz ortogonal Hadamard 4x4 (preserva energia entre as 4 linhas) */
            sum0 = tap0 + tap1; sum1 = tap0 - tap1;
            sum2 = tap2 + tap3; sum3 = tap2 - tap3;
            had0 = (sum0 + sum2) >> 1; had1 = (sum1 + sum3) >> 1;
            had2 = (sum0 - sum2) >> 1; had3 = (sum1 - sum3) >> 1;

            mem->fdn0_buf[idx0] = clamp_s( rvb_in + mq15(had0, st->reverb_fb_q15), 1 << 21);
            mem->fdn1_buf[idx1] = clamp_s(-rvb_in + mq15(had1, st->reverb_fb_q15), 1 << 21);
            mem->fdn2_buf[idx2] = clamp_s( rvb_in + mq15(had2, st->reverb_fb_q15), 1 << 21);
            mem->fdn3_buf[idx3] = clamp_s(-rvb_in + mq15(had3, st->reverb_fb_q15), 1 << 21);

            if (++idx0 >= FDN0_TOTAL_LEN) idx0 = 0u;
            if (++idx1 >= FDN1_BASE_LEN)  idx1 = 0u;
            if (++idx2 >= FDN2_TOTAL_LEN) idx2 = 0u;
            if (++idx3 >= FDN3_BASE_LEN)  idx3 = 0u;
            st->fdn_idx[0] = idx0; st->fdn_idx[1] = idx1;
            st->fdn_idx[2] = idx2; st->fdn_idx[3] = idx3;

            reverb_l = mq12(mq12((tap0 + tap2) >> 1, st->reverb_gain_q20 >> 8), st->reverb_trim_q12);
            reverb_r = mq12(mq12((tap1 + tap3) >> 1, st->reverb_gain_q20 >> 8), st->reverb_trim_q12);
        }

        /* --- 9. Soma wet, bloqueio DC, filtro de reconstrução e upsample 2x -> 44,1 kHz --- */
        wet_l = ensemble_l + echo_l + reverb_l;
        wet_r = ensemble_r + echo_r + reverb_r;
        st->output_dc_l_q8 += (wet_l * 256 - st->output_dc_l_q8) >> 10;
        st->output_dc_r_q8 += (wet_r * 256 - st->output_dc_r_q8) >> 10;
        st->output_lp_l += mq15((wet_l - (st->output_dc_l_q8 >> 8)) - st->output_lp_l, 22938);
        st->output_lp_r += mq15((wet_r - (st->output_dc_r_q8 >> 8)) - st->output_lp_r, 22938);
        wet_l = st->output_lp_l;
        wet_r = st->output_lp_r;

        {
            s32 dry_gain = st->dry_gain_q20 >> 8;
            left_buf[2u * tick]       = mq12(dry_sample0, dry_gain) + ((st->upsample_prev_l + wet_l) >> 1);
            right_buf[2u * tick]      = mq12(dry_sample0, dry_gain) + ((st->upsample_prev_r + wet_r) >> 1);
            left_buf[2u * tick + 1u]  = mq12(dry_sample1, dry_gain) + wet_l;
            right_buf[2u * tick + 1u] = mq12(dry_sample1, dry_gain) + wet_r;
            st->upsample_prev_l = wet_l;
            st->upsample_prev_r = wet_r;
        }
    }
}
