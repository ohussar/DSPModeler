/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 tankg-fx-base contributors
 *
 * fx_api.h: API de efeitos por banco para a M-VAVE Tank-G v2.
 *
 * Modelo de operação:
 *   - A + B sobe de banco; C + D desce de banco.
 *   - Dentro do banco ativo, todos os 4 footswitches (A..D, toque curto e longo) e os
 *     4 anéis RGB pertencem exclusivamente ao efeito.
 *   - Cada efeito recebe 3 áreas de memória exclusivas quando está ativo:
 *       * state (2 KiB)  : zerada automaticamente antes de init();
 *       * ram_a (160 KiB): arena DSP (NÃO é zerada automaticamente);
 *       * ram_b (192 KiB): arena DSP (NÃO é zerada automaticamente).
 */
#ifndef FX_API_H
#define FX_API_H

#include "tg_types.h"

#define FX_SAMPLE_RATE  44100u
#define FX_BLOCK_FRAMES 64u
#define FX_NUM_BANKS 4u
#define FX_MAX_BANKS    16u
#define FX_MAX_CHAIN    5u
#define FX_FOCUS_ALL    ((u8)((1u << FX_MAX_CHAIN) - 1u))
#define FX_ID_NONE      0xFFu

#define FX_STATE_SIZE   2048u      /* 2 KiB, zerada automaticamente antes de init() */
#define FX_RAM_A_SIZE   0x28000u   /* 160 KiB, NÃO zerada automaticamente */
#define FX_RAM_B_SIZE   0x30000u   /* 192 KiB, NÃO zerada automaticamente */

/* Ações registradas por efeito (até 8 ações customizadas: códigos 3..10). */
#define FX_MAX_ACTIONS     8u
#define FX_ACT_CUSTOM_BASE 3u
#define FX_ACT_CUSTOM(idx) ((u8)(FX_ACT_CUSTOM_BASE + (u32)(idx)))

/* Ações configuráveis por gesto (Press/Hold) de cada footswitch em cada efeito. */
enum fx_btn_act {
    FX_ACT_NONE    = 0,
    FX_ACT_BYPASS  = 1,
    FX_ACT_FOCUS   = 2,
    FX_ACT_CUSTOM0 = 3,
    FX_ACT_CUSTOM1 = 4,
    FX_ACT_CUSTOM2 = 5,
    FX_ACT_CUSTOM3 = 6,
    FX_ACT_CUSTOM4 = 7,
    FX_ACT_CUSTOM5 = 8,
    FX_ACT_CUSTOM6 = 9,
    FX_ACT_CUSTOM7 = 10,
    FX_ACT_COUNT   = 11
};

struct fx_ctx;
typedef void (*fx_action_fn)(struct fx_ctx *ctx);

#define FX_BTN_PACK(tap, hold) ((u8)(((u32)(tap) & 0x0Fu) | (((u32)(hold) & 0x0Fu) << 4)))
#define FX_BTN_TAP(packed)     ((u8)((packed) & 0x0Fu))
#define FX_BTN_HOLD(packed)    ((u8)(((packed) >> 4) & 0x0Fu))

/* Índices dos knobs físicos (na ordem dos 2 multiplexadores ADC 4051). */
enum fx_knob {
    KNOB_MASTER = 0,
    KNOB_RVB_DECAY,
    KNOB_RVB_MIX,
    KNOB_MOD_SPEED,
    KNOB_IR_CAB,
    KNOB_DLY_MIX,
    KNOB_DLY_TIME,
    KNOB_MOD_FX,
    KNOB_VOLUME = 8,
    KNOB_GAIN,
    KNOB_MIDDLE,
    KNOB_NOISE_GATE,
    KNOB_BASS,
    KNOB_TYPE,
    KNOB_TREBLE,
    KNOB_NC = 15               /* posição não conectada do mux */
};

#define KNOB_BIT(k) (1u << (k))

/* Máscaras do display de 7 segmentos (bits 0..6 = segmentos a..g, bit 7 = ponto). */
#define SEG_A    0x77u
#define SEG_B    0x7Cu
#define SEG_C    0x39u
#define SEG_D    0x5Eu
#define SEG_E    0x79u
#define SEG_H    0x76u
#define SEG_P    0x73u
#define SEG_S    0x6Du
#define SEG_DASH 0x40u
#define SEG_DOT  0x80u

/* Contexto entregue pelo motor em todas as chamadas de callback do efeito. */
struct fx_ctx {
    void *state;           /* FX_STATE_SIZE (2 KiB), zerada antes de init() */
    void *ram_a;           /* FX_RAM_A_SIZE (160 KiB), buffer DSP exclusivo */
    void *ram_b;           /* FX_RAM_B_SIZE (192 KiB), buffer DSP exclusivo */
    const u16 *knob;       /* valores filtrados 0..1023 (indexe com KNOB_*) */
    u16 knob_changed;      /* máscara de bits dos knobs que se moveram desde control() */
    u8  bank;              /* índice do banco ativo (0..FX_NUM_BANKS-1) */
    u8  bypassed;          /* 1 = pedal em bypass (som limpo), 0 = efeito ativo */
    u8  rgb[3];                        /* cor RGB principal {R, G, B} do pedal (BYPASS/FOCUS) */
    u8  act_rgb[FX_MAX_ACTIONS][3];    /* cor RGB individual de cada ação registrada (0..7) */
    u16 popup_t;                       /* >0 exibe popup_seg no display (blocos, ~689 = 1 s) */
    u8  popup_seg;                     /* padrão customizado de 7 segmentos (+ SEG_DOT) */
    u32 dbg[4];                        /* valores de depuração enviados para STAT[48..51] */
};

static inline void fx_set_rgb(struct fx_ctx *ctx, u8 r, u8 g, u8 b)
{
    ctx->rgb[0] = r;
    ctx->rgb[1] = g;
    ctx->rgb[2] = b;
}

static inline void fx_set_act_rgb(struct fx_ctx *ctx, u32 idx, u8 r, u8 g, u8 b)
{
    if (idx < FX_MAX_ACTIONS) {
        ctx->act_rgb[idx][0] = r;
        ctx->act_rgb[idx][1] = g;
        ctx->act_rgb[idx][2] = b;
    }
}

/* Converte um knob de 10 bits (0..1023) para Q12 (0..4095) sem divisão. */
static inline u32 fx_knob_q12(const struct fx_ctx *ctx, u32 k)
{
    u32 v = ctx->knob[k];
    return (v << 2) + (v >> 8);
}

/* Mapeia um knob de 10 bits (0..1023) linearmente para a faixa inteira [lo .. hi]
 * com arredondamento exato nas pontas (0 -> lo, 1023 -> hi), sem float e sem divisão.
 * Usa 1023 * 1049601 = 2^30 - 1 (produto 32x32 -> 64 bits + shift >> 30). */
static inline s32 fx_knob_map(const struct fx_ctx *ctx, u32 k, s32 lo, s32 hi)
{
    u32 v = ctx->knob[k];
    u32 scaled = (v > 1023u ? 1023u : v) * 1049601u;
    if (hi >= lo) {
        u32 span = (u32)hi - (u32)lo;
        u32 off = (u32)((((unsigned long long)scaled * (unsigned long long)span) + (1ULL << 29)) >> 30);
        return (s32)((u32)lo + off);
    } else {
        u32 span = (u32)lo - (u32)hi;
        u32 off = (u32)((((unsigned long long)scaled * (unsigned long long)span) + (1ULL << 29)) >> 30);
        return (s32)((u32)lo - off);
    }
}

/* Mapeia um knob de 10 bits (0..1023) para um passo inteiro [lo .. hi] com histerese
 * de +-10 passos ADC para evitar oscilação nas bordas (ex.: seletores TYPE / ESCALA).
 * `mem` deve apontar para um u8 em ctx->state (0 = não inicializado; 1..255 = passo + 1). */
static inline s32 fx_knob_snap(const struct fx_ctx *ctx, u32 k, s32 lo, s32 hi, u8 *mem)
{
    u32 v = ctx->knob[k];
    u32 num_steps, candidate, prev, center, half_width;
    if (v > 1023u) v = 1023u;
    if (hi <= lo) return lo;
    num_steps = (u32)(hi - lo) + 1u;
    if (num_steps > 254u) return fx_knob_map(ctx, k, lo, hi);
    candidate = (v * num_steps) >> 10;
    if (candidate >= num_steps) candidate = num_steps - 1u;
    if (mem == 0) return lo + (s32)candidate;
    if (*mem == 0u || (u32)(*mem - 1u) >= num_steps) {
        *mem = (u8)(candidate + 1u);
        return lo + (s32)candidate;
    }
    prev = (u32)(*mem - 1u);
    if (candidate != prev) {
        center = ((prev * 2u + 1u) * 512u) / num_steps;
        half_width = 512u / num_steps;
        if ((v > center + half_width + 10u)
            || (center > half_width + 10u && v < center - half_width - 10u)) {
            prev = candidate;
            *mem = (u8)(prev + 1u);
        }
    }
    return lo + (s32)prev;
}

/* Zera uma região de memória de forma segura (sem gerar chamada a memset). */
static inline void fx_zero(void *dst, u32 bytes)
{
    mem_zero(dst, bytes);
}

/* Descritor de um slot de efeito dentro de um banco. */
struct fx_bank_slot {
    u16 knobs;
    u32 ram_a_off;
    u32 ram_b_off;
    u32 ram_a_bytes;
    u32 ram_b_bytes;
    void (*init)(struct fx_ctx *ctx);
    void (*control)(struct fx_ctx *ctx);
    void (*process)(struct fx_ctx *ctx, s32 *L, s32 *R, u32 n);
    const fx_action_fn *actions;
    u8  action_count;
};

/* Descritor de um banco na tabela FX_BANKS (gerada em fx_slots.c a partir de banks.json). */
struct fx_bank {
    u8  seg;               /* caractere exibido no display de 7 segmentos para o banco */
    u8  rgb[3];            /* cor padrão {R, G, B} do anel A ao ativar o banco */
    u8  use_master;        /* 1 = motor aplica MASTER (0..2x) + soft_clip; 0 = efeito controla nível */
    u8  slot_count;        /* quantidade de slots ativos neste banco */
    u8  ram_overflow_mask; /* bit s = 1 se o slot s excedeu RAM_A/RAM_B e foi impedido de rodar */
    struct fx_bank_slot slots[FX_MAX_CHAIN];
};

/* Descritor de um efeito disponível no catálogo compilado no firmware. */
struct fx_desc {
    u8  id;
    u16 knobs;
    u32 ram_a_bytes;
    u32 ram_b_bytes;
    void (*init)(struct fx_ctx *ctx);
    void (*control)(struct fx_ctx *ctx);
    void (*process)(struct fx_ctx *ctx, s32 *L, s32 *R, u32 n);
    const fx_action_fn *actions;
    u8  action_count;
};

/* Bloco compacto de cadeias (pronto para persistência em 1 setor de 4 KiB da Flash). */
#define CHAIN_STORE_MAGIC   0x54474348u  /* "TGCH" */
#define CHAIN_STORE_VERSION 4u
#define CHAIN_FLAG_MASTER   (1u << 0)
#define CHAIN_FLAG_HAS_BTNS (1u << 5)

struct chain_slot {
    u8  fx_id[FX_MAX_CHAIN];
    u8  seg;
    u8  rgb[3];
    u8  flags;           /* CHAIN_FLAG_MASTER, CHAIN_FLAG_HAS_BTNS */
    u8  bypass_mask;     /* bit s = 1 -> slot s em bypass */
    u8  has_knobs_mask;  /* bit s = 1 -> knobs[s] salvo */
    u8  knob_focus;      /* bitmask de foco de knobs (bits 0..FX_MAX_CHAIN-1) */
    u8  btn_map[FX_MAX_CHAIN][4];
    u16 knobs[FX_MAX_CHAIN][16];
};

struct chain_store {
    u32 magic;
    u16 version;
    u8  count;
    u8  active_bank;
    struct chain_slot chains[FX_MAX_BANKS];
    u32 crc32;
};

extern const struct fx_desc FX_CATALOG[];
extern const u32 FX_CATALOG_COUNT;
extern const struct chain_slot FX_DEFAULT_CHAINS[FX_NUM_BANKS];
extern const struct fx_bank FX_BANKS[FX_NUM_BANKS];

#endif /* FX_API_H */
