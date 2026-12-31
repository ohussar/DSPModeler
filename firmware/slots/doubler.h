/* SPDX-License-Identifier: GPL-3.0-only
 * AUTO-GENERATED from slots_py/slots_py/doubler.py by tgfx.py
 * Do not edit manually; edit the .py file and run `python tgfx.py build`.
 */
#ifndef DOUBLER_H
#define DOUBLER_H

#include "../fx_api.h"

#define DOUBLER_RAM_A_BYTES 8192u
#define DOUBLER_RAM_B_BYTES 0u
#define DOUBLER_KNOBS ( KNOB_BIT(KNOB_MOD_FX) | KNOB_BIT(KNOB_MOD_SPEED) | KNOB_BIT(KNOB_VOLUME) )

void doubler_init(struct fx_ctx *ctx);
void doubler_control(struct fx_ctx *ctx);
void doubler_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames);
void doubler_on_tap(struct fx_ctx *ctx, u32 button);
void doubler_on_hold(struct fx_ctx *ctx, u32 button);

#endif
