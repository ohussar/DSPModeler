# SPDX-License-Identifier: GPL-3.0-only
"""ganho (volume) com suavização  (protótipo Python de distortion.c)

Rode com:  python tgfx.py proto slots_py/distortion.py --tone 220 --out saida.wav
Depois de gostar do som, a versão em C (firmware/slots/distortion.c) faz exatamente a mesma conta.
"""
from tankgfx.fixed import *

USE_MASTER = True
KNOBS = ["VOLUME", "GAIN"]
DEFAULT_KNOBS = {"VOLUME": 512, "GAIN": 512}


STATE = {
    "x1": 0, "x2": 0,
    "y1": 0, "y2": 0,
}

B0 = 4046
B1 = -7968
B2 = 3934
A1 = -7968
A2 = 3884


def init(ctx):
    st = ctx.state
    st.target_q12 = 4096
    st.drive_q12 = 4096
    st.gain_x256 = 4096 << 8
    st.drive_x256 = 4096 << 8


def control(ctx):
    ctx.state.target_q12 = knob_q12(ctx, KNOB_VOLUME) << 1       # 0 .. ~2x
    ctx.state.drive_q12 = knob_q12(ctx, KNOB_GAIN) >> 1

def process(ctx, L, R, n):
    st = ctx.state
    for i in range(n):
        st.gain_x256 = glide8(st.gain_x256, st.target_q12, 7)    # suaviza o knob
        st.drive_x256 = glide8(st.drive_x256, st.drive_q12, 6)

        g = st.gain_x256 >> 8

        L[i], R[i] = eq_dip_lr(st, L[i], R[i], 850, -8, q=2.0)


        L[i] = mq15(clamp_s(mq12(mq12(L[i], g), st.drive_x256), 28576), 16384)
        R[i] = mq15(clamp_s(mq12(mq12(R[i], g), st.drive_x256), 28576), 16384)
