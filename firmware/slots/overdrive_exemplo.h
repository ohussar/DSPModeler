/* SPDX-License-Identifier: GPL-3.0-only
 * AUTO-GENERATED from slots_py/slots_py/overdrive_exemplo.py by tgfx.py
 * Do not edit manually; edit the .py file and run `python tgfx.py build`.
 *
 * Mapa de knobs:
 *   - KNOB_TYPE : Modo
 *   - KNOB_GAIN : Drive
 *   - KNOB_VOLUME : Saída
 */
#ifndef OVERDRIVE_EXEMPLO_H
#define OVERDRIVE_EXEMPLO_H

#include "../fx_api.h"

#define OVERDRIVE_EXEMPLO_RAM_A_BYTES 0u
#define OVERDRIVE_EXEMPLO_RAM_B_BYTES 0u
#define OVERDRIVE_EXEMPLO_KNOBS ( KNOB_BIT(KNOB_TYPE) | KNOB_BIT(KNOB_GAIN) | KNOB_BIT(KNOB_VOLUME) )

void overdrive_exemplo_init(struct fx_ctx *ctx);
void overdrive_exemplo_control(struct fx_ctx *ctx);
void overdrive_exemplo_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames);
void overdrive_exemplo_on_tap(struct fx_ctx *ctx, u32 button);
void overdrive_exemplo_on_hold(struct fx_ctx *ctx, u32 button);

#endif
