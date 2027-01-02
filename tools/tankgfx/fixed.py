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

FX_MAX_ACTIONS = 8


def action(act_id, label=None):
    """Registra uma função def minha_acao(ctx): como ação mapeável nos footswitches."""
    def _wrap(fn):
        fn._tg_action_id = str(act_id).strip().lower()
        fn._tg_action_label = str(label if label is not None else act_id).strip()
        return fn
    return _wrap


def set_led(ctx, r, g, b):
    """Define a cor RGB principal do pedal (usada por BYPASS e FOCUS)."""
    ctx.rgb[0] = int(r) & 0xFF
    ctx.rgb[1] = int(g) & 0xFF
    ctx.rgb[2] = int(b) & 0xFF


def set_action_rgb(ctx, idx, r, g, b):
    """Define a cor RGB individual de uma ação registrada pelo índice (0..FX_MAX_ACTIONS-1)."""
    i = int(idx)
    if 0 <= i < FX_MAX_ACTIONS:
        ctx.act_rgb[i][0] = int(r) & 0xFF
        ctx.act_rgb[i][1] = int(g) & 0xFF
        ctx.act_rgb[i][2] = int(b) & 0xFF


def set_action_led(ctx, r, g, b):
    """Define a cor RGB da ação atualmente executada (dentro de @action)."""
    idx = getattr(ctx, "_cur_action_idx", -1)
    if 0 <= idx < FX_MAX_ACTIONS:
        set_action_rgb(ctx, idx, r, g, b)


__all__ = [
    "FS", "BLOCK", "KNOB_NAMES", "FX_MAX_ACTIONS",
    "action", "set_led", "set_action_led", "set_action_rgb",
    "KNOB_MASTER", "KNOB_RVB_DECAY", "KNOB_RVB_MIX", "KNOB_MOD_SPEED", "KNOB_IR_CAB",
    "KNOB_DLY_MIX", "KNOB_DLY_TIME", "KNOB_MOD_FX", "KNOB_VOLUME", "KNOB_GAIN", "KNOB_MIDDLE",
    "KNOB_NOISE_GATE", "KNOB_BASS", "KNOB_TYPE", "KNOB_TREBLE", "KNOB_NC",
    "Overflow32", "set_strict", "i32", "u32", "s32", "s16", "u16", "u8", "fx_abs",
    "chk32", "mul32", "cdiv", "clamp_s", "mq12", "mq15",
    "soft_clip", "s24", "glide8", "sin_q12", "hann_q12", "read_delay_q4", "lp_next", "zeros",
    "knob_q12", "knob_q15", "knob_range", "knob_snap", "knob_val", "map_knob_raw", "ui_to_raw_knob",
    "parse_knob_range_spec", "q", "q12", "q15", "q8", "q4",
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


def map_knob_raw(v, lo, hi):
    """Mapeia ADC 0..1023 para [lo .. hi] inteiro (idêntico a fx_knob_map em C)."""
    if isinstance(lo, float) or isinstance(hi, float):
        raise ValueError("map_knob_raw() espera inteiros; use knob_q12(ctx, k, lo, hi) ou knob_q15(ctx, k, lo, hi)")
    vi = max(0, min(1023, int(v)))
    lo_i = chk32(int(lo), "knob lo")
    hi_i = chk32(int(hi), "knob hi")
    scaled = vi * 1049601
    if hi_i >= lo_i:
        return chk32(lo_i + (((scaled * (hi_i - lo_i)) + (1 << 29)) >> 30), "fx_knob_map")
    return chk32(lo_i - (((scaled * (lo_i - hi_i)) + (1 << 29)) >> 30), "fx_knob_map")


def ui_to_raw_knob(val, ui_min, ui_max, scale=None):
    """Converte um valor na escala humana [ui_min .. ui_max] para ADC 0..1023."""
    if scale == "snap":
        lo_i = int(round(float(ui_min)))
        hi_i = int(round(float(ui_max)))
        if hi_i <= lo_i:
            return 0
        num_steps = hi_i - lo_i + 1
        step = max(0, min(num_steps - 1, int(round(float(val))) - lo_i))
        return max(0, min(1023, ((step * 2 + 1) * 512) // num_steps))
    lo, hi = float(ui_min), float(ui_max)
    if hi == lo:
        return 0
    t = max(0.0, min(1.0, (float(val) - lo) / (hi - lo)))
    return int(round(t * 1023.0))


def parse_knob_range_spec(knob_name, spec):
    """Valida e normaliza um item de KNOB_RANGES: (min, max), (min, max, scale[, unit]) ou dict."""
    bits_map = {"int": 0, "snap": 0, "q4": 4, "q8": 8, "q12": 12, "q15": 15}
    unit_raw = ""
    if isinstance(spec, dict):
        if "min" not in spec or "max" not in spec:
            raise ValueError("range do knob '%s': dict deve conter 'min' e 'max'" % knob_name)
        lo = spec["min"]
        hi = spec["max"]
        scale_raw = spec.get("scale")
        unit_raw = spec.get("unit", "")
        if unit_raw is not None and not isinstance(unit_raw, str):
            raise ValueError("range do knob '%s': 'unit' deve ser string" % knob_name)
    elif isinstance(spec, (tuple, list)) and len(spec) in (2, 3, 4):
        lo = spec[0]
        hi = spec[1]
        scale_raw = spec[2] if len(spec) >= 3 else None
        unit_raw = spec[3] if len(spec) == 4 else ""
        if unit_raw is not None and not isinstance(unit_raw, str):
            raise ValueError("range do knob '%s': unidade deve ser string" % knob_name)
    else:
        raise ValueError(
            "range do knob '%s' inválido: use (min, max) ou (min, max, 'q12'|'q15'|'q8'|'q4'|'int'[, unit])"
            % knob_name
        )

    unit = (unit_raw or "").strip()

    if isinstance(lo, bool) or isinstance(hi, bool) or not isinstance(lo, (int, float)) or not isinstance(hi, (int, float)):
        raise ValueError("range do knob '%s': limites devem ser números" % knob_name)

    if scale_raw is None:
        if isinstance(lo, int) and isinstance(hi, int):
            scale = "int"
            bits = 0
            ui_min = int(lo)
            ui_max = int(hi)
            fw_lo = ui_min
            fw_hi = ui_max
            unscaled_float = False
        else:
            scale = "float"
            bits = 0
            ui_min = float(lo)
            ui_max = float(hi)
            fw_lo = None
            fw_hi = None
            unscaled_float = True
    else:
        sc = str(scale_raw).strip().lower()
        if sc not in bits_map:
            raise ValueError(
                "escala inválida %r no knob '%s' (use 'int', 'snap', 'q12', 'q15', 'q8' ou 'q4')"
                % (scale_raw, knob_name)
            )
        scale = sc
        bits = bits_map[sc]
        if sc in ("int", "snap"):
            ui_min = int(round(float(lo)))
            ui_max = int(round(float(hi)))
            fw_lo = ui_min
            fw_hi = ui_max
        else:
            ui_min = float(lo)
            ui_max = float(hi)
            fw_lo = q(lo, bits)
            fw_hi = q(hi, bits)
        unscaled_float = False

    if scale in ("int", "snap"):
        decimals = 0
        step = 1
    else:
        span = abs(float(ui_max) - float(ui_min))
        if round(float(ui_min), 2) != float(ui_min) or round(float(ui_max), 2) != float(ui_max) or span < 1.0:
            decimals = 3
            step = 0.001
        elif span >= 50.0:
            decimals = 1
            step = 0.1
        else:
            decimals = 2
            step = 0.01

    return {
        "ui_min": ui_min,
        "ui_max": ui_max,
        "fw_lo": fw_lo,
        "fw_hi": fw_hi,
        "scale": scale,
        "bits": bits,
        "decimals": decimals,
        "step": step,
        "unit": unit,
        "unscaled_float": unscaled_float,
        "custom_range": True,
    }


def knob_range(ctx, k, lo, hi):
    """Mapeia o knob k (0..1023) para a faixa inteira [lo .. hi]. Espelha fx_knob_map()."""
    return map_knob_raw(ctx.knob[k], lo, hi)


def knob_snap(ctx, k, lo, hi, hyst=10):
    """Mapeia o knob k (0..1023) para um passo inteiro [lo .. hi] com histerese (+-10 ADC).
    Espelha fx_knob_snap() em C.
    """
    idx = k if isinstance(k, int) else knob_index(k)
    v = max(0, min(1023, int(ctx.knob[idx])))
    lo_i = chk32(int(lo), "knob_snap lo")
    hi_i = chk32(int(hi), "knob_snap hi")
    if hi_i <= lo_i:
        return lo_i
    num_steps = hi_i - lo_i + 1
    if num_steps > 254:
        return map_knob_raw(v, lo_i, hi_i)
    candidate = (v * num_steps) >> 10
    if candidate >= num_steps:
        candidate = num_steps - 1
    snap_mem = getattr(ctx, "_knob_snap", None)
    if snap_mem is None:
        snap_mem = {}
        ctx._knob_snap = snap_mem
    prev = snap_mem.get(idx)
    if prev is None or prev >= num_steps:
        snap_mem[idx] = candidate
        return lo_i + candidate
    if candidate != prev:
        center = ((prev * 2 + 1) * 512) // num_steps
        half_width = 512 // num_steps
        if (v > center + half_width + hyst) or (center > half_width + hyst and v < center - half_width - hyst):
            prev = candidate
            snap_mem[idx] = prev
    return lo_i + prev


def knob_q12(ctx, k, lo=None, hi=None):
    """Knob 0..1023 -> 0..4095 sem divisão, ou [q12(lo) .. q12(hi)] se lo/hi forem passados."""
    if lo is None and hi is None:
        v = ctx.knob[k]
        return (v << 2) + (v >> 8)
    if lo is None or hi is None:
        raise ValueError("knob_q12() aceita 2 ou 4 argumentos: knob_q12(ctx, k) ou knob_q12(ctx, k, lo, hi)")
    return map_knob_raw(ctx.knob[k], q12(lo), q12(hi))


def knob_q15(ctx, k, lo=None, hi=None):
    """Knob 0..1023 -> 0..32767, ou [q15(lo) .. q15(hi)] se lo/hi forem passados."""
    if lo is None and hi is None:
        return map_knob_raw(ctx.knob[k], 0, 32767)
    if lo is None or hi is None:
        raise ValueError("knob_q15() aceita 2 ou 4 argumentos: knob_q15(ctx, k) ou knob_q15(ctx, k, lo, hi)")
    return map_knob_raw(ctx.knob[k], q15(lo), q15(hi))


def knob_val(ctx, k):
    """Lê o knob já convertido pelo range declarado em KNOB_RANGES (ou bruto 0..1023)."""
    idx = k if isinstance(k, int) else knob_index(k)
    ranges = getattr(ctx, "_knob_ranges", None)
    if ranges and idx in ranges:
        entry = ranges[idx]
        if entry["unscaled_float"]:
            raise ValueError(
                "knob '%s' tem range float sem escala fixa; declare (min, max, 'q12') em KNOB_RANGES "
                "ou use knob_q12(ctx, KNOB_%s, min, max)"
                % (KNOB_NAMES[idx], KNOB_NAMES[idx])
            )
        if entry["scale"] == "snap":
            return knob_snap(ctx, idx, entry["fw_lo"], entry["fw_hi"])
        return map_knob_raw(ctx.knob[idx], entry["fw_lo"], entry["fw_hi"])
    return ctx.knob[idx]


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
