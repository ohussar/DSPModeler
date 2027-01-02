/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 tankg-fx-base contributors
 *
 * harmonist.h — Banco 2 (display 'H'): Harmonizador Diatônico de 2 vozes
 * Nota: este efeito foi gerado com auxílio de IA generativa.
 *
 * Harmonizador diatônico inteligente de 2 vozes independentes em 44,1 kHz, com
 * detector de nota monofônico YIN L1-CMNDF em tempo real, 12 tonalidades cromáticas,
 * 13 escalas e modo S-Bend (+1 oitava com rampa de pitch-glide).
 *
 * Mapa de knobs (HARMONIST_KNOBS) e o que aparece no display de 7 segmentos:
 *   - KNOB_MASTER     : (motor) Volume geral 0..2x (unidade em 12h) + soft_clip
 *   - KNOB_GAIN       : Nível da guitarra seca (mín. = 100% wet, 12h..máx. = unidade)
 *   - KNOB_TYPE       : Tonalidade (12 tons): C, C., d, d., E, F, F., G, G., A, A., b (ponto = #)
 *   - KNOB_MOD_FX     : Escala (13 escalas):
 *                         1 Maior       | 2 Menor Nat.  | 3 Menor Harm. | 4 Menor Melód.
 *                         5 Dórico      | 6 Mixolídio   | 7 Frígio      | 8 Lídio
 *                         9 Fríg. Dom.  | A Penta Maior | b Penta Menor | u Blues Menor
 *                         c Cromático fixo (ignora a nota detectada)
 *   - KNOB_DLY_TIME   : Intervalo da Voz 1 (- Off, 8. -8ª, 6. -6ª, 5. -5ª, 4. -4ª, 3. -3ª,
 *                                           0 Detune, 3 +3ª, 4 +4ª, 5 +5ª, 6 +6ª, 8 +8ª)
 *   - KNOB_DLY_MIX    : Nível da Voz 1
 *   - KNOB_RVB_DECAY  : Intervalo da Voz 2 (mesmo mapa da Voz 1)
 *   - KNOB_RVB_MIX    : Nível da Voz 2
 *   - KNOB_TREBLE     : Tone das vozes harmonizadas (quente/escuro .. aberto/brilhante)
 *   - KNOB_MOD_SPEED  : Abertura estéreo L/R (mín. = dual-mono, máx. = L/R separado com 35% crossfeed)
 *   - KNOB_NOISE_GATE : Velocidade da rampa do S-Bend (~40 ms .. ~1,4 s)
 *
 * Mapa dos footswitches e anéis RGB (dentro do Banco 2):
 *   - A (Verde esmeralda)         : Tap = Bypass/Ativo
 *   - B (Verde-água quando ativa) : Tap = Liga/desliga Voz 1
 *   - C (Azul quando ativa)       : Tap = Liga/desliga Voz 2
 *   - D (Vermelho-laranja ligado) : Tap/Hold = Liga/desliga S-Bend (+1 oitava)
 */
#ifndef HARMONIST_H
#define HARMONIST_H

#include "../fx_api.h"

#define HARMONIST_RAM_A_BYTES 12288u
#define HARMONIST_RAM_B_BYTES 0u

#define HARMONIST_KNOBS ( \
    KNOB_BIT(KNOB_GAIN)       | \
    KNOB_BIT(KNOB_TYPE)       | \
    KNOB_BIT(KNOB_MOD_FX)     | \
    KNOB_BIT(KNOB_DLY_TIME)   | \
    KNOB_BIT(KNOB_DLY_MIX)    | \
    KNOB_BIT(KNOB_RVB_DECAY)  | \
    KNOB_BIT(KNOB_RVB_MIX)    | \
    KNOB_BIT(KNOB_TREBLE)     | \
    KNOB_BIT(KNOB_MOD_SPEED)  | \
    KNOB_BIT(KNOB_NOISE_GATE) )

/* Ações registradas do efeito (mapeáveis para Press/Hold de qualquer footswitch A..D). */
enum harmonist_act {
    HARMONIST_ACT_VOICE1 = 0,
    HARMONIST_ACT_VOICE2,
    HARMONIST_ACT_SBEND,
    HARMONIST_ACT_COUNT
};

#define HARMONIST_ACTIONS(X) \
    X(voice1, "Voz 1", harmonist_act_voice1) \
    X(voice2, "Voz 2", harmonist_act_voice2) \
    X(sbend, "S-Bend (+8ª)", harmonist_act_sbend)

/* Inicializa o estado e zera somente os buffers utilizados em ram_a. */
void harmonist_init(struct fx_ctx *ctx);

/* Atualiza seletores com histerese, calcula razões diatônicas e atualiza popups/anéis. */
void harmonist_control(struct fx_ctx *ctx);

/* Processa um bloco estéreo in-place em Q15 (44,1 kHz) e executa 1/4 da varredura YIN. */
void harmonist_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames);

/* Ações registradas do efeito. */
void harmonist_act_voice1(struct fx_ctx *ctx);
void harmonist_act_voice2(struct fx_ctx *ctx);
void harmonist_act_sbend(struct fx_ctx *ctx);

#endif /* HARMONIST_H */
