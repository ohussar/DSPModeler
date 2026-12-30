/* SPDX-License-Identifier: GPL-3.0-only
 * AUTO-GENERATED from slots_py/slots_py/overdrive_exemplo.py by tgfx.py
 * Do not edit manually; edit the .py file and run `python tgfx.py build`.
 */
#include "overdrive_exemplo.h"
#include "../fx_dsp.h"

struct overdrive_exemplo_state {
    s32 modo;
    s32 drive;
    s32 vol;
    u8 _snap_type;
};
typedef char overdrive_exemplo_state_fits[(sizeof(struct overdrive_exemplo_state) <= FX_STATE_SIZE) ? 1 : -1];

void overdrive_exemplo_init(struct fx_ctx *ctx)
{
    (void)ctx;
}

void overdrive_exemplo_control(struct fx_ctx *ctx)
{
    struct overdrive_exemplo_state *st = (struct overdrive_exemplo_state *)ctx->state;
    st->modo = fx_knob_snap(ctx, KNOB_TYPE, 0, 3, &st->_snap_type);
    st->drive = fx_knob_map(ctx, KNOB_GAIN, 4096, 20480);
    st->vol = fx_knob_map(ctx, KNOB_VOLUME, 0, 6144);
}

void overdrive_exemplo_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames)
{
    struct overdrive_exemplo_state *st = (struct overdrive_exemplo_state *)ctx->state;
    u32 i = 0;
    s32 x = 0;
    s32 y = 0;
    for (i = 0; i < num_frames; i++) {
        x = mq12(left_buf[i], st->drive);
        if (st->modo == 1) {
            x = soft_clip(x);
        } else if (st->modo == 2) {
            x = clamp_s(x, 12000);
        } else if (st->modo == 3) {
            x = fx_abs(x);
        }
        y = clamp_s(mq12(x, st->vol), 32767);
        left_buf[i] = y;
        right_buf[i] = y;
    }
}

void overdrive_exemplo_on_tap(struct fx_ctx *ctx, u32 button)
{
    if (button == FX_BTN_A) ctx->bypassed ^= 1u;
}

void overdrive_exemplo_on_hold(struct fx_ctx *ctx, u32 button)
{
    (void)ctx;
    (void)button;
}
