/* SPDX-License-Identifier: GPL-3.0-only
 * AUTO-GENERATED from slots_py/slots_py/bingus.py by tgfx.py
 * Do not edit manually; edit the .py file and run `python tgfx.py build`.
 */
#include "bingus.h"
#include "../fx_dsp.h"

#define SAMPLE_CEILING (32767)

struct bingus_state {
    s32 slope;
};
typedef char bingus_state_fits[(sizeof(struct bingus_state) <= FX_STATE_SIZE) ? 1 : -1];

struct bingus_ram_a {
    s16 buf[2];
};
typedef char bingus_ram_a_fits[(sizeof(struct bingus_ram_a) <= FX_RAM_A_SIZE) ? 1 : -1];

void bingus_init(struct fx_ctx *ctx)
{
    struct bingus_state *st = (struct bingus_state *)ctx->state;
    struct bingus_ram_a *ram_a = (struct bingus_ram_a *)ctx->ram_a;
    st->slope = 2048;
    fx_zero(ram_a->buf, sizeof(ram_a->buf));
}

void bingus_control(struct fx_ctx *ctx)
{
    struct bingus_state *st = (struct bingus_state *)ctx->state;
    st->slope = fx_knob_map(ctx, KNOB_GAIN, 0, 32440);
}

void bingus_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames)
{
    struct bingus_state *st = (struct bingus_state *)ctx->state;
    struct bingus_ram_a *ram_a = (struct bingus_ram_a *)ctx->ram_a;
    s32 diffL = 0;
    s32 diffR = 0;
    u32 i = 0;
    s32 prevL = 0;
    s32 prevR = 0;
    for (i = 0; i < num_frames; i++) {
        if (i > 0) {
            prevL = left_buf[(i - 1)];
            prevR = right_buf[(i - 1)];
        } else {
            prevL = ram_a->buf[0];
            prevR = ram_a->buf[1];
        }
        diffL = (prevL - left_buf[i]);
        diffR = (prevR - right_buf[i]);
        left_buf[i] = (left_buf[i] + mq15(diffL, st->slope));
        right_buf[i] = (right_buf[i] + mq15(diffR, st->slope));
    }
    ram_a->buf[0] = (s16)(left_buf[(num_frames - 1)]);
    ram_a->buf[1] = (s16)(right_buf[(num_frames - 1)]);
}

void bingus_on_tap(struct fx_ctx *ctx, u32 button)
{
    if (button == FX_BTN_A) ctx->bypassed ^= 1u;
}

void bingus_on_hold(struct fx_ctx *ctx, u32 button)
{
    (void)ctx;
    (void)button;
}
