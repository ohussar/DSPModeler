from tankgfx.fixed import *

KNOBS = ["TYPE", "GAIN", "VOLUME"]
KNOB_LABELS = {
    "TYPE": "Modo",
    "GAIN": "Drive",
    "VOLUME": "Saída",
}
KNOB_RANGES = {
    "TYPE": (0, 3, "snap"),          # inteiro 0..3 com histerese +-10 ADC
    "GAIN": (1.0, 5.0, "q12"),       # decimal na UI -> 4096..20480 no firmware
    "VOLUME": (0.0, 1.5, "q12"),     # decimal na UI -> 0..6144 no firmware
}
KNOB_CHOICES = {
    "TYPE": ["Limpo", "Suave", "Duro", "Oitava"],  # dropdown na UI
}
DEFAULT_KNOBS = {"TYPE": 1, "GAIN": 2.5, "VOLUME": 1.0}

def control(ctx):
    st = ctx.state
    st.modo = knob_val(ctx, KNOB_TYPE)     # chama fx_knob_snap(..., &st->_snap_type)
    st.drive = knob_val(ctx, KNOB_GAIN)    # chama fx_knob_map(..., 4096, 20480)
    st.vol = knob_val(ctx, KNOB_VOLUME)    # chama fx_knob_map(..., 0, 6144)

def process(ctx, L, R, n):
    st = ctx.state
    for i in range(n):
        x = mq12(L[i], st.drive)
        if st.modo == 1:
            x = soft_clip(x)
        elif st.modo == 2:
            x = clamp_s(x, 12000)
        elif st.modo == 3:
            x = abs(x)
        y = clamp_s(mq12(x, st.vol), 32767)
        L[i] = y
        R[i] = y