/* SPDX-License-Identifier: GPL-3.0-only
 * AUTO-GENERATED from slots_py/slots_py/distortion.py by tgfx.py
 * Do not edit manually; edit the .py file and run `python tgfx.py build`.
 */
#include "distortion.h"
#include "../fx_dsp.h"

struct distortion_state {
    s32 drive_q12;
    s32 drive_x256;
    s32 low_pass_q15;
    s32 lp;
    s32 frequency;
    s32 octave_on;
    u32 _eq0_key;
    struct fx_biquad _eq0;
};
typedef char distortion_state_fits[(sizeof(struct distortion_state) <= FX_STATE_SIZE) ? 1 : -1];

void distortion_init(struct fx_ctx *ctx)
{
    struct distortion_state *st = (struct distortion_state *)ctx->state;
    st->drive_q12 = 4096;
    st->drive_x256 = (4096 << 8);
    st->low_pass_q15 = 4096;
    st->lp = 4096;
    st->frequency = 4096;
    st->octave_on = 0;
}

void distortion_control(struct fx_ctx *ctx)
{
    struct distortion_state *st = (struct distortion_state *)ctx->state;
    st->drive_q12 = ((s32)fx_knob_q12(ctx, (u32)(KNOB_GAIN)) >> 1);
    st->low_pass_q15 = (1400 + (((s32)fx_knob_q12(ctx, (u32)(KNOB_TREBLE)) * 26000) >> 12));
    st->frequency = (400 + mq12((s32)fx_knob_q12(ctx, (u32)(KNOB_MIDDLE)), 800));
}

void distortion_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames)
{
    struct distortion_state *st = (struct distortion_state *)ctx->state;
    s32 d = 0;
    u32 i = 0;
    s32 y = 0;
    for (i = 0; i < num_frames; i++) {
        st->drive_x256 = fx_glide8(st->drive_x256, st->drive_q12, (u32)(6));
        d = st->drive_x256;
        st->lp = ((st->lp) + mq15((left_buf[i]) - (st->lp), (st->low_pass_q15)));
        {
            u32 _eq_f = (u32)(st->frequency);
            s32 _eq_g = (s32)(3);
            u32 _eq_q = (u32)(20u);
            u32 _eq_k = (_eq_f << 16) ^ (((u32)(_eq_g + 128) & 0xFFu) << 8) ^ _eq_q;
            s32 _eq_l = st->lp;
            s32 _eq_r = st->lp;
            if (st->_eq0_key != _eq_k) {
                st->_eq0_key = _eq_k;
                fx_biquad_peaking(&st->_eq0, _eq_f, _eq_g, _eq_q);
            }
            fx_biquad_process_lr(&st->_eq0, &_eq_l, &_eq_r);
            left_buf[i] = _eq_l;
            right_buf[i] = _eq_r;
        }
        y = mq15(clamp_s(mq12(st->lp, d), 28576), 16384);
        if (st->octave_on) {
            y = fx_abs(y);
        }
        left_buf[i] = y;
        right_buf[i] = y;
    }
}

void distortion_on_tap(struct fx_ctx *ctx, u32 button)
{
    struct distortion_state *st = (struct distortion_state *)ctx->state;
    if (button == FX_BTN_B) {
        st->octave_on ^= 1;
        if (st->octave_on) {
            ctx->rgb[1][0] = 64;
            ctx->rgb[1][1] = 24;
            ctx->rgb[1][2] = 0;
        } else {
            ctx->rgb[1][0] = 0;
            ctx->rgb[1][1] = 0;
            ctx->rgb[1][2] = 0;
        }
    }
}

void distortion_on_hold(struct fx_ctx *ctx, u32 button)
{
    (void)ctx;
    (void)button;
}
