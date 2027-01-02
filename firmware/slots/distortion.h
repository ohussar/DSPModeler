/* SPDX-License-Identifier: GPL-3.0-only
 * AUTO-GENERATED from slots_py/slots_py/distortion.py by tgfx.py
 * Do not edit manually; edit the .py file and run `python tgfx.py build`.
 */
#ifndef DISTORTION_H
#define DISTORTION_H

#include "../fx_api.h"

#define DISTORTION_RAM_A_BYTES 0u
#define DISTORTION_RAM_B_BYTES 0u
#define DISTORTION_KNOBS ( KNOB_BIT(KNOB_GAIN) | KNOB_BIT(KNOB_TREBLE) | KNOB_BIT(KNOB_MIDDLE) )

#define DISTORTION_ACTIONS(X) \
    X(octave, "Octave (abs)", distortion_act_octave)

void distortion_init(struct fx_ctx *ctx);
void distortion_control(struct fx_ctx *ctx);
void distortion_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames);
void distortion_act_octave(struct fx_ctx *ctx);

#endif
