/* SPDX-License-Identifier: GPL-3.0-only
 * AUTO-GENERATED from slots_py/slots_py/doubler.py by tgfx.py
 * Do not edit manually; edit the .py file and run `python tgfx.py build`.
 */
#include "doubler.h"
#include "../fx_dsp.h"

#define SAMPLE_CEILING (32767)
#define BUFF_LEN (4096)
#define BUFF_MASK (4095)
#define FRAC_BITS (16)
#define FRAC_ONE (65536)

struct doubler_state {
    s32 pan;
    s32 delay;
    s32 detune;
    s32 w;
    s32 counter;
    s32 phase;
    s32 rate;
    s32 depth;
};
typedef char doubler_state_fits[(sizeof(struct doubler_state) <= FX_STATE_SIZE) ? 1 : -1];

struct doubler_ram_a {
    s16 buf[4096];
};
typedef char doubler_ram_a_fits[(sizeof(struct doubler_ram_a) <= FX_RAM_A_SIZE) ? 1 : -1];

void doubler_init(struct fx_ctx *ctx)
{
    struct doubler_state *st = (struct doubler_state *)ctx->state;
    struct doubler_ram_a *ram_a = (struct doubler_ram_a *)ctx->ram_a;
    st->pan = (-(1));
    fx_zero(ram_a->buf, sizeof(ram_a->buf));
    st->delay = 1;
    st->detune = 1;
    st->w = 0;
    st->counter = 0;
    st->phase = 0;
    st->rate = 0;
    st->depth = 0;
}

void doubler_control(struct fx_ctx *ctx)
{
    struct doubler_state *st = (struct doubler_state *)ctx->state;
    st->pan = fx_knob_map(ctx, KNOB_MOD_FX, -4096, 4096);
    st->delay = fx_knob_map(ctx, (u32)(KNOB_MOD_SPEED), 220, 3087);
    st->detune = fx_knob_map(ctx, (u32)(KNOB_VOLUME), 44, 706);
}

void doubler_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames)
{
    struct doubler_state *st = (struct doubler_state *)ctx->state;
    struct doubler_ram_a *ram_a = (struct doubler_ram_a *)ctx->ram_a;
    s32 doubler_sample = 0;
    s32 frac = 0;
    u32 i = 0;
    s32 idx0 = 0;
    s32 idx1 = 0;
    s32 int_offset = 0;
    s32 percent_left = 0;
    s32 percent_right = 0;
    s32 r1 = 0;
    s32 s0 = 0;
    s32 s1 = 0;
    s32 val1 = 0;
    s32 val2 = 0;
    s32 x = 0;
    for (i = 0; i < num_frames; i++) {
        x = ((left_buf[i] >> 1) + (right_buf[i] >> 1));
        r1 = ((st->w - st->delay) & BUFF_MASK);
        val1 = ram_a->buf[r1];
        int_offset = (st->counter >> FRAC_BITS);
        frac = (st->counter & (FRAC_ONE - 1));
        idx0 = (((st->w - st->delay) - int_offset) & BUFF_MASK);
        idx1 = ((idx0 - 1) & BUFF_MASK);
        s0 = ram_a->buf[idx0];
        s1 = ram_a->buf[idx1];
        val2 = (s0 + (((s1 - s0) * frac) >> FRAC_BITS));
        ram_a->buf[st->w] = (s16)(clamp_s(x, SAMPLE_CEILING));
        st->w = ((st->w + 1) & BUFF_MASK);
        if (st->phase == 0) {
            st->counter += st->rate;
            if (st->counter >= (st->depth << FRAC_BITS)) {
                st->phase = 1;
            }
        } else {
            st->counter -= st->rate;
            if (st->counter <= 0) {
                st->phase = 0;
            }
        }
        doubler_sample = ((val1 >> 1) + (val2 >> 1));
        percent_left = mq12((4096 - st->pan), 2048);
        percent_right = mq12((st->pan + 4096), 2048);
        left_buf[i] = (mq12(x, percent_left) + mq12(doubler_sample, percent_right));
        right_buf[i] = (mq12(x, percent_right) + mq12(doubler_sample, percent_left));
    }
}

void doubler_on_tap(struct fx_ctx *ctx, u32 button)
{
    if (button == FX_BTN_A) ctx->bypassed ^= 1u;
}

void doubler_on_hold(struct fx_ctx *ctx, u32 button)
{
    (void)ctx;
    (void)button;
}
