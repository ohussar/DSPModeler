/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 tankg-fx-base contributors
 * fx_api.h: Bank-based single-effect API for M-VAVE Tank-G v2.
 *
 * A + B steps Bank Up, C + D steps Bank Down. Inside the active bank, all 4 individual
 * footswitches (A..D, tap & hold) and all 4 RGB rings belong to that effect, with exclusive
 * ownership of state (2 KiB, auto-zeroed), ram_a (160 KiB), and ram_b (192 KiB).
 */
#ifndef FX_API_H
#define FX_API_H

#include "tg_types.h"

#define FX_SAMPLE_RATE  44100u
#define FX_BLOCK_FRAMES 64u
#define FX_NUM_BANKS    3u

#define FX_STATE_SIZE   2048u      /* 2 KiB, zeroed automatically before init() */
#define FX_RAM_A_SIZE   0x28000u   /* 160 KiB, NOT auto-zeroed */
#define FX_RAM_B_SIZE   0x30000u   /* 192 KiB, NOT auto-zeroed */

enum fx_btn {
    FX_BTN_A = 0,
    FX_BTN_B = 1,
    FX_BTN_C = 2,
    FX_BTN_D = 3
};

/* Hardware knob indices (panel labels, matching 2x 4051 ADC mux order). */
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
    KNOB_NC = 15
};

#define KNOB_BIT(k) (1u << (k))

/* 7-segment display bit masks (bits 0..6 = segments a..g, bit 7 = dot). */
#define SEG_A    0x77u
#define SEG_B    0x7Cu
#define SEG_C    0x39u
#define SEG_D    0x5Eu
#define SEG_H    0x76u
#define SEG_P    0x73u
#define SEG_DASH 0x40u
#define SEG_DOT  0x80u

struct fx_ctx {
    void *state;           /* FX_STATE_SIZE (2 KiB), zeroed before init() */
    void *ram_a;           /* FX_RAM_A_SIZE (160 KiB), exclusive DSP buffer */
    void *ram_b;           /* FX_RAM_B_SIZE (192 KiB), exclusive DSP buffer */
    const u16 *knob;       /* filtered knobs 0..1023 (index with KNOB_*) */
    u16 knob_changed;      /* bitmask of knobs that moved since last control() */
    u8  bank;              /* active bank index (0..FX_NUM_BANKS-1) */
    u8  bypassed;          /* 1 = pedal bypassed (dry unity), 0 = engaged */
    u8  rgb[4][3];         /* live RGB color {R, G, B} for rings A, B, C, D */
    u16 popup_t;           /* >0 overrides 7-seg readout with popup_seg (blocks, ~689 = 1 s) */
    u8  popup_seg;         /* custom 7-seg + SEG_DOT pattern */
    u32 dbg[4];            /* exported to STAT[48..51] for 4_READ_REPORT.bat */
};

/* Helper: scale a 10-bit knob (0..1023) to Q12 (0..4095) with no division. */
static inline u32 fx_knob_q12(const struct fx_ctx *ctx, u32 k)
{
    u32 v = ctx->knob[k];
    return (v << 2) + (v >> 8);
}

/* Helper: clear a memory region safely without emitting implicit memset(). */
static inline void fx_zero(void *dst, u32 bytes)
{
    mem_zero(dst, bytes);
}

struct fx_bank {
    u8  seg;               /* 7-seg character shown for this bank */
    u8  rgb[3];            /* default Ring A color {R, G, B} */
    u16 knobs;             /* bitmask of knobs this effect uses: KNOB_BIT(...) */
    u8  use_master;        /* 1 = engine applies MASTER (0..2x) + soft_clip; 0 = effect owns level */
    void (*init)(struct fx_ctx *ctx);
    void (*control)(struct fx_ctx *ctx);
    void (*process)(struct fx_ctx *ctx, s32 *L, s32 *R, u32 n);
    void (*on_tap)(struct fx_ctx *ctx, u32 btn);    /* btn = 0..3 (A..D); NULL -> A toggles bypass */
    void (*on_hold)(struct fx_ctx *ctx, u32 btn);   /* btn = 0..3 (A..D), held ~0.6 s; optional */
};

extern const struct fx_bank FX_BANKS[FX_NUM_BANKS];

#endif /* FX_API_H */
