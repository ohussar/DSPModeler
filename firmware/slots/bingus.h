/* SPDX-License-Identifier: GPL-3.0-only
 * AUTO-GENERATED from slots_py/slots_py/bingus.py by tgfx.py
 * Do not edit manually; edit the .py file and run `python tgfx.py build`.
 */
#ifndef BINGUS_H
#define BINGUS_H

#include "../fx_api.h"

#define BINGUS_RAM_A_BYTES 4u
#define BINGUS_RAM_B_BYTES 0u
#define BINGUS_KNOBS ( KNOB_BIT(KNOB_GAIN) )

void bingus_init(struct fx_ctx *ctx);
void bingus_control(struct fx_ctx *ctx);
void bingus_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames);
void bingus_on_tap(struct fx_ctx *ctx, u32 button);
void bingus_on_hold(struct fx_ctx *ctx, u32 button);

#endif
