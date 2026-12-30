# SPDX-License-Identifier: GPL-3.0-only
"""Exemplo de slot em Python: Overdrive suave com controle de Tone (passa-baixa) e Volume.

Este arquivo funciona de duas formas:
  1. No PC (simulação WAV):   python tgfx.py proto slots_py/overdrive_exemplo.py --tone 220 --out od.wav
  2. Na pedaleira (via C):    python tgfx.py assign 3 overdrive_exemplo --seg o --rgb 64,20,0
                              python tgfx.py build --fsim
"""
from tankgfx.fixed import *

USE_MASTER = True
KNOBS = ["GAIN", "TREBLE", "VOLUME"]
DEFAULT_KNOBS = {"GAIN": 650, "TREBLE": 600, "VOLUME": 550}

STATE = {
    "drive_target_q12": 4096,
    "drive_x256": 4096 << 8,
    "tone_target_q15": 18000,
    "tone_x256": 18000 << 8,
    "level_target_q12": 4096,
    "level_x256": 4096 << 8,
    "lp_left": 0,
    "lp_right": 0,
    "boost_on": 0,
}


def init(ctx):
    st = ctx.state
    st.drive_target_q12 = 6144
    st.drive_x256 = 6144 << 8
    st.tone_target_q15 = 18000
    st.tone_x256 = 18000 << 8
    st.level_target_q12 = 3072
    st.level_x256 = 3072 << 8
    st.lp_left = 0
    st.lp_right = 0
    st.boost_on = 0
    ctx.rgb[0][0] = 64
    ctx.rgb[0][1] = 20
    ctx.rgb[0][2] = 0
    ctx.rgb[1][0] = 0
    ctx.rgb[1][1] = 0
    ctx.rgb[1][2] = 0


def control(ctx):
    st = ctx.state
    gain_k = knob_q12(ctx, KNOB_GAIN)
    # 1.0x .. ~5.0x (+ extra de ~1.5x se boost no botão B estiver ligado)
    drive = 4096 + (gain_k << 2)
    if st.boost_on:
        drive = drive + (drive >> 1)
    st.drive_target_q12 = drive

    # Curva suave no knob de Tone (mais resolução nos graves)
    tone_k = ctx.knob[KNOB_TREBLE]
    curved = (tone_k * tone_k) >> 10
    st.tone_target_q15 = 1200 + ((curved * 28000) >> 10)

    # Volume de saída do efeito: 0 .. 1.5x
    st.level_target_q12 = (knob_q12(ctx, KNOB_VOLUME) * 6144) >> 12


def process(ctx, L, R, n):
    st = ctx.state
    for i in range(n):
        st.drive_x256 = glide8(st.drive_x256, st.drive_target_q12, 7)
        st.tone_x256 = glide8(st.tone_x256, st.tone_target_q15, 7)
        st.level_x256 = glide8(st.level_x256, st.level_target_q12, 7)

        drive = st.drive_x256 >> 8
        tone = st.tone_x256 >> 8
        level = st.level_x256 >> 8

        # Pré-ganho + saturação suave (soft_clip)
        sat_l = soft_clip(mq12(L[i], drive))
        sat_r = soft_clip(mq12(R[i], drive))

        # Filtro passa-baixa de 1 polo para amaciar harmônicos agudos
        st.lp_left = lp_next(st.lp_left, sat_l, tone)
        st.lp_right = lp_next(st.lp_right, sat_r, tone)

        L[i] = mq12(st.lp_left, level)
        R[i] = mq12(st.lp_right, level)


def on_tap(ctx, button):
    st = ctx.state
    if button == FX_BTN_A:
        ctx.bypassed = ctx.bypassed ^ 1
    elif button == FX_BTN_B:
        st.boost_on = st.boost_on ^ 1
        if st.boost_on:
            ctx.rgb[1][0] = 64
            ctx.rgb[1][1] = 48
            ctx.rgb[1][2] = 0
        else:
            ctx.rgb[1][0] = 0
            ctx.rgb[1][1] = 0
            ctx.rgb[1][2] = 0
