/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 tankg-fx-base contributors
 *
 * posthaze.h — Banco 1 (display 'P'): Ambient Ensemble (cordas + drone + reverb)
 * Nota: este efeito foi gerado com auxílio de IA generativa.
 *
 * Efeito ambiente original (pad de cordas + drone infinito + reverb):
 * combina vozes de cordas polifônicas (oitava abaixo, uníssono e oitava acima),
 * auto-swell (Crescendo), Drone granular infinito, chorus ensemble BBD de 3 fases,
 * eco analógico modulado e reverb estéreo FDN Hadamard de 4 linhas em paralelo.
 *
 * Mapa de knobs (POSTHAZE_KNOBS):
 *   - KNOB_MASTER     : (motor) Volume geral 0..2x (unidade em 12h) + soft_clip
 *   - KNOB_GAIN       : Nível do sinal seco (mín. = 100% wet, 12h..máx. = unidade)
 *   - KNOB_VOLUME     : Nível das cordas / ensemble (0..2x)
 *   - KNOB_BASS       : Nível do Drone congelado (0..2x)
 *   - KNOB_TYPE       : Voicing das cordas (16'+8' -> 8' -> 16'+8'+4' shimmer)
 *   - KNOB_NOISE_GATE : Crescendo (tempo de ataque do auto-swell; mín. = instantâneo)
 *   - KNOB_MOD_SPEED  : Velocidade do LFO do chorus ensemble
 *   - KNOB_MOD_FX     : Profundidade / Drama do chorus ensemble
 *   - KNOB_DLY_TIME   : Tempo do eco analógico (~70 ms .. 1,45 s)
 *   - KNOB_DLY_MIX    : Nível do eco analógico
 *   - KNOB_MIDDLE     : Feedback do eco analógico (0..~83%)
 *   - KNOB_RVB_DECAY  : Space (decaimento do reverb estéreo com compensação de volume)
 *   - KNOB_RVB_MIX    : Nível do reverb estéreo
 *   - KNOB_TREBLE     : Tone compartilhado (escuro/enevoado .. aberto/brilhante)
 *
 * Mapa dos footswitches e anéis RGB (padrão; Press/Hold de A..D configuráveis por cadeia):
 *   - A (Azul nebuloso; magenta em Wet-Only): Tap = Bypass/Ativo | Hold = Wet-Only (corta seco)
 *   - B (Rosa quente quando ligado)         : Tap/Hold = Congela ou libera o Drone infinito
 *   - C (Azul quando eco ligado)           : Tap = Eco ON/OFF   | Hold = Eco Feedback Infinito
 *   - D (Violeta quando ligado)             : Tap/Hold = Cordas / Ensemble ON/OFF
 */
#ifndef POSTHAZE_H
#define POSTHAZE_H

#include "../fx_api.h"

#define POSTHAZE_RAM_A_BYTES 112640u
#define POSTHAZE_RAM_B_BYTES 131072u

#define POSTHAZE_KNOBS ( \
    KNOB_BIT(KNOB_GAIN)       | \
    KNOB_BIT(KNOB_VOLUME)     | \
    KNOB_BIT(KNOB_BASS)       | \
    KNOB_BIT(KNOB_TYPE)       | \
    KNOB_BIT(KNOB_NOISE_GATE) | \
    KNOB_BIT(KNOB_MOD_SPEED)  | \
    KNOB_BIT(KNOB_MOD_FX)     | \
    KNOB_BIT(KNOB_DLY_TIME)   | \
    KNOB_BIT(KNOB_DLY_MIX)    | \
    KNOB_BIT(KNOB_MIDDLE)     | \
    KNOB_BIT(KNOB_RVB_DECAY)  | \
    KNOB_BIT(KNOB_RVB_MIX)    | \
    KNOB_BIT(KNOB_TREBLE)     )

/* Ações registradas do efeito (mapeáveis para Press/Hold de qualquer footswitch A..D). */
enum posthaze_act {
    POSTHAZE_ACT_DRONE = 0,
    POSTHAZE_ACT_ECHO,
    POSTHAZE_ACT_ECHO_INF,
    POSTHAZE_ACT_STRINGS,
    POSTHAZE_ACT_WET_ONLY,
    POSTHAZE_ACT_COUNT
};

#define POSTHAZE_ACTIONS(X) \
    X(drone, "Drone", posthaze_act_drone) \
    X(echo, "Eco", posthaze_act_echo) \
    X(echo_infinite, "Eco ∞", posthaze_act_echo_infinite) \
    X(strings, "Cordas", posthaze_act_strings) \
    X(wet_only, "Wet-Only", posthaze_act_wet_only)

/* Inicializa o estado e zera somente os buffers utilizados em ram_a e ram_b. */
void posthaze_init(struct fx_ctx *ctx);

/* Atualiza alvos de parâmetros a partir dos knobs (chamado 1x por bloco de 64 frames). */
void posthaze_control(struct fx_ctx *ctx);

/* Processa um bloco estéreo in-place em Q15 (44,1 kHz, caminho wet em 22,05 kHz). */
void posthaze_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames);

/* Ações registradas do efeito. */
void posthaze_act_drone(struct fx_ctx *ctx);
void posthaze_act_echo(struct fx_ctx *ctx);
void posthaze_act_echo_infinite(struct fx_ctx *ctx);
void posthaze_act_strings(struct fx_ctx *ctx);
void posthaze_act_wet_only(struct fx_ctx *ctx);

#endif /* POSTHAZE_H */
