/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 tankg-fx-base contributors
 *
 * tg_host.c: Host-side PC simulation harness for Tank-G FX C slots.
 * Runs as an isolated subprocess communicating over binary stdin/stdout pipes
 * using little-endian framing, matching firmware/main.c block-for-block.
 */
#include <windows.h>
#include "fx_api.h"

#define TGH_MAGIC_REQ   0x31484754u  /* 'TGH1' */
#define TGH_MAGIC_RSP   0x54474833u  /* 'TGH3' */

#define TGH_CMD_RESET   1u
#define TGH_CMD_PROCESS 2u
#define TGH_CMD_QUIT    3u

#define TGH_FLAG_USE_MASTER 1u
#define TGH_FLAG_ENGAGED    2u

#define TGH_MAX_FRAMES  65536u
#define TGH_MAX_EVENTS  4096u

extern const struct fx_bank TG_HOST_BANK;

#pragma pack(push, 1)
struct tgh_req {
    u32 magic;
    u32 cmd;
    u32 frames;
    u32 n_events;
    u32 flags;
    u32 rgb_packed;
    u16 knobs[16];
};

struct tgh_rsp {
    u32 magic;
    u32 frames;
    u32 bypassed;
    u32 clips;
    u32 peak_in;
    u32 peak_out;
    u8  rgb[3];
    u8  act_rgb[FX_MAX_ACTIONS * 3u];
    u8  pad;
    u32 popup;
    u32 dbg[4];
};
#pragma pack(pop)

/* Static arenas mirroring firmware/main.c layout */
static u32 g_state[FX_STATE_SIZE / 4u];
static u32 g_ram_a[FX_RAM_A_SIZE / 4u];
static u32 g_ram_b[FX_RAM_B_SIZE / 4u];
static u16 g_kv[16];
static u16 g_klast[16];

static u8  g_ev_buf[TGH_MAX_EVENTS];
static s16 g_in_buf[TGH_MAX_FRAMES];
static s16 g_out_buf[TGH_MAX_FRAMES * 2u];

static struct fx_ctx g_ctx;
static u32 g_use_master = 1u;
static s32 g_master_g = 4096 << 8;
static s32 g_wet_g = 4096 << 8;

static HANDLE g_h_in;
static HANDLE g_h_out;

static int read_exact(void *buf, u32 n)
{
    u8 *p = (u8 *)buf;
    u32 got = 0;
    while (got < n) {
        DWORD chunk = 0;
        if (!ReadFile(g_h_in, p + got, n - got, &chunk, NULL) || chunk == 0) {
            return 0;
        }
        got += (u32)chunk;
    }
    return 1;
}

static int write_exact(const void *buf, u32 n)
{
    const u8 *p = (const u8 *)buf;
    u32 sent = 0;
    while (sent < n) {
        DWORD chunk = 0;
        if (!WriteFile(g_h_out, p + sent, n - sent, &chunk, NULL) || chunk == 0) {
            return 0;
        }
        sent += (u32)chunk;
    }
    return 1;
}

static void send_rsp(u32 frames, u32 clips, u32 peak_in, u32 peak_out)
{
    struct tgh_rsp rsp;
    u32 i, c;
    rsp.magic    = TGH_MAGIC_RSP;
    rsp.frames   = frames;
    rsp.bypassed = (u32)g_ctx.bypassed;
    rsp.clips    = clips;
    rsp.peak_in  = peak_in;
    rsp.peak_out = peak_out;
    for (c = 0; c < 3u; c++) {
        rsp.rgb[c] = g_ctx.rgb[c];
    }
    for (i = 0; i < FX_MAX_ACTIONS; i++) {
        for (c = 0; c < 3u; c++) {
            rsp.act_rgb[i * 3u + c] = g_ctx.act_rgb[i][c];
        }
    }
    rsp.pad = 0u;
    rsp.popup = (u32)g_ctx.popup_seg | ((u32)g_ctx.popup_t << 16);
    for (i = 0; i < 4u; i++) {
        rsp.dbg[i] = g_ctx.dbg[i];
    }
    if (!write_exact(&rsp, (u32)sizeof(rsp))) {
        ExitProcess(3);
    }
    if (frames > 0u) {
        if (!write_exact(g_out_buf, frames * 2u * (u32)sizeof(s16))) {
            ExitProcess(3);
        }
    }
}

static void do_reset(const struct tgh_req *req)
{
    u32 i, c;
    s32 m_tgt, w_tgt;

    for (i = 0; i < 16u; i++) {
        g_kv[i] = req->knobs[i];
    }
    g_use_master = (req->flags & TGH_FLAG_USE_MASTER) ? 1u : 0u;

    /* Mirrors bank_activate() in firmware/main.c:362-394 */
    mem_zero(g_state, FX_STATE_SIZE);
    mem_zero(g_ram_a, FX_RAM_A_SIZE);
    mem_zero(g_ram_b, FX_RAM_B_SIZE);

    g_ctx.state        = g_state;
    g_ctx.ram_a        = g_ram_a;
    g_ctx.ram_b        = g_ram_b;
    g_ctx.knob         = g_kv;
    g_ctx.knob_changed = TG_HOST_BANK.slots[0].knobs;
    g_ctx.bank         = 0u;
    g_ctx.bypassed     = (req->flags & TGH_FLAG_ENGAGED) ? 0u : 1u;
    for (i = 0; i < FX_MAX_ACTIONS; i++) {
        for (c = 0; c < 3u; c++) {
            g_ctx.act_rgb[i][c] = 0u;
        }
    }
    g_ctx.rgb[0] = (u8)(req->rgb_packed & 0xFFu);
    g_ctx.rgb[1] = (u8)((req->rgb_packed >> 8) & 0xFFu);
    g_ctx.rgb[2] = (u8)((req->rgb_packed >> 16) & 0xFFu);
    g_ctx.popup_t   = 0u;
    g_ctx.popup_seg = 0u;
    for (i = 0; i < 4u; i++) {
        g_ctx.dbg[i] = 0u;
    }
    for (i = 0; i < 16u; i++) {
        g_klast[i] = g_kv[i];
    }

    if (TG_HOST_BANK.slots[0].init) {
        TG_HOST_BANK.slots[0].init(&g_ctx);
    }

    /* Start settled to target gain/wet so offline comparisons match bit-for-bit */
    m_tgt = g_use_master ? ((s32)g_kv[KNOB_MASTER] * 8) : 4096;
    w_tgt = g_ctx.bypassed ? 0 : 4096;
    g_master_g = m_tgt << 8;
    g_wet_g    = w_tgt << 8;

    send_rsp(0u, 0u, 0u, 0u);
}

static void process_one_block(const s16 *in_blk, s16 *out_blk,
                              u32 *io_clips, u32 *io_peak_in, u32 *io_peak_out)
{
    struct fx_ctx *ctx = &g_ctx;
    s32 dryL[FX_BLOCK_FRAMES], dryR[FX_BLOCK_FRAMES];
    s32 bufL[FX_BLOCK_FRAMES], bufR[FX_BLOCK_FRAMES];
    s32 m_tgt, w_tgt;
    u32 i;

    for (i = 0; i < FX_BLOCK_FRAMES; i++) {
        s32 in_s = (s32)in_blk[i];
        s32 ax = in_s < 0 ? -in_s : in_s;
        if ((u32)ax > *io_peak_in) *io_peak_in = (u32)ax;
        dryL[i] = bufL[i] = in_s;
        dryR[i] = bufR[i] = in_s;
    }

    /* Mirrors audio_process_block() in firmware/main.c:414-470 */
    if (!ctx->bypassed) {
        u16 chg = 0;
        for (i = 0; i < 15u; i++) {
            s32 df = (s32)g_kv[i] - (s32)g_klast[i];
            if (df >= 8 || df <= -8) {
                chg |= (u16)(1u << i);
                g_klast[i] = g_kv[i];
            }
        }
        ctx->knob_changed |= chg;
        if (TG_HOST_BANK.slots[0].control) TG_HOST_BANK.slots[0].control(ctx);
        ctx->knob_changed = 0;
        if (TG_HOST_BANK.slots[0].process) TG_HOST_BANK.slots[0].process(ctx, bufL, bufR, FX_BLOCK_FRAMES);
    } else if (g_wet_g > 256 && TG_HOST_BANK.slots[0].process) {
        TG_HOST_BANK.slots[0].process(ctx, bufL, bufR, FX_BLOCK_FRAMES);
    }

    m_tgt = g_use_master ? ((s32)g_kv[KNOB_MASTER] * 8) : 4096;
    w_tgt = ctx->bypassed ? 0 : 4096;
    for (i = 0; i < FX_BLOCK_FRAMES; i++) {
        s32 wetL = bufL[i], wetR = bufR[i], outL, outR, pk, aL, aR;
        g_master_g += ((m_tgt << 8) - g_master_g) >> 7;
        g_wet_g    += ((w_tgt << 8) - g_wet_g) >> 7;

        if (g_use_master) {
            s32 mg = g_master_g >> 8;
            wetL = mq12(wetL, mg);
            wetR = mq12(wetR, mg);
            aL = wetL < 0 ? -wetL : wetL;
            aR = wetR < 0 ? -wetR : wetR;
            pk = aL > aR ? aL : aR;
            if (!ctx->bypassed) {
                if ((u32)pk > *io_peak_out) *io_peak_out = (u32)pk;
                if (pk > 32767) (*io_clips)++;
            }
            wetL = soft_clip(wetL);
            wetR = soft_clip(wetR);
        } else if (!ctx->bypassed) {
            aL = wetL < 0 ? -wetL : wetL;
            aR = wetR < 0 ? -wetR : wetR;
            pk = aL > aR ? aL : aR;
            if ((u32)pk > *io_peak_out) *io_peak_out = (u32)pk;
            if (pk > 32767) (*io_clips)++;
        }

        {
            s32 wg = g_wet_g >> 8;
            outL = dryL[i] + mq12(wetL - dryL[i], wg);
            outR = dryR[i] + mq12(wetR - dryR[i], wg);
        }
        if (ctx->bypassed) {
            aL = outL < 0 ? -outL : outL;
            aR = outR < 0 ? -outR : outR;
            pk = aL > aR ? aL : aR;
            if ((u32)pk > *io_peak_out) *io_peak_out = (u32)pk;
        }

        out_blk[2u * i]      = (s16)clamp_s(outL, 32767);
        out_blk[2u * i + 1u] = (s16)clamp_s(outR, 32767);
    }
}

static void do_process(const struct tgh_req *req)
{
    u32 i;
    u32 clips = 0u, peak_in = 0u, peak_out = 0u;
    u32 offset;

    if ((req->frames % FX_BLOCK_FRAMES) != 0u || req->frames > TGH_MAX_FRAMES) {
        ExitProcess(2);
    }
    if (req->n_events > TGH_MAX_EVENTS) {
        ExitProcess(2);
    }
    if (req->n_events > 0u && !read_exact(g_ev_buf, req->n_events)) {
        ExitProcess(2);
    }
    if (req->frames > 0u && !read_exact(g_in_buf, req->frames * (u32)sizeof(s16))) {
        ExitProcess(2);
    }

    for (i = 0; i < 16u; i++) {
        g_kv[i] = req->knobs[i];
    }

    /* Apply registered action events (bytes = FX_ACT_* codes) */
    for (i = 0; i < req->n_events; i++) {
        u8 act = g_ev_buf[i];
        if (act == FX_ACT_BYPASS) {
            g_ctx.bypassed ^= 1u;
        } else if (act >= FX_ACT_CUSTOM_BASE) {
            u32 idx = (u32)(act - FX_ACT_CUSTOM_BASE);
            if (!g_ctx.bypassed && TG_HOST_BANK.slots[0].actions && idx < (u32)TG_HOST_BANK.slots[0].action_count && TG_HOST_BANK.slots[0].actions[idx]) {
                TG_HOST_BANK.slots[0].actions[idx](&g_ctx);
            }
        }
    }

    for (offset = 0; offset < req->frames; offset += FX_BLOCK_FRAMES) {
        process_one_block(g_in_buf + offset, g_out_buf + offset * 2u,
                          &clips, &peak_in, &peak_out);
    }

    send_rsp(req->frames, clips, peak_in, peak_out);
}

int main(void)
{
    struct tgh_req req;
    g_h_in  = GetStdHandle(STD_INPUT_HANDLE);
    g_h_out = GetStdHandle(STD_OUTPUT_HANDLE);

    if (g_h_in == INVALID_HANDLE_VALUE || g_h_out == INVALID_HANDLE_VALUE) {
        return 1;
    }

    for (;;) {
        if (!read_exact(&req, (u32)sizeof(req))) {
            return 0;
        }
        if (req.magic != TGH_MAGIC_REQ) {
            return 2;
        }
        if (req.cmd == TGH_CMD_RESET) {
            if (req.frames != 0u || req.n_events != 0u) {
                return 2;
            }
            do_reset(&req);
        } else if (req.cmd == TGH_CMD_PROCESS) {
            do_process(&req);
        } else if (req.cmd == TGH_CMD_QUIT) {
            return 0;
        } else {
            return 2;
        }
    }
}
