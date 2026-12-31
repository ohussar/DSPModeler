# SPDX-License-Identifier: GPL-3.0-only
"""efeito em branco (passa o áudio sem alterar)  (protótipo Python de bingus.c)

Rode com:  python tgfx.py proto slots_py/bingus.py --tone 220 --out saida.wav
Depois de gostar do som, a versão em C (firmware/slots/bingus.c) faz exatamente a mesma conta.
"""
from tankgfx.fixed import *

USE_MASTER = True
PEDAL_COLOR = "#c73286"
KNOBS = ["GAIN"]
SAMPLE_CEILING = 32767

KNOB_RANGES = {
    "GAIN": (0, 0.99, "q15"), # redução de slope. 0 não reduz, 1 reduz a diferença entre a sample passada
}
DEFAULT_KNOBS = {}


def init(ctx):
    st = ctx.state
    st.slope = q12(0.5)
    st.buf = zeros(2) # guardar a ultima sample da batch.

def control(ctx):
    st = ctx.state
    st.slope = knob_val(ctx, KNOB_GAIN)


def process(ctx, L, R, n):
    st = ctx.state
    for i in range(n):
        if(i > 0):
            prevL = L[i-1]
            prevR = R[i-1]
        else:
            prevL = st.buf[0]
            prevR = st.buf[1]
        diffL = prevL - L[i]
        diffR = prevR - R[i]
        L[i] = L[i] + mq15(diffL, st.slope)
        R[i] = R[i] + mq15(diffR, st.slope)

        
    st.buf[0] = L[n-1]
    st.buf[1] = R[n-1]