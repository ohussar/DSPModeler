/* SPDX-License-Identifier: GPL-3.0-only
 * AUTO-GENERATED from slots_py/slots_py/rotary.py by tgfx.py
 * Do not edit manually; edit the .py file and run `python tgfx.py build`.
 */
#ifndef ROTARY_H
#define ROTARY_H

#include "../fx_api.h"

#define ROTARY_RAM_A_BYTES 8192u
#define ROTARY_RAM_B_BYTES 0u
#define ROTARY_KNOBS ( KNOB_BIT(KNOB_VOLUME) | KNOB_BIT(KNOB_MOD_SPEED) | KNOB_BIT(KNOB_MOD_FX) | KNOB_BIT(KNOB_DLY_MIX) )

void rotary_init(struct fx_ctx *ctx);
void rotary_control(struct fx_ctx *ctx);
void rotary_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames);
void rotary_on_tap(struct fx_ctx *ctx, u32 button);
void rotary_on_hold(struct fx_ctx *ctx, u32 button);

#endif
