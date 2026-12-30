/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 GerbilHamster Records (platform, HAL, escape hatches after GHR AMBIENT 0.11);
 *                    tankg-fx-base contributors (bank engine)
 *
 * TANK-G FX BASE 0.2: silent-boot bare-metal bank-based FX engine for M-VAVE Tank-G v2.
 *   - A + B: Bank Up | C + D: Bank Down (each bank owns all 4 individual footswitches A..D
 *     and all 4 RGB rings, plus 352 KiB exclusive DSP RAM and 2 KiB auto-zeroed state).
 *   - Escape hatches (run before anything else, preserved verbatim from GHR AMBIENT 0.11):
 *       * footswitch A held at power-up  -> USB loader
 *       * watchdog reset                 -> USB loader
 *       * A + D held for 2 s             -> USB loader (silent)
 *       * B + C held for 5 s             -> deliberate hang test (proves watchdog escape)
 *       * USB-MIDI soft key              -> USB loader (silent)
 */
#include "tg_types.h"
#include "tg_hw.h"
#include "fx_api.h"

#define STAT FX_STAT

static const u32 SNAP_REGS[24] = {
    0x16A00u, 0x16A04u, 0x16A08u, 0x16A0Cu, 0x10000u, 0x10004u, 0x10008u, 0x1000Cu,
    0x10010u, 0x10014u, 0x119A0u, 0x40404u, 0x4040Cu, 0x5101Cu, 0x51000u, 0x11800u,
    0x11804u, 0x1EEE008u, 0x1EEE00Cu, 0x10018u, 0x1001Cu, 0x16A10u, 0x16A14u, 0x13E04u
};

static void snap(u32 at)
{
    u32 i;
    for (i = 0; i < 24u; i++) STAT[at + i] = R32(SNAP_REGS[i]);
    STAT[at + 24] = 0x5A5A0000u | at;
}

#define CAL_HALVES  40u
#define SHOW_HALVES 1034u   /* 1.5 s */
#define EXIT_HALVES 1378u   /* 2.0 s */
#define HOLD_HALVES 413u    /* 0.6 s */
#define COMBO_WAIT  24u     /* ~35 ms */
#define IDLE_MAX    20000000u

static const u8 DIG[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };
static const u8 SLOT_LIGHT[16] = { 0, 3, 2, 6, 1, 5, 4, 7, 8, 12, 10, 14, 9, 13, 11, 15 };

struct engine_state {
    struct fx_ctx ctx;
    s32 kf[16];
    u16 kv[16];
    u16 kshown[16];
    u16 klast_ctrl[16];
    u32 presses[4], deb[4], on_halves[4];
    u8  rgb[NLED * 3];
    u8  slot_state[FX_STATE_SIZE];

    /* Runtime state */
    s32 master_g, wet_g, peak_in, peak_out;
    u32 clips, bank_switches;
    u32 halves, rxhalves, wraps;
    u32 txonly, rxdead;
    u32 mux, adc_ok, adc_to, kseen;
    u32 sw, exit_h, hang_h, ending;
    u16 hold_cnt, combo_cnt;
    u8  combo_latched, combo_fired, single_btn, hold_fired;
    u32 i0sum, spins_min, spins_sum, spins_n, overruns;
    u32 show_t, show_slot, cliphold;
    u8  show_has_knob;
    u32 shown_w, last_w, chain_writes, ledd;
    u32 spi_ok, busy, sends, done, waits;
};
typedef char engine_state_fits[(sizeof(struct engine_state) < 4096u) ? 1 : -1];

/* ------------------------------------------------------------------ low-level helpers */
static void delay(u32 n)
{
    volatile u32 i;
    for (i = 0; i < n; i++) { }
}

static u8 p33_xfer(u8 b)
{
    u32 n = 100000u;
    P33_DAT = b;
    P33_CON |= 1u << 4;
    (void)P33_CON;
    while ((P33_CON & (1u << 1)) && --n) { }
    return (u8)P33_DAT;
}

static u8 p33_read(u32 a)
{
    u8 v;
    P33_CON &= ~(1u << 8);
    P33_CON |= 1u;
    p33_xfer((u8)(0x80u | ((a >> 8) & 3u)));
    p33_xfer((u8)a);
    v = p33_xfer(0x5E);
    P33_CON &= ~((1u << 0) | (1u << 8));
    return v;
}

static void p33_op(u32 op, u32 a, u8 d)
{
    P33_CON &= ~(1u << 8);
    P33_CON |= 1u;
    p33_xfer((u8)((op << 5) | ((a >> 8) & 3u)));
    p33_xfer((u8)a);
    p33_xfer(d);
    P33_CON &= ~((1u << 0) | (1u << 8));
}

static void wdt_feed(void) { p33_op(1, P3_WDT_CON, 0x40u); }

static void wdt_arm(u8 t)
{
    p33_op(0, P3_WDT_CON, 0);
    p33_op(2, P3_VLD_KEEP, (u8)~0x40u);
    p33_op(0, P3_WDT_CON, (u8)((t & 0x0Fu) | 0x40u));
    p33_op(1, P3_WDT_CON, 0x10u);
}

static void delay_fed(u32 n)
{
    while (n > 20000u) {
        delay(20000u);
        wdt_feed();
        n -= 20000u;
    }
    delay(n);
    wdt_feed();
}

static void enter_loader(u32 why)
{
    static const char key[16] = "usb_update_mode";
    volatile u8 *mb = (volatile u8 *)BOOT_MAILBOX;
    u32 i;
    __asm__ volatile("cli");
    STAT[1] = why;
    STAT[63] = 0x600DF00Du;
    if (!(R32(0x1EEE240u) & 1u)) R32(0x1EEE240u) = 0xE7u;
    R32(0x1EEE348u) = 0;
    for (i = 0; i < 16u; i++) mb[i] = (u8)key[i];
    p33_op(1, P3_PR_PWR, 0x10u);
    for (;;) { }
}

#include "tg_usb.c"

static void pin_out(u32 p, u32 bit, u32 v)
{
    u32 m = 1u << bit;
    if (v) PR(p, P_OUT) |= m;
    else   PR(p, P_OUT) &= ~m;
    PR(p, P_DIR) &= ~m;
}

static void pin_in(u32 p, u32 bit, u32 pu, u32 die)
{
    u32 m = 1u << bit;
    PR(p, P_DIR) |= m;
    PR(p, P_PD) &= ~m;
    if (pu)  PR(p, P_PU) |= m;
    else     PR(p, P_PU) &= ~m;
    if (die) PR(p, P_DIE) |= m;
    else     PR(p, P_DIE) &= ~m;
}

static void led_write(u32 w, u32 dl)
{
    int b;
    PR(PA, P_OUT) &= ~1u;
    delay(dl);
    for (b = 28; b >= 0; b--) {
        PR(PA, P_OUT) &= ~4u;
        delay(dl);
        if (w & (1u << b)) PR(PA, P_OUT) &= ~8u;
        else               PR(PA, P_OUT) |= 8u;
        delay(dl);
        PR(PA, P_OUT) |= 4u;
        delay(dl);
    }
    delay(dl);
    PR(PA, P_OUT) |= 1u;
}

static s32 adc_read(u32 ch)
{
    u32 t, v;
    ADC_CON = 0;
    if (WLA_CON0 & (1u << 14)) WLA_CON0 &= ~(1u << 14);
    ADC_CON = 0xF04Eu | ((ch & 0xFu) << 8);
    ADC_CON |= 0x10u;
    ADC_CON |= 0x40u;
    for (t = 0; t < 200000u; t++) if (ADC_CON & 0x80u) break;
    v = ADC_RES & 0x3FFu;
    ADC_CON = 0x40u;
    ADC_CON = 0;
    return t == 200000u ? -1 : (s32)v;
}

static void ring_encode(const u8 *rgb)
{
    u32 i, c, b;
    for (i = 0; i < 36u; i++) FX_RBUF[i] = 0;
    for (i = 0; i < NLED; i++) {
        u32 v3[3];
        v3[0] = rgb[i * 3 + 1];   /* GRB order */
        v3[1] = rgb[i * 3 + 0];
        v3[2] = rgb[i * 3 + 2];
        for (c = 0; c < 3u; c++)
            for (b = 0; b < 8u; b++)
                FX_RBUF[36u + i * 24u + c * 8u + b] = (v3[c] & (0x80u >> b)) ? 0x7Eu : 0x60u;
    }
}

static u32 i2s_poll(void)
{
    u8 p = CON2;
    u32 n = 0;
    if (p & 0x10u) { CON2 |= 1u; n = 1; }
    if (p & 0x20u) CON2 |= 2u;
    return n;
}

static u32 spi_time(u32 b)
{
    u32 k, h = 0, spin = 0;
    S_BAUD = b;
    for (k = 0; k < ZREP; k++) {
        S_CON |= S_PCLR;
        S_ADR = (u32)FX_ZBUF;
        S_CNT = ZLEN;
        while (!(S_CON & S_PND)) {
            h += i2s_poll();
            if ((++spin & 0xFFFFu) == 0) wdt_feed();
            if (h > 3000u || spin > 400000000u) return 0;
        }
    }
    return h ? h : 1u;
}

static void set_ring(u8 *rgb, u32 ring, u32 r, u32 g, u32 b)
{
    u32 i;
    for (i = ring * 3u; i < ring * 3u + 3u; i++) {
        rgb[i * 3 + 0] = (u8)r;
        rgb[i * 3 + 1] = (u8)g;
        rgb[i * 3 + 2] = (u8)b;
    }
}

static void ring_send_wait(const u8 *rgb)
{
    u32 spin = 0;
    ring_encode(rgb);
    S_CON |= S_PCLR;
    S_ADR = (u32)FX_RBUF;
    S_CNT = RLEN;
    while (!(S_CON & S_PND) && ++spin < 20000000u) { }
}

/* ------------------------------------------------------------------ hardware init & calibration */
static void hw_init(void)
{
    u32 i;
    pin_out(PA, 0, 1); pin_out(PA, 1, 1); pin_out(PA, 2, 1); pin_out(PA, 3, 1);
    led_write(0, 200u);
    PR(PA, P_OUT) &= ~2u;

    pin_out(PC, 6, 0); pin_out(PC, 7, 0); pin_out(PC, 8, 0);
    pin_in(PB, 1, 0, 0); pin_in(PC, 9, 0, 0);
    pin_in(PA, 10, 1, 1); pin_in(PH, 6, 1, 1); pin_in(PH, 8, 1, 1); pin_in(PH, 9, 1, 1);

    pin_out(PC, 0, 0); pin_out(PC, 10, 0); pin_out(PA, 9, 0);
    delay_fed(100000u);

    CON0 = 0; CON1 = 0; CON2 = 0; CON3 = 0;
    IOMAP_CON5 = (IOMAP_CON5 & ~0xC0u) | 0x40u;
    CON3 |= 3u;
    pin_out(PA, 4, 1);
    CON0 |= 0x100u;
    pin_out(PA, 6, 1);
    pin_out(PA, 5, 1);
    CON0 |= 0x80u;
    CON0 &= ~0x40u;
    ALEN = HALF;
    CON0 &= ~0x400u;
    CON0 &= ~0x200u;
    CLK_CON2 &= 0xFFFFF0FFu;
    CON3 &= ~0x1Cu;
    CON3 = (u8)((CON3 & 0x1Fu) | 0x80u);
    for (i = 0; i < 2u * HALF; i++) { FX_TXB[i] = 0; FX_RXB[i] = 0; }
    CON1 |= 1u << 0; CON1 |= 1u << 2;
    ADR0 = (u32)FX_TXB;
    pin_out(PA, 7, 1);
    CON1 &= ~(1u << 3);
    CON1 |= 1u << 4; CON1 |= 1u << 6;
    ADR1 = (u32)FX_RXB;
    PR(PA, P_DIR) |= 1u << 8;
    PR(PA, P_PD) &= ~(1u << 8);
    PR(PA, P_PU) |= 1u << 8;
    PR(PA, P_DIE) |= 1u << 8;
    CON1 |= 1u << 7;
    CON0 |= 0x800u;
    delay_fed(100000u);
    pin_out(PA, 9, 1);
    pin_out(PC, 0, 1);
}

static void hw_calibrate(struct engine_state *S)
{
    u32 i, mh, baud = 6u, mh2 = 0;
    for (i = 0; i < ZLEN; i++) FX_ZBUF[i] = 0;
    IOMAP_CON1 |= 0x10u;
    S_CON = 0x4021u;
    mh = spi_time(99u);
    S->spi_ok = (mh != 0);
    if (S->spi_ok) {
        u32 bp1 = (2u * 1355u + mh) / (2u * mh);
        if (bp1 < 1u) bp1 = 1u;
        if (bp1 > 256u) bp1 = 256u;
        baud = bp1 - 1u;
        mh2 = spi_time(baud);
    }
    S_BAUD = baud;
    STAT[8] = mh; STAT[9] = S->spi_ok; STAT[10] = baud; STAT[11] = mh2;

    {
        u32 h = 0, n = 0, spin = 0;
        while (!i2s_poll() && ++spin < 50000000u) { }
        while (h < 16u && n < 10000000u) {
            delay(64u);
            n++;
            h += i2s_poll();
            if ((n & 1023u) == 0) wdt_feed();
        }
        STAT[14] = n;
        S->ledd = (n * 96u + 23219u) / 23220u;
        if (S->ledd < 2u) S->ledd = 2u;
        if (S->ledd > 400u) S->ledd = 400u;
        STAT[33] = S->ledd;
    }

    if (S->spi_ok) {
        u32 r;
        for (r = 0; r < 5u; r++) {
            for (i = 0; i < NLED * 3u; i++) S->rgb[i] = 0;
            if (r < 4u) set_ring(S->rgb, r, 40u, 40u, 40u);
            ring_send_wait(S->rgb);
            delay_fed(400000u);
        }
    }
}

/* ------------------------------------------------------------------ bank engine */
static u16 active_ui_mask(const struct fx_bank *bk)
{
    u16 m = bk->knobs;
    if (bk->use_master) m |= (u16)KNOB_BIT(KNOB_MASTER);
    return m;
}

static void bank_activate(struct engine_state *S, u32 new_bank, u32 engage)
{
    struct fx_ctx *ctx = &S->ctx;
    const struct fx_bank *bk = &FX_BANKS[new_bank];
    u32 i, c;

    mem_zero(S->slot_state, FX_STATE_SIZE);
    ctx->state        = S->slot_state;
    ctx->ram_a        = (void *)FX_MEM_MAIN_ADDR;
    ctx->ram_b        = (void *)FX_MEM_AUX_ADDR;
    ctx->knob         = S->kv;
    ctx->knob_changed = bk->knobs;
    ctx->bank         = (u8)new_bank;
    ctx->bypassed     = engage ? 0u : 1u;
    for (i = 0; i < 4u; i++)
        for (c = 0; c < 3u; c++)
            ctx->rgb[i][c] = 0u;
    ctx->rgb[0][0]    = bk->rgb[0];
    ctx->rgb[0][1]    = bk->rgb[1];
    ctx->rgb[0][2]    = bk->rgb[2];
    ctx->popup_t      = 0;
    ctx->popup_seg    = 0;
    for (i = 0; i < 4u; i++) ctx->dbg[i] = 0;
    for (i = 0; i < 16u; i++) {
        S->klast_ctrl[i] = S->kv[i];
        S->kshown[i]     = S->kv[i];
    }
    S->show_t = 0;
    S->show_has_knob = 0u;

    wdt_feed();
    if (bk->init) bk->init(ctx);
    wdt_feed();
}

static void audio_process_block(struct engine_state *S, volatile s32 *rx, volatile s32 *tx, int have_rx)
{
    struct fx_ctx *ctx = &S->ctx;
    const struct fx_bank *bk = &FX_BANKS[ctx->bank];
    s32 dryL[FX_BLOCK_FRAMES], dryR[FX_BLOCK_FRAMES];
    s32 bufL[FX_BLOCK_FRAMES], bufR[FX_BLOCK_FRAMES];
    s32 m_tgt, w_tgt;
    u32 i;

    for (i = 0; i < FX_BLOCK_FRAMES; i++) {
        s32 in_s = have_rx ? (s24((u32)rx[2u * i]) >> 8) : 0;
        s32 ax = in_s < 0 ? -in_s : in_s;
        if (ax > S->peak_in) S->peak_in = ax;
        dryL[i] = bufL[i] = in_s;
        dryR[i] = bufR[i] = in_s;
    }

    if (!ctx->bypassed) {
        u16 chg = 0;
        for (i = 0; i < 15u; i++) {
            s32 df = (s32)S->kv[i] - (s32)S->klast_ctrl[i];
            if (df >= 8 || df <= -8) {
                chg |= (u16)(1u << i);
                S->klast_ctrl[i] = S->kv[i];
            }
        }
        ctx->knob_changed |= chg;
        if (bk->control) bk->control(ctx);
        ctx->knob_changed = 0;
        if (bk->process) bk->process(ctx, bufL, bufR, FX_BLOCK_FRAMES);
    } else if (S->wet_g > 256 && bk->process) {
        bk->process(ctx, bufL, bufR, FX_BLOCK_FRAMES);
    }

    m_tgt = bk->use_master ? ((s32)S->kv[KNOB_MASTER] * 8) : 4096;
    w_tgt = ctx->bypassed ? 0 : 4096;
    for (i = 0; i < FX_BLOCK_FRAMES; i++) {
        s32 wetL = bufL[i], wetR = bufR[i], outL, outR, pk, aL, aR;
        S->master_g += ((m_tgt << 8) - S->master_g) >> 7;
        S->wet_g    += ((w_tgt << 8) - S->wet_g) >> 7;

        if (bk->use_master) {
            s32 mg = S->master_g >> 8;
            wetL = mq12(wetL, mg);
            wetR = mq12(wetR, mg);
            aL = wetL < 0 ? -wetL : wetL;
            aR = wetR < 0 ? -wetR : wetR;
            pk = aL > aR ? aL : aR;
            if (!ctx->bypassed) {
                if (pk > S->peak_out) S->peak_out = pk;
                if (pk > 32767) { S->clips++; S->cliphold = 300u; }
            }
            wetL = soft_clip(wetL);
            wetR = soft_clip(wetR);
        } else if (!ctx->bypassed) {
            aL = wetL < 0 ? -wetL : wetL;
            aR = wetR < 0 ? -wetR : wetR;
            pk = aL > aR ? aL : aR;
            if (pk > S->peak_out) S->peak_out = pk;
            if (pk > 32767) { S->clips++; S->cliphold = 300u; }
        }

        {
            s32 wg = S->wet_g >> 8;
            outL = dryL[i] + mq12(wetL - dryL[i], wg);
            outR = dryR[i] + mq12(wetR - dryR[i], wg);
        }
        if (ctx->bypassed) {
            aL = outL < 0 ? -outL : outL;
            aR = outR < 0 ? -outR : outR;
            pk = aL > aR ? aL : aR;
            if (pk > S->peak_out) S->peak_out = pk;
        }

        usb_audio_push_mic(outL, outR);
        if (tg_usb.uac_spk_alt) {
            s32 pcL, pcR, dacL, dacR;
            usb_audio_pop_spk(&pcL, &pcR);
            dacL = soft_clip(outL + pcL);
            dacR = soft_clip(outR + pcR);
            tx[2u * i]      = clamp_s(dacL, 32767) * 256;
            tx[2u * i + 1u] = clamp_s(dacR, 32767) * 256;
        } else {
            tx[2u * i]      = clamp_s(outL, 32767) * 256;
            tx[2u * i + 1u] = clamp_s(outR, 32767) * 256;
        }
    }
}

static void scan_knobs(struct engine_state *S)
{
    s32 a3, a8;
    u32 k;
    u16 uimask;
    if ((S->halves & 1u) != 0 || S->adc_to > 64u) return;
    a3 = adc_read(3);
    a8 = adc_read(8);
    uimask = active_ui_mask(&FX_BANKS[S->ctx.bank]);
    for (k = 0; k < 2u; k++) {
        s32 v = k ? a8 : a3;
        u32 s = S->mux + k * 8u;
        if (v < 0) { S->adc_to++; continue; }
        S->adc_ok++;
        if (!(S->kseen & (1u << s))) { S->kf[s] = v * 16; S->kseen |= 1u << s; }
        else S->kf[s] += (v * 16 - S->kf[s]) >> 2;
        {
            u32 q10 = (u32)(S->kf[s] + 8) >> 4;
            if (q10 > 1023u) q10 = 1023u;
            S->kv[s] = (u16)q10;
        }
        if (S->halves > CAL_HALVES + 1u && s != 15u && (uimask & (u16)(1u << s))) {
            s32 df = (s32)S->kv[s] - (s32)S->kshown[s];
            if (df > 24 || df < -24) {
                S->kshown[s] = S->kv[s];
                S->show_t = SHOW_HALVES;
                S->show_slot = s;
                S->show_has_knob = 1u;
            }
        }
    }
    S->mux = (S->mux + 1u) & 7u;
    PR(PC, P_OUT) = (PR(PC, P_OUT) & ~(7u << 6)) | (S->mux << 6);
}

static void scan_footswitches(struct engine_state *S)
{
    u32 ia = PR(PA, P_IN), ih = PR(PH, P_IN), k, i;
    u32 raw[4];
    raw[0] = !((ia >> 10) & 1u);
    raw[1] = !((ih >> 9) & 1u);
    raw[2] = !((ih >> 8) & 1u);
    raw[3] = !((ih >> 6) & 1u);

    for (k = 0; k < 4u; k++) {
        u32 cur = (S->sw >> k) & 1u;
        if (raw[k] != cur) {
            if (++S->deb[k] >= 8u) {
                S->deb[k] = 0;
                S->sw ^= 1u << k;
                if (raw[k] && S->halves > CAL_HALVES && !S->ending)
                    S->presses[k]++;
            }
        } else {
            S->deb[k] = 0;
        }
    }

    if (!S->ctx.bypassed) S->on_halves[S->ctx.bank]++;

    if (S->halves > CAL_HALVES && !S->ending) {
        const struct fx_bank *bk = &FX_BANKS[S->ctx.bank];
        if (S->sw == 0u) {
            if (!S->combo_latched && !S->hold_fired && S->hold_cnt > 0u) {
                if (bk->on_tap) bk->on_tap(&S->ctx, S->single_btn);
                else if (S->single_btn == FX_BTN_A) S->ctx.bypassed ^= 1u;
            }
            S->combo_latched = 0u;
            S->combo_fired   = 0u;
            S->combo_cnt     = 0u;
            S->hold_cnt      = 0u;
            S->hold_fired    = 0u;
        } else if ((S->sw & (S->sw - 1u)) == 0u) {
            if (!S->combo_latched) {
                if (S->hold_cnt == 0u && !S->hold_fired) {
                    u32 b = 0u;
                    while (((S->sw >> b) & 1u) == 0u) b++;
                    S->single_btn = (u8)b;
                    S->hold_cnt = 1u;
                } else if (!S->hold_fired && ++S->hold_cnt >= HOLD_HALVES) {
                    if (!S->ctx.bypassed && bk->on_hold)
                        bk->on_hold(&S->ctx, S->single_btn);
                    S->hold_fired = 1u;
                }
            }
        } else {
            S->combo_latched = 1u;
            S->hold_cnt = 0u;
            if (S->sw == 3u && !S->combo_fired) {          /* A + B: Bank Up */
                if (++S->combo_cnt >= COMBO_WAIT) {
                    u32 nb = (S->ctx.bank + 1u) % FX_NUM_BANKS;
                    bank_activate(S, nb, 1u);
                    S->bank_switches++;
                    S->combo_fired = 1u;
                    S->ctx.popup_seg = FX_BANKS[nb].seg;
                    S->ctx.popup_t = 900u;
                }
            } else if (S->sw == 12u && !S->combo_fired) {  /* C + D: Bank Down */
                if (++S->combo_cnt >= COMBO_WAIT) {
                    u32 nb = (S->ctx.bank + FX_NUM_BANKS - 1u) % FX_NUM_BANKS;
                    bank_activate(S, nb, 1u);
                    S->bank_switches++;
                    S->combo_fired = 1u;
                    S->ctx.popup_seg = FX_BANKS[nb].seg;
                    S->ctx.popup_t = 900u;
                }
            } else {
                S->combo_cnt = 0u;
            }
        }
    }

    /* Escape hatch 3: A + D held for 2 s -> USB loader (silent) */
    if ((S->sw & 9u) == 9u && !S->ending) {
        if (++S->exit_h >= EXIT_HALVES) S->ending = 1u;
    } else {
        S->exit_h = 0;
    }

    /* Escape hatch 4: B + C held for 5 s -> deliberate hang test (watchdog escape) */
    if ((S->sw & 6u) == 6u && !S->ending) {
        if (++S->hang_h >= 3445u) {
            STAT[1] = 5;
            STAT[6] = S->halves;
            for (i = 0; i < 2u * HALF; i++) FX_TXB[i] = 0;
            __asm__ volatile("cli");
            for (;;) { }
        }
    } else {
        S->hang_h = 0;
    }
}

static void update_rings(struct engine_state *S)
{
    u32 i;
    if (S->busy) {
        if (S_CON & S_PND) { S->busy = 0; S->done++; }
        else if (++S->busy > 64u) { S->busy = 0; S->waits++; }
    }
    if (!S->spi_ok || S->busy || (S->halves & 3u) != 0) return;

    for (i = 0; i < NLED * 3u; i++) S->rgb[i] = 0;
    if (!S->ending) {
        if (S->ctx.bypassed) {
            const struct fx_bank *bk = &FX_BANKS[S->ctx.bank];
            u32 r = bk->rgb[0], g = bk->rgb[1], b = bk->rgb[2];
            r = r ? (r >> 3 ? r >> 3 : 4u) : 0u;
            g = g ? (g >> 3 ? g >> 3 : 4u) : 0u;
            b = b ? (b >> 3 ? b >> 3 : 4u) : 0u;
            set_ring(S->rgb, 0u, r, g, b);
        } else {
            for (i = 0; i < 4u; i++)
                set_ring(S->rgb, i, S->ctx.rgb[i][0], S->ctx.rgb[i][1], S->ctx.rgb[i][2]);
        }
    }
    ring_encode(S->rgb);
    S_CON |= S_PCLR;
    S_ADR = (u32)FX_RBUF;
    S_CNT = RLEN;
    S->busy = 1;
    S->sends++;
}

static void update_panel(struct engine_state *S)
{
    const struct fx_bank *bk = &FX_BANKS[S->ctx.bank];
    u32 w, seg, i;
    if (S->halves <= CAL_HALVES) w = 0;
    else if (S->ending) w = 1u << 25;
    else {
        if (S->ctx.popup_t) {
            S->ctx.popup_t--;
            S->show_t = 0;
            seg = S->ctx.popup_seg;
            if (S->show_has_knob) {
                w = (1u << SLOT_LIGHT[S->show_slot]) | (1u << 28) | (seg << 16);
            } else {
                u16 m = active_ui_mask(bk);
                w = (1u << 27) | (seg << 16);
                for (i = 0; i < 15u; i++) if (m & (u16)(1u << i)) w |= 1u << SLOT_LIGHT[i];
            }
            if (S->ctx.popup_t == 0u) S->show_has_knob = 0u;
        } else if (S->show_t) {
            S->show_t--;
            seg = DIG[(u32)S->kv[S->show_slot] * 10u / 1024u];
            w = (1u << SLOT_LIGHT[S->show_slot]) | (1u << 28) | (seg << 16);
            if (S->show_t == 0u) S->show_has_knob = 0u;
        } else {
            seg = S->ctx.bypassed ? SEG_DASH : bk->seg;
            if (S->cliphold) { S->cliphold--; seg |= SEG_DOT; }
            w = (1u << 27) | (seg << 16);
            if (!S->ctx.bypassed) {
                u16 m = active_ui_mask(bk);
                for (i = 0; i < 15u; i++) if (m & (u16)(1u << i)) w |= 1u << SLOT_LIGHT[i];
            }
        }
        if (S->exit_h ? ((S->halves >> 6) & 1u) : ((S->halves % 689u) < 48u)) w |= 1u << 25;
    }
    if (w != S->shown_w && S->halves - S->last_w >= 8u) {
        led_write(w, S->ledd);
        S->shown_w = w;
        S->last_w = S->halves;
        S->chain_writes++;
    }
}

/* ------------------------------------------------------------------ telemetry & entry */
static u32 boot_rst, boot_footA;

static void publish_status(struct engine_state *S)
{
    volatile u32 *o = STAT;
    u32 i;
    o[6]  = S->halves; o[7]  = S->wraps;
    o[16] = S->spins_min; o[17] = S->overruns; o[18] = S->spins_n ? S->spins_sum / S->spins_n : 0;
    o[19] = S->adc_ok; o[20] = S->adc_to;
    for (i = 0; i < 4u; i++) { o[21 + i] = S->presses[i]; o[80 + i] = S->on_halves[i]; }
    o[25] = S->sends; o[26] = S->done; o[27] = S->waits; o[28] = S->chain_writes;
    o[29] = (u32)S->peak_in; o[30] = (u32)S->peak_out; o[31] = S->clips;
    o[32] = S->ctx.bypassed ? 0u : (1u << S->ctx.bank);
    o[34] = S->rxhalves; o[35] = S->rxdead; o[36] = boot_rst; o[37] = boot_footA;
    o[38] = tg_usb.up | ((u32)tg_usb.config << 8)
          | ((u32)tg_usb.uac_spk_alt << 16) | ((u32)tg_usb.uac_mic_alt << 24);
    o[39] = tg_usb.setups; o[40] = tg_usb.idents;
    o[41] = tg_usb.rx_pkts; o[42] = tg_usb.tx_pkts; o[43] = tg_usb.resets;
    o[44] = tg_usb.retries; o[45] = tg_usb.tx_done;
    o[46] = (u32)S->ctx.bank | ((u32)S->ctx.bypassed << 4);
    o[47] = S->bank_switches;
    for (i = 0; i < 4u; i++) o[48 + i] = S->ctx.dbg[i];
    o[52] = tg_usb.uac_rx_pkts; o[53] = tg_usb.uac_tx_pkts;
    for (i = 0; i < 16u; i++) o[64 + i] = S->kv[i];
}

void tg_cstart(void)
{
    extern u32 _data_start[], _data_end[], _data_load[], _bss_start[], _bss_end[];
    u32 *s, *d, i, low = 0;
    u8 p3 = p33_read(P3_RST_SRC);

    /* Escape hatch 1: footswitch A (PA10) held at power-up */
    pin_in(PA, 10, 1, 1);
    for (i = 0; i < 16u; i++) {
        delay(20000u);
        if (!((PR(PA, P_IN) >> 10) & 1u)) low++;
    }
    STAT[0] = FW_MAGIC; STAT[2] = FW_VERSION; STAT[3] = p3; STAT[4] = low;
    if (low >= 14u) enter_loader(1);

    /* Escape hatch 2: last reset was our watchdog */
    if (p3 & 4u) enter_loader(2);

    wdt_arm(0x0C);
    snap(128);
    for (s = _data_load, d = _data_start; d < _data_end; s++, d++) *d = *s;
    for (d = _bss_start; d < _bss_end; d++) *d = 0;
    boot_rst = p3;
    boot_footA = low;

    {
        extern void tg_main(void);
        tg_main();
    }
    enter_loader(9);
}

void tg_main(void)
{
    struct engine_state *S = (struct engine_state *)FX_STATE;
    u32 i, idle = 0;

    for (i = 5; i < 128u; i++) STAT[i] = 0;
    for (i = 160; i < 256u; i++) STAT[i] = 0;
    STAT[1] = 0;

    mem_zero(S, sizeof(struct engine_state));
    for (i = 0; i < 16u; i++) S->kv[i] = 512u;
    S->spins_min = 0xFFFFFFFFu;
    S->shown_w = 0xFFFFFFFFu;
    S->ledd = 200u;

    hw_init();
    bank_activate(S, 0, 0);   /* boot silently on Bank 0 (Posthaze), bypassed */
    usb_start();
    snap(160);
    STAT[190] = tg_usb.up; STAT[191] = tg_usb.timeouts;
    hw_calibrate(S);

    for (;;) {
        u8 p = CON2;
        if (p & 0x10u) {
            CON2 |= 1u;
            if (!(p & 0x20u) && !S->rxdead && ++S->txonly > 64u) S->rxdead = 1;
        }
        if (!(S->rxdead ? (p & 0x10u) : (p & 0x20u))) {
            if ((++idle & 1023u) == 0) usb_poll();
            if ((idle & 0xFFFFu) == 0) wdt_feed();
            if (idle > IDLE_MAX) { STAT[5] = 1; enter_loader(3); }
            continue;
        }
        if (p & 0x20u) { CON2 |= 2u; S->txonly = 0; }

        u32 spins = idle;
        idle = 0;
        u32 hr = ((CON0 >> (S->rxdead ? 12 : 13)) & 1u) ^ 1u;
        volatile s32 *tx = FX_TXB + hr * HALF, *rx = FX_RXB + hr * HALF;
        int have_rx = (p & 0x20u) != 0;
        if (have_rx) S->rxhalves++;
        if (++S->halves == 0) S->wraps++;

        usb_poll();
        if (tg_usb.uboot_req && !S->ending) { S->ending = 3u; break; }
        if (!tg_usb.up && (S->halves % 689u) == 0) { tg_usb.retries++; usb_start(); }

        if (S->halves <= CAL_HALVES) {
            if (S->halves > 9u) S->i0sum += spins;
            for (i = 0; i < HALF; i++) tx[i] = 0;
            if (S->halves <= 8u || S->halves > CAL_HALVES) continue;
        } else {
            if (S->halves == CAL_HALVES + 1u) {
                for (i = 0; i < 16u; i++) { S->kshown[i] = S->kv[i]; S->klast_ctrl[i] = S->kv[i]; }
                S->master_g = ((s32)S->kv[KNOB_MASTER] * 8) << 8;
                S->ctx.knob_changed = FX_BANKS[S->ctx.bank].knobs;
                STAT[15] = S->i0sum / (CAL_HALVES - 9u);
            } else {
                if (spins < S->spins_min) S->spins_min = spins;
                S->spins_sum += spins;
                S->spins_n++;
                if (spins == 0) S->overruns++;
            }
            audio_process_block(S, rx, tx, have_rx);
            usb_poll();
            if (S->ending) break;
        }

        if (S->halves > 8u && S->halves <= CAL_HALVES) continue;
        scan_knobs(S);
        scan_footswitches(S);
        update_rings(S);
        update_panel(S);
        if ((S->halves & 63u) == 0) {
            wdt_feed();
            if ((S->halves & 511u) == 0) publish_status(S);
        }
    }

    publish_status(S);
    if (S->spi_ok) {
        for (i = 0; i < NLED * 3u; i++) S->rgb[i] = 0;
        ring_send_wait(S->rgb);
    }
    led_write(0, S->ledd);
    PR(PA, P_OUT) |= 2u;
    for (i = 0; i < 2u * HALF; i++) FX_TXB[i] = 0;
    usb_detach();
    delay_fed(600000u);
    enter_loader(S->ending == 3u ? 6u : 4u);
}
