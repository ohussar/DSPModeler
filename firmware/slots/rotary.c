/* SPDX-License-Identifier: GPL-3.0-only
 * AUTO-GENERATED from slots_py/slots_py/rotary.py by tgfx.py
 * Do not edit manually; edit the .py file and run `python tgfx.py build`.
 */
#include "rotary.h"
#include "../fx_dsp.h"

#define BUFF_LEN (2048)
#define BUFF_MASK (2047)

struct rotary_state {
    u32 counter;
    s32 target_q12;
    s32 speed;
    s32 delay;
    s32 depth;
    s32 w;
};
typedef char rotary_state_fits[(sizeof(struct rotary_state) <= FX_STATE_SIZE) ? 1 : -1];

struct rotary_ram_a {
    s16 bufL[2048];
    s16 bufR[2048];
};
typedef char rotary_ram_a_fits[(sizeof(struct rotary_ram_a) <= FX_RAM_A_SIZE) ? 1 : -1];

void rotary_init(struct fx_ctx *ctx)
{
    struct rotary_state *st = (struct rotary_state *)ctx->state;
    struct rotary_ram_a *ram_a = (struct rotary_ram_a *)ctx->ram_a;
    st->target_q12 = 4096;
    st->speed = 1;
    st->delay = 1;
    st->depth = 100;
    fx_zero(ram_a->bufL, sizeof(ram_a->bufL));
    fx_zero(ram_a->bufR, sizeof(ram_a->bufR));
    st->counter = 0;
    st->w = 0;
}

void rotary_control(struct fx_ctx *ctx)
{
    struct rotary_state *st = (struct rotary_state *)ctx->state;
    st->target_q12 = ((s32)fx_knob_q12(ctx, (u32)(KNOB_VOLUME)) << 1);
    st->speed = fx_knob_map(ctx, KNOB_MOD_SPEED, 41, 131072);
    st->delay = fx_knob_map(ctx, KNOB_MOD_FX, 0, 2047);
    st->depth = fx_knob_map(ctx, KNOB_DLY_MIX, 0, 4096);
}

void rotary_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames)
{
    struct rotary_state *st = (struct rotary_state *)ctx->state;
    struct rotary_ram_a *ram_a = (struct rotary_ram_a *)ctx->ram_a;
    s32 Lbuff = 0;
    s32 Rbuff = 0;
    s32 c = 0;
    u32 i = 0;
    s32 l = 0;
    s32 r = 0;
    s32 s = 0;
    for (i = 0; i < num_frames; i++) {
        Lbuff = 0;
        Rbuff = 0;
        if (st->delay > 0) {
            r = ((st->w - st->delay) & BUFF_MASK);
            Lbuff = (ram_a->bufL[r] >> 1);
            Rbuff = (ram_a->bufR[r] >> 1);
            ram_a->bufL[st->w] = (s16)(clamp_s(left_buf[i], 32767));
            ram_a->bufR[st->w] = (s16)(clamp_s(right_buf[i], 32767));
            st->w = ((st->w + 1) & BUFF_MASK);
        }
        st->counter = (u32)((st->counter + (mq15(65536, st->speed) << 2)));
        s = mq12(fx_sin_q12((u32)(st->counter)), st->depth);
        c = mq12(fx_sin_q12((u32)((st->counter + 1073741824))), st->depth);
        l = mq12((c + 4096), 2048);
        r = mq12((s + 4096), 2048);
        left_buf[i] = mq12(mq12((left_buf[i] + Lbuff), st->target_q12), l);
        right_buf[i] = mq12(mq12((right_buf[i] + Rbuff), st->target_q12), r);
    }
}

void rotary_on_tap(struct fx_ctx *ctx, u32 button)
{
    if (button == FX_BTN_A) ctx->bypassed ^= 1u;
}

void rotary_on_hold(struct fx_ctx *ctx, u32 button)
{
    (void)ctx;
    (void)button;
}
