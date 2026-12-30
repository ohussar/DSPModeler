# SPDX-License-Identifier: GPL-3.0-only
"""Espelho em Python das funções de ponto fixo do firmware (tg_types.h e fx_dsp.h).

Use nos protótipos (`tgfx.py proto`): a matemática daqui dá o MESMO resultado que o C,
então o que soa bem no protótipo soa igual na pedaleira (a menos de CPU e RAM).

Diferenças de linguagem que importam:
  * C tem inteiros de 32 bits que "dão a volta" (wrap-around) no estouro; Python não.
    Com STRICT ligado (padrão), os helpers levantam Overflow32 quando o C estouraria.
  * `>>` em número negativo faz o mesmo nos dois (arredonda para baixo).
  * `/` de inteiros em C trunca para zero; em Python use cdiv() para ter o mesmo resultado.
"""
import math

FS = 44100            # taxa de amostragem do firmware
BLOCK = 64            # frames por bloco (1,45 ms)

S32_MIN = -(1 << 31)
S32_MAX = (1 << 31) - 1
STRICT = True

# Índices dos knobs (iguais ao enum fx_knob de fx_api.h)
(KNOB_MASTER, KNOB_RVB_DECAY, KNOB_RVB_MIX, KNOB_MOD_SPEED, KNOB_IR_CAB, KNOB_DLY_MIX,
 KNOB_DLY_TIME, KNOB_MOD_FX, KNOB_VOLUME, KNOB_GAIN, KNOB_MIDDLE, KNOB_NOISE_GATE,
 KNOB_BASS, KNOB_TYPE, KNOB_TREBLE, KNOB_NC) = range(16)
KNOB_NAMES = ["MASTER", "RVB_DECAY", "RVB_MIX", "MOD_SPEED", "IR_CAB", "DLY_MIX", "DLY_TIME",
              "MOD_FX", "VOLUME", "GAIN", "MIDDLE", "NOISE_GATE", "BASS", "TYPE", "TREBLE", "NC"]

FX_BTN_A, FX_BTN_B, FX_BTN_C, FX_BTN_D = range(4)

__all__ = [
    "FS", "BLOCK", "KNOB_NAMES", "FX_BTN_A", "FX_BTN_B", "FX_BTN_C", "FX_BTN_D",
    "KNOB_MASTER", "KNOB_RVB_DECAY", "KNOB_RVB_MIX", "KNOB_MOD_SPEED", "KNOB_IR_CAB",
    "KNOB_DLY_MIX", "KNOB_DLY_TIME", "KNOB_MOD_FX", "KNOB_VOLUME", "KNOB_GAIN", "KNOB_MIDDLE",
    "KNOB_NOISE_GATE", "KNOB_BASS", "KNOB_TYPE", "KNOB_TREBLE", "KNOB_NC",
    "Overflow32", "set_strict", "i32", "u32", "s32", "s16", "u16", "u8", "fx_abs",
    "chk32", "mul32", "cdiv", "clamp_s", "mq12", "mq15",
    "soft_clip", "s24", "glide8", "sin_q12", "hann_q12", "read_delay_q4", "lp_next", "zeros",
    "knob_q12", "q", "q12", "q15", "q8", "q4",
    "dbfs", "lowpass_coeff_q15", "lowpass_fc", "db_to_q12", "ms_to_samples",
    "hz_to_lfo_step", "knob_index", "biquad_peaking_q12", "eq_dip_lr",
]


class Overflow32(ArithmeticError):
    """O valor não cabe em s32: em C isso daria wrap-around silencioso (bug difícil de achar)."""


def set_strict(flag):
    global STRICT
    STRICT = bool(flag)


def chk32(value, what="valor"):
    """Garante que 'value' cabe em s32 (quando STRICT). Devolve o próprio valor."""
    if STRICT and not (S32_MIN <= value <= S32_MAX):
        raise Overflow32("%s = %d não cabe em s32 (em C daria wrap-around)" % (what, value))
    return value


def i32(value):
    """Emula o wrap-around de s32 do C."""
    value &= 0xFFFFFFFF
    return value - (1 << 32) if value & 0x80000000 else value


def u32(value):
    """Cast para uint32_t (0 .. 0xFFFFFFFF)."""
    return int(value) & 0xFFFFFFFF


def s32(value):
    """Cast para int32_t (-2^31 .. 2^31-1)."""
    return i32(int(value))


def s16(value):
    """Cast para int16_t (-32768 .. 32767)."""
    v = int(value) & 0xFFFF
    return v - 0x10000 if v & 0x8000 else v


def u16(value):
    """Cast para uint16_t (0 .. 65535)."""
    return int(value) & 0xFFFF


def u8(value):
    """Cast para uint8_t (0 .. 255)."""
    return int(value) & 0xFF


def fx_abs(value):
    """Valor absoluto inteiro (espelha fx_abs)."""
    return -value if value < 0 else value


def mul32(a, b):
    """a * b como no C com s32 (sem long long): estoura se passar de +-2^31."""
    return chk32(a * b, "%d * %d" % (a, b))


def cdiv(a, b):
    """Divisão inteira do C (trunca para zero)."""
    q = abs(a) // abs(b)
    return q if (a >= 0) == (b >= 0) else -q


def clamp_s(x, lim):
    return lim if x > lim else (-lim if x < -lim else x)


def mq12(a, b):
    """(a * b) >> 12 com produto de 64 bits (ganho Q12 ou janela Q12)."""
    return chk32((a * b) >> 12, "mq12(%d, %d)" % (a, b))


def mq15(a, b):
    """(a * b) >> 15 com produto de 64 bits (coeficiente de filtro Q15)."""
    return chk32((a * b) >> 15, "mq15(%d, %d)" % (a, b))


def soft_clip(x):
    """Saturação suave: linear até +-24576, joelho até +-32767."""
    neg = x < 0
    ax = -x if neg else x
    if ax <= 24576:
        return x
    if ax >= 40960:
        return -32767 if neg else 32767
    d = ax - 24576
    y = 24576 + d - ((d * d) >> 15)
    if y > 32767:
        y = 32767
    return -y if neg else y


def s24(x):
    """Estende o sinal de um valor de 24 bits (formato das amostras do I2S)."""
    x &= 0xFFFFFF
    return x - (1 << 24) if x & 0x800000 else x


def glide8(cur_x256, target, shift):
    """Suaviza um parâmetro. cur_x256 = valor atual * 256. Espelha fx_glide8()."""
    return cur_x256 + (((target << 8) - cur_x256) >> shift)


def sin_q12(phase):
    """Senoide parabólica [-4096, +4096]; fase 32 bits. Fase 0 = mínimo. Espelha fx_sin_q12()."""
    phase &= 0xFFFFFFFF
    sector = phase >> 19
    triangle = (sector - 2048) if sector < 4096 else (6144 - sector)
    scaled = triangle << 1
    return (scaled * (8192 - abs(scaled))) >> 12


def hann_q12(phase_16):
    """Janela smoothstep [0, 4096]; fase 16 bits. Espelha fx_hann_q12()."""
    phase_16 &= 0xFFFF
    mirrored = phase_16 if phase_16 < 32768 else 65535 - phase_16
    norm = mirrored >> 3
    norm_sq = (norm * norm) >> 12
    return (norm_sq * (12288 - 2 * norm)) >> 12


def read_delay_q4(buf, mask, write_idx, delay_q4):
    """Leitura circular com interpolação linear (delay em 1/16 de amostra). Espelha fx_read_delay_s16_q4()."""
    idx0 = (write_idx - 1 - (delay_q4 >> 4)) & mask
    idx1 = (idx0 - 1) & mask
    frac = delay_q4 & 15
    s0 = buf[idx0]
    return s0 + (((buf[idx1] - s0) * frac) >> 4)


def lp_next(state, x, coeff_q15):
    """Um passo do passa-baixa de 1 polo; devolve o NOVO estado (que também é a saída). Espelha fx_lp1()."""
    return state + mq15(x - state, coeff_q15)


def zeros(n):
    """Buffer zerado (equivale a fx_zero() sobre uma região de ram_a/ram_b)."""
    return [0] * n


def knob_q12(ctx, k):
    """Knob 0..1023 -> 0..4095 sem divisão. Espelha fx_knob_q12()."""
    v = ctx.knob[k]
    return (v << 2) + (v >> 8)


def knob_index(name):
    """Aceita 'GAIN', 'KNOB_GAIN', 'gain' ou o número 0..15."""
    s = str(name).strip().upper()
    if s.isdigit() and 0 <= int(s) <= 15:
        return int(s)
    if s.startswith("KNOB_"):
        s = s[5:]
    if s not in KNOB_NAMES:
        raise ValueError("knob desconhecido: %r (válidos: %s)" % (name, ", ".join(KNOB_NAMES)))
    return KNOB_NAMES.index(s)


# ---------------------------------------------------------------- unidades musicais -> números do firmware

def q(x, bits=12):
    """Converte um número (int ou float) para ponto fixo Q<bits> (ex.: q(0.5, 12) -> 2048)."""
    b = int(bits)
    if not (0 <= b <= 30):
        raise ValueError("bits deve estar entre 0 e 30, recebi %r" % (bits,))
    return int(round(float(x) * (1 << b)))


def q12(x):
    """Converte um número para Q12 (1.0 -> 4096; ex.: q12(0.1954) -> 800)."""
    return int(round(float(x) * 4096))


def q15(x):
    """Converte um número para Q15 (1.0 -> 32768; ex.: q15(0.5) -> 16384)."""
    return int(round(float(x) * 32768))


def q8(x):
    """Converte um número para Q8 (1.0 -> 256; ex.: q8(1.5) -> 384)."""
    return int(round(float(x) * 256))


def q4(x):
    """Converte um número para Q4 (1.0 -> 16; ex.: q4(2.5) -> 40)."""
    return int(round(float(x) * 16))


def dbfs(peak):
    """Nível de pico em dBFS (32767 = 0 dBFS)."""
    return -99.0 if peak <= 0 else 20.0 * math.log10(peak / 32767.0)


def lowpass_coeff_q15(fc_hz, fs=FS):
    """Coeficiente Q15 do passa-baixa de 1 polo para a frequência de corte desejada."""
    return int(round((1.0 - math.exp(-2.0 * math.pi * fc_hz / fs)) * 32768))


def lowpass_fc(coeff_q15, fs=FS):
    """Frequência de corte (Hz) de um coeficiente Q15."""
    a = coeff_q15 / 32768.0
    return float("inf") if a >= 1.0 else -math.log(1.0 - a) * fs / (2.0 * math.pi)


def db_to_q12(db):
    """Ganho em dB -> Q12 (0 dB = 4096)."""
    return int(round(10.0 ** (db / 20.0) * 4096))


def ms_to_samples(ms, fs=FS):
    return int(round(ms * fs / 1000.0))


def hz_to_lfo_step(hz, fs=FS):
    """Incremento de fase u32 por amostra para um LFO de 'hz' Hz."""
    return int(round(hz * (1 << 32) / fs))


def biquad_peaking_q12(freq_hz, gain_db, q=2.0, fs=FS):
    """Calcula coeficientes (b0, b1, b2, a1, a2) em Q12 para um filtro peaking/dip (RBJ)."""
    A = 10.0 ** (float(gain_db) / 40.0)
    w0 = 2.0 * math.pi * float(freq_hz) / float(fs)
    alpha = math.sin(w0) / (2.0 * float(q))
    cos_w0 = math.cos(w0)
    a0 = 1.0 + alpha / A
    scale = 4096.0 / a0
    return (
        int(round((1.0 + alpha * A) * scale)),
        int(round((-2.0 * cos_w0) * scale)),
        int(round((1.0 - alpha * A) * scale)),
        int(round((-2.0 * cos_w0) * scale)),
        int(round((1.0 - alpha / A) * scale)),
    )


def eq_dip_lr(st, left_sample, right_sample, freq_hz, gain_db, q=2.0, fs=FS):
    """Aplica um dip/boost em (left_sample, right_sample) dado freq_hz e gain_db; devolve (novo_L, novo_R).

    Guarda o estado em 'st' (cria x1_l..y2_r automaticamente se não existirem).
    """
    key = (int(freq_hz), float(gain_db), float(q), int(fs))
    if getattr(st, "_eq_key", None) != key:
        st._eq_key = key
        st._eq_coeffs = biquad_peaking_q12(freq_hz, gain_db, q, fs)
        for attr in ("_eq_x1_l", "_eq_x2_l", "_eq_y1_l", "_eq_y2_l",
                     "_eq_x1_r", "_eq_x2_r", "_eq_y1_r", "_eq_y2_r"):
            if not hasattr(st, attr):
                setattr(st, attr, 0)
    b0, b1, b2, a1, a2 = st._eq_coeffs
    yl = (mq12(b0, left_sample) + mq12(b1, st._eq_x1_l) + mq12(b2, st._eq_x2_l)
          - mq12(a1, st._eq_y1_l) - mq12(a2, st._eq_y2_l))
    yr = (mq12(b0, right_sample) + mq12(b1, st._eq_x1_r) + mq12(b2, st._eq_x2_r)
          - mq12(a1, st._eq_y1_r) - mq12(a2, st._eq_y2_r))
    st._eq_x2_l, st._eq_x1_l = st._eq_x1_l, left_sample
    st._eq_y2_l, st._eq_y1_l = st._eq_y1_l, yl
    st._eq_x2_r, st._eq_x1_r = st._eq_x1_r, right_sample
    st._eq_y2_r, st._eq_y1_r = st._eq_y1_r, yr
    return yl, yr
