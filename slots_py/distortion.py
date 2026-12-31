# SPDX-License-Identifier: GPL-3.0-only
"""ganho (volume) com suavização  (protótipo Python de distortion.c)

Rode com:  python tgfx.py proto slots_py/distortion.py --tone 220 --out saida.wav
Depois de gostar do som, a versão em C (firmware/slots/distortion.c) faz exatamente a mesma conta.
"""
from tankgfx.fixed import *

USE_MASTER = True
KNOBS = ["GAIN", "TREBLE", "MIDDLE"]
BUTTON_LABELS = {"tap_b": "Octave (abs)"}
DEFAULT_KNOBS = {"GAIN": 512, "MIDDLE": 512}

def init(ctx):
    st = ctx.state
    st.drive_q12 = 4096
    st.drive_x256 = 4096 << 8
    st.low_pass_q15 = 4096
    st.lp = 4096
    st.frequency = 4096
    st.octave_on = 0

def on_tap(ctx, button):
    st = ctx.state
    if button == FX_BTN_B:
        st.octave_on ^= 1
        if st.octave_on:
            ctx.rgb[1][0] = 64
            ctx.rgb[1][1] = 24
            ctx.rgb[1][2] = 0
        else:
            ctx.rgb[1][0] = 0
            ctx.rgb[1][1] = 0
            ctx.rgb[1][2] = 0

def control(ctx):
    ctx.state.drive_q12 = knob_q12(ctx, KNOB_GAIN) >> 1
    ctx.state.low_pass_q15 = 1400 + ((knob_q12(ctx, KNOB_TREBLE) * 26000) >> 12)
    ctx.state.frequency = 400 + mq12(knob_q12(ctx, KNOB_MIDDLE), 800)

def process(ctx, L, R, n):
    st = ctx.state
    for i in range(n):
        st.drive_x256 = glide8(st.drive_x256, st.drive_q12, 6)
        d = st.drive_x256
        st.lp = lp_next(st.lp, L[i], st.low_pass_q15)
        L[i], R[i] = eq_dip_lr(st, st.lp, st.lp, st.frequency, 3, q=2.0)
        y = mq15(clamp_s(mq12(st.lp, d), 28576), 16384)
        if st.octave_on:
            y = abs(y)
        L[i] = y
        R[i] = y




