/* SPDX-License-Identifier: GPL-3.0-only
 * AUTO-GENERATED from slots_py/slots_py/overdrive_exemplo.py by tgfx.py
 * Do not edit manually; edit the .py file and run `python tgfx.py build`.
 */
#include "overdrive_exemplo.h"
#include "../fx_dsp.h"

struct overdrive_exemplo_state {
    s32 drive_target_q12;
    s32 drive_x256;
    s32 tone_target_q15;
    s32 tone_x256;
    s32 level_target_q12;
    s32 level_x256;
    s32 lp_left;
    s32 lp_right;
    s32 boost_on;
};
typedef char overdrive_exemplo_state_fits[(sizeof(struct overdrive_exemplo_state) <= FX_STATE_SIZE) ? 1 : -1];

void overdrive_exemplo_init(struct fx_ctx *ctx)
{
    struct overdrive_exemplo_state *st = (struct overdrive_exemplo_state *)ctx->state;
    st->drive_target_q12 = 6144;
    st->drive_x256 = (6144 << 8);
    st->tone_target_q15 = 18000;
    st->tone_x256 = (18000 << 8);
    st->level_target_q12 = 3072;
    st->level_x256 = (3072 << 8);
    st->lp_left = 0;
    st->lp_right = 0;
    st->boost_on = 0;
    ctx->rgb[0][0] = 64;
    ctx->rgb[0][1] = 20;
    ctx->rgb[0][2] = 0;
    ctx->rgb[1][0] = 0;
    ctx->rgb[1][1] = 0;
    ctx->rgb[1][2] = 0;
}

void overdrive_exemplo_control(struct fx_ctx *ctx)
{
    struct overdrive_exemplo_state *st = (struct overdrive_exemplo_state *)ctx->state;
    s32 curved = 0;
    s32 drive = 0;
    s32 gain_k = 0;
    s32 tone_k = 0;
    gain_k = (s32)fx_knob_q12(ctx, (u32)(KNOB_GAIN));
    drive = (4096 + (gain_k << 2));
    if (st->boost_on) {
        drive = (drive + (drive >> 1));
    }
    st->drive_target_q12 = drive;
    tone_k = (s32)ctx->knob[KNOB_TREBLE];
    curved = ((tone_k * tone_k) >> 10);
    st->tone_target_q15 = (1200 + ((curved * 28000) >> 10));
    st->level_target_q12 = (((s32)fx_knob_q12(ctx, (u32)(KNOB_VOLUME)) * 6144) >> 12);
}

void overdrive_exemplo_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames)
{
    struct overdrive_exemplo_state *st = (struct overdrive_exemplo_state *)ctx->state;
    s32 drive = 0;
    u32 i = 0;
    s32 level = 0;
    s32 sat_l = 0;
    s32 sat_r = 0;
    s32 tone = 0;
    for (i = 0; i < num_frames; i++) {
        st->drive_x256 = fx_glide8(st->drive_x256, st->drive_target_q12, (u32)(7));
        st->tone_x256 = fx_glide8(st->tone_x256, st->tone_target_q15, (u32)(7));
        st->level_x256 = fx_glide8(st->level_x256, st->level_target_q12, (u32)(7));
        drive = (st->drive_x256 >> 8);
        tone = (st->tone_x256 >> 8);
        level = (st->level_x256 >> 8);
        sat_l = soft_clip(mq12(left_buf[i], drive));
        sat_r = soft_clip(mq12(right_buf[i], drive));
        st->lp_left = ((st->lp_left) + mq15((sat_l) - (st->lp_left), (tone)));
        st->lp_right = ((st->lp_right) + mq15((sat_r) - (st->lp_right), (tone)));
        left_buf[i] = mq12(st->lp_left, level);
        right_buf[i] = mq12(st->lp_right, level);
    }
}

void overdrive_exemplo_on_tap(struct fx_ctx *ctx, u32 button)
{
    struct overdrive_exemplo_state *st = (struct overdrive_exemplo_state *)ctx->state;
    if (button == FX_BTN_A) {
        ctx->bypassed = (u8)((ctx->bypassed ^ 1));
    } else if (button == FX_BTN_B) {
        st->boost_on = (st->boost_on ^ 1);
        if (st->boost_on) {
            ctx->rgb[1][0] = 64;
            ctx->rgb[1][1] = 48;
            ctx->rgb[1][2] = 0;
        } else {
            ctx->rgb[1][0] = 0;
            ctx->rgb[1][1] = 0;
            ctx->rgb[1][2] = 0;
        }
    }
}

void overdrive_exemplo_on_hold(struct fx_ctx *ctx, u32 button)
{
    (void)ctx;
    (void)button;
}
