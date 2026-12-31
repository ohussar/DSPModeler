# SPDX-License-Identifier: GPL-3.0-only
"""ganho (volume) com suavização  (protótipo Python de rotary.c)
Rode com:  python tgfx.py proto slots_py/rotary.py --tone 220 --out saida.wav
Depois de gostar do som, a versão em C (firmware/slots/rotary.c) faz exatamente a mesma conta.
"""
from tankgfx.fixed import *

USE_MASTER = True
KNOBS = ["VOLUME", "MOD_SPEED", "MOD_FX", "DLY_MIX"]
KNOB_RANGES = {
    "MOD_SPEED" : (0.01, 32, "q12"),
    "MOD_FX": (0, 2047),
    "DLY_MIX": (0, 1, "q12")
}
STATE_TYPES = {"counter": "u32"}
DEFAULT_KNOBS = {"VOLUME": 512}

BUFF_LEN = 2048
BUFF_MASK = BUFF_LEN - 1

def init(ctx):
    st = ctx.state
    st.target_q12 = 4096
    st.speed = 1
    st.delay = 1
    st.depth = 100
    st.bufL = zeros(BUFF_LEN)
    st.bufR = zeros(BUFF_LEN)
    st.counter = 0
    st.w = 0

def control(ctx):
    ctx.state.target_q12 = knob_q12(ctx, KNOB_VOLUME) << 1     
    ctx.state.speed = knob_val(ctx, KNOB_MOD_SPEED) 
    ctx.state.delay = knob_val(ctx, KNOB_MOD_FX)
    ctx.state.depth = knob_val(ctx, KNOB_DLY_MIX)

def process(ctx, L, R, n):
    st = ctx.state
    for i in range(n):
        Lbuff = 0
        Rbuff = 0
        if(st.delay > 0):
            r = (st.w - st.delay) & (BUFF_MASK)
            Lbuff = st.bufL[r] >> 1
            Rbuff = st.bufR[r] >> 1
            st.bufL[st.w] = clamp_s(L[i], 32767)
            st.bufR[st.w] = clamp_s(R[i], 32767)
            st.w = (st.w + 1) & (BUFF_MASK)
        st.counter = u32(st.counter + (mq15(65536, st.speed) << 2))
        s = mq12(sin_q12(st.counter), st.depth)
        c = mq12(sin_q12(st.counter + 0x40000000), st.depth)
        l = mq12(c + q12(1), q12(0.5))
        r = mq12(s + q12(1), q12(0.5))
        L[i] = mq12(mq12(L[i] + Lbuff, st.target_q12), l)
        R[i] = mq12(mq12(R[i] + Rbuff, st.target_q12), r)