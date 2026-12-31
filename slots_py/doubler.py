# SPDX-License-Identifier: GPL-3.0-only
"""efeito em branco (passa o áudio sem alterar)  (protótipo Python de doubler.c)

Rode com:  python tgfx.py proto slots_py/doubler.py --tone 220 --out saida.wav
Depois de gostar do som, a versão em C (firmware/slots/doubler.c) faz exatamente a mesma conta.
"""
from tankgfx.fixed import *

USE_MASTER = True

SAMPLE_CEILING = 32767

KNOBS = ["MOD_FX", "MOD_SPEED", "VOLUME"]
DEFAULT_KNOBS = {}
KNOB_RANGES = {
    "MOD_FX": (-1, 1, "q12"),
    "MOD_SPEED": (5, 70),
    "VOLUME": (1, 16)
}

DEFAULT_KNOBS = {"VOLUME": 512, "MOD_FX": -1, "MOD_SPEED": 10 }

BUFF_LEN = 4096
BUFF_MASK = BUFF_LEN - 1


def init(ctx):
    st = ctx.state
    st.pan = -1
    st.buf = zeros(BUFF_LEN)
    st.delay = 1 
    st.detune = 1
    st.w = 0
    st.counter = 0
    st.phase = 0
    st.rate = 0
    st.depth = 0


def control(ctx):
    st = ctx.state
    st.pan = knob_val(ctx, KNOB_MOD_FX)
    st.delay = knob_range(ctx, KNOB_MOD_SPEED, ms_to_samples(5), ms_to_samples(70))
    st.detune = knob_range(ctx, KNOB_VOLUME, ms_to_samples(1), ms_to_samples(16))

FRAC_BITS = 16
FRAC_ONE = 1 << FRAC_BITS

def process(ctx, L, R, n):
    st = ctx.state

    for i in range(n):
        x = (L[i] >> 1) + (R[i] >> 1)

        # 1. Fixed tap (dry doubled voice)
        r1 = (st.w - st.delay) & BUFF_MASK
        val1 = st.buf[r1]

        # 2. Modulated tap using Q16.16 fixed-point counter
        int_offset = st.counter >> FRAC_BITS
        frac = st.counter & (FRAC_ONE - 1)

        idx0 = (st.w - st.delay - int_offset) & BUFF_MASK
        idx1 = (idx0 - 1) & BUFF_MASK  # Next older sample

        # Linear interpolation between idx0 and idx1
        s0 = st.buf[idx0]
        s1 = st.buf[idx1]
        val2 = s0 + (((s1 - s0) * frac) >> FRAC_BITS)

        # Write new sample
        st.buf[st.w] = clamp_s(x, SAMPLE_CEILING)
        st.w = (st.w + 1) & BUFF_MASK

        # 3. Slow triangle LFO (e.g., rate = 200 gives ~1.5 Hz sweep over 32 samples)
        if st.phase == 0:
            st.counter += st.rate
            if st.counter >= (st.depth << FRAC_BITS):
                st.phase = 1
        else:
            st.counter -= st.rate
            if st.counter <= 0:
                st.phase = 0

        doubler_sample = (val1 >> 1) + (val2 >> 1)
        percent_left = mq12(q12(1) - st.pan, q12(0.5))
        percent_right = mq12(st.pan + q12(1), q12(0.5))
        

        L[i] = mq12(x, percent_left) + mq12(doubler_sample, percent_right)
        R[i] = mq12(x, percent_right) + mq12(doubler_sample, percent_left)

