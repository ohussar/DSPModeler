/* SPDX-License-Identifier: GPL-3.0-only
 * AUTO-GENERATED from slots_py/slots_py/distortion.py by tgfx.py
 * Do not edit manually; edit the .py file and run `python tgfx.py build`.
 */
#include "distortion.h"
#include "../fx_dsp.h"

struct distortion_state {
    s32 target_q12;
    s32 gain_x256;
};
typedef char distortion_state_fits[(sizeof(struct distortion_state) <= FX_STATE_SIZE) ? 1 : -1];

void distortion_init(struct fx_ctx *ctx)
{
    struct distortion_state *st = (struct distortion_state *)ctx->state;
    st->target_q12 = 4096;
    st->gain_x256 = (4096 << 8);
}

void distortion_control(struct fx_ctx *ctx)
{
    struct distortion_state *st = (struct distortion_state *)ctx->state;
    st->target_q12 = ((s32)fx_knob_q12(ctx, (u32)(KNOB_VOLUME)) << 1);
}

void distortion_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames)
{
    struct distortion_state *st = (struct distortion_state *)ctx->state;
    s32 g = 0;
    u32 i = 0;
    for (i = 0; i < num_frames; i++) {
        st->gain_x256 = fx_glide8(st->gain_x256, st->target_q12, (u32)(7));
        g = (st->gain_x256 >> 8);
        left_buf[i] = soft_clip(mq12(left_buf[i], g));
        right_buf[i] = soft_clip(mq12(right_buf[i], g));
    }
}

void distortion_on_tap(struct fx_ctx *ctx, u32 button)
{
    if (button == FX_BTN_A) ctx->bypassed ^= 1u;
}

void distortion_on_hold(struct fx_ctx *ctx, u32 button)
{
    (void)ctx;
    (void)button;
}
