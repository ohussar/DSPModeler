# SPDX-License-Identifier: GPL-3.0-only
"""Simulador de protótipos: roda um efeito escrito em Python sobre um WAV (ou um tom gerado)
exatamente como o motor do firmware faria: blocos de 64 frames, control() uma vez por bloco,
process() in-place, depois MASTER (0..2x) + soft_clip.

Um protótipo é um módulo Python com as mesmas funções do efeito em C:

    USE_MASTER = True                 # opcional (padrão True)
    DEFAULT_KNOBS = {"VOLUME": 512}   # opcional: posição inicial dos knobs (0..1023)
    def init(ctx): ...                # opcional
    def control(ctx): ...             # opcional
    def process(ctx, L, R, n): ...    # L e R são listas de n ints Q15, alteradas no lugar
    def on_tap(ctx, button): ...      # opcional (0=A .. 3=D)
    def on_hold(ctx, button): ...     # opcional

O estado do efeito vai em ctx.state (um objeto onde você cria atributos livremente).
"""
import array
import importlib.util
import math
import re
import struct
import time
import types
import wave

from . import fixed
from .fixed import FS, BLOCK, KNOB_NAMES, KNOB_MASTER, clamp_s, mq12, soft_clip, dbfs, knob_index

MAX_SECONDS = 120


class SimError(Exception):
    pass


class Ctx(object):
    """Cópia em Python do struct fx_ctx (os campos que um efeito pode usar)."""

    def __init__(self):
        self.state = types.SimpleNamespace()
        self.ram_a = None            # em C é uma região de 160 KiB; em Python crie listas no init()
        self.ram_b = None
        self.knob = [512] * 16       # 0..1023 como no firmware
        self._knob_ranges = {}       # índice -> spec normalizado de KNOB_RANGES
        self._knob_snap = {}         # índice -> último passo snap (histerese)
        self.knob_changed = 0
        self.bank = 0
        self.bypassed = 0
        self.rgb = [0, 0, 0]
        self.act_rgb = [[0, 0, 0] for _ in range(fixed.FX_MAX_ACTIONS)]
        self._cur_action_idx = -1
        self.popup_t = 0
        self.popup_seg = 0
        self.dbg = [0, 0, 0, 0]


def load_effect(path):
    spec = importlib.util.spec_from_file_location("proto_effect", str(path))
    if spec is None or spec.loader is None:
        raise SimError("não consegui carregar %s" % path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    if not hasattr(mod, "process"):
        raise SimError("%s precisa definir process(ctx, L, R, n)" % path)
    return mod


# ---------------------------------------------------------------- entrada e saída de áudio

def _read_wav_ieee_float(path):
    """Lê WAV IEEE float (format tag 3, 32-bit) sem depender de bibliotecas externas."""
    raw = open(str(path), "rb").read()
    if len(raw) < 12 or raw[:4] != b"RIFF" or raw[8:12] != b"WAVE":
        raise SimError("WAV inválido: cabeçalho RIFF/WAVE ausente")
    pos = 12
    fmt = None
    data_bytes = None
    while pos + 8 <= len(raw):
        cid = raw[pos:pos + 4]
        csz = struct.unpack_from("<I", raw, pos + 4)[0]
        pos += 8
        chunk = raw[pos:pos + csz]
        pos += csz + (csz & 1)
        if cid == b"fmt " and len(chunk) >= 16:
            fmt = struct.unpack_from("<HHIIHH", chunk, 0)
        elif cid == b"data":
            data_bytes = chunk
    if fmt is None or data_bytes is None:
        raise SimError("WAV inválido: chunks 'fmt ' ou 'data' ausentes")
    audio_fmt, ch, rate, _byte_rate, _align, bits = fmt
    if audio_fmt != 3 or bits != 32 or ch < 1:
        raise SimError("WAV float não suportado (formato=%d, bits=%d, canais=%d)" % (audio_fmt, bits, ch))
    n = len(data_bytes) // (ch * 4)
    if n / float(rate) > MAX_SECONDS:
        raise SimError("arquivo muito longo (limite %d s); corte antes" % MAX_SECONDS)
    step = ch * 4
    out = []
    for i in range(n):
        v = struct.unpack_from("<f", data_bytes, i * step)[0]
        if not math.isfinite(v):
            v = 0.0
        out.append(clamp_s(int(round(v * 32767.0)), 32767))
    if rate != FS:
        out = _resample_linear(out, rate, FS)
    return out, rate


def read_wav(path):
    """Lê um WAV PCM (8/16/24/32 bits) ou IEEE float 32-bit, usa o canal esquerdo e devolve (lista Q15, taxa)."""
    try:
        w = wave.open(str(path), "rb")
    except wave.Error as exc:
        if "unknown format: 3" in str(exc).lower():
            return _read_wav_ieee_float(path)
        raise SimError("WAV inválido: %s" % exc)
    except EOFError as exc:
        raise SimError("WAV inválido: %s" % exc)
    with w:
        ch, width, rate, n = w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes()
        raw = w.readframes(n)
    if n / float(rate) > MAX_SECONDS:
        raise SimError("arquivo muito longo (limite %d s); corte antes" % MAX_SECONDS)
    out = []
    step = ch * width
    for i in range(n):
        o = i * step
        if width == 1:
            v = (raw[o] - 128) << 8
        elif width == 2:
            v = struct.unpack_from("<h", raw, o)[0]
        elif width == 3:
            v = int.from_bytes(raw[o:o + 3], "little", signed=True) >> 8
        elif width == 4:
            v = struct.unpack_from("<i", raw, o)[0] >> 16
        else:
            raise SimError("largura de amostra %d não suportada" % width)
        out.append(v)
    if rate != FS:
        out = _resample_linear(out, rate, FS)
    return out, rate


def _resample_linear(samples, src_rate, dst_rate):
    n_out = int(len(samples) * dst_rate / float(src_rate))
    out = []
    ratio = src_rate / float(dst_rate)
    last = len(samples) - 1
    for i in range(n_out):
        pos = i * ratio
        i0 = int(pos)
        frac = pos - i0
        a = samples[min(i0, last)]
        b = samples[min(i0 + 1, last)]
        out.append(int(a + (b - a) * frac))
    return out


def synth_pluck(freq_hz=220.0, seconds=4.0, period_s=1.5, peak=12000):
    """Notas 'dedilhadas' sintéticas (senoide + harmônicos com decaimento) repetidas a cada period_s."""
    n = int(seconds * FS)
    out = [0] * n
    note_len = int(period_s * FS)
    for start in range(0, n, note_len):
        for i in range(min(note_len, n - start)):
            t = i / float(FS)
            env = math.exp(-t / 0.7) * min(1.0, i / 120.0)      # ataque curto, queda ~0,7 s
            ph = 2.0 * math.pi * freq_hz * t
            v = math.sin(ph) + 0.4 * math.sin(2 * ph) + 0.2 * math.sin(3 * ph)
            out[start + i] = int(peak * env * v / 1.6)
    return out


def write_wav(path, left, right):
    inter = array.array("h")
    for l, r in zip(left, right):
        inter.append(clamp_s(l, 32767))
        inter.append(clamp_s(r, 32767))
    with wave.open(str(path), "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(FS)
        w.writeframes(inter.tobytes())


# ---------------------------------------------------------------- opções de linha de comando

def parse_knob_assign(text):
    """'GAIN=700' -> (índice, 700)."""
    if "=" not in text:
        raise SimError("use NOME=VALOR (ex.: GAIN=700), recebi %r" % text)
    name, val = text.split("=", 1)
    v = int(val)
    if not 0 <= v <= 1023:
        raise SimError("valor do knob deve estar entre 0 e 1023: %r" % text)
    return knob_index(name), v


def parse_sweep(text):
    """'DLY_TIME=0:1023' -> (índice, 0, 1023)."""
    m = re.fullmatch(r"(\w+)=(\d+):(\d+)", text)
    if not m:
        raise SimError("use NOME=INICIO:FIM (ex.: TREBLE=100:900), recebi %r" % text)
    a, b = int(m.group(2)), int(m.group(3))
    if not (0 <= a <= 1023 and 0 <= b <= 1023):
        raise SimError("valores do sweep devem estar entre 0 e 1023: %r" % text)
    return knob_index(m.group(1)), a, b


def parse_event(text):
    """'tap:B@1.5' ou 'hold:D@3' -> (segundos, 'tap'|'hold', botão 0..3)."""
    m = re.fullmatch(r"(tap|hold):([ABCDabcd])@([0-9.]+)", text)
    if not m:
        raise SimError("evento inválido %r (formato: tap:B@1.5 ou hold:D@3)" % text)
    return float(m.group(3)), m.group(1), "ABCD".index(m.group(2).upper())


# ---------------------------------------------------------------- o motor

def configure_ctx_knobs(ctx, mod, knobs_override=None):
    """Aplica KNOB_RANGES, DEFAULT_KNOBS (na escala do range, se houver) e overrides brutos 0..1023."""
    ctx._knob_ranges = {}
    for name, spec in getattr(mod, "KNOB_RANGES", {}).items():
        idx = knob_index(name)
        ctx._knob_ranges[idx] = fixed.parse_knob_range_spec(KNOB_NAMES[idx], spec)
    for name, val in getattr(mod, "DEFAULT_KNOBS", {}).items():
        idx = knob_index(name)
        if idx in ctx._knob_ranges:
            entry = ctx._knob_ranges[idx]
            ctx.knob[idx] = fixed.ui_to_raw_knob(val, entry["ui_min"], entry["ui_max"], scale=entry["scale"])
        else:
            ctx.knob[idx] = max(0, min(1023, int(round(val))))
    for k, val in (knobs_override or {}).items():
        idx = k if isinstance(k, int) else knob_index(k)
        ctx.knob[idx] = max(0, min(1023, int(val)))


def run_effect(mod, samples, knobs=None, sweeps=None, events=None, master=None, tail_s=1.0, in_r=None):
    """Processa 'samples' (lista Q15) com o efeito 'mod'. Devolve dict com out_l, out_r e estatísticas."""
    ctx = Ctx()
    configure_ctx_knobs(ctx, mod, knobs)
    use_master = getattr(mod, "USE_MASTER", True) if master is None else master

    n_in = len(samples)
    total = n_in + int(tail_s * FS)
    total = (total + BLOCK - 1) // BLOCK * BLOCK
    sig_l = list(samples) + [0] * (total - n_in)
    if in_r is not None:
        sig_r = list(in_r[:n_in]) + [0] * (total - min(n_in, len(in_r)))
    else:
        sig_r = sig_l
    out_l = [0] * total
    out_r = [0] * total
    nblocks = total // BLOCK
    pending = sorted(events or [])
    last_ctrl = list(ctx.knob)
    ctx.knob_changed = 0xFFFF          # o motor marca todos os knobs do banco no início

    # Pré-inicializa STATE / RAM_A / RAM_B declarados (para arquivos dual-use Python -> C)
    for field, spec in getattr(mod, "STATE", {}).items():
        if isinstance(spec, tuple):
            setattr(ctx.state, field, int(spec[1]) if len(spec) > 1 else 0)
        elif isinstance(spec, int):
            setattr(ctx.state, field, spec)
        else:
            setattr(ctx.state, field, 0)
    for arena_name in ("RAM_A", "RAM_B"):
        for field, spec in getattr(mod, arena_name, {}).items():
            if isinstance(spec, tuple) and len(spec) >= 2:
                setattr(ctx.state, field, [0] * int(spec[1]))
            elif isinstance(spec, int):
                setattr(ctx.state, field, [0] * spec)

    if hasattr(mod, "init"):
        mod.init(ctx)

    actions = []
    for attr in dir(mod):
        obj = getattr(mod, attr, None)
        if callable(obj) and hasattr(obj, "_tg_action_id"):
            actions.append((obj._tg_action_id, obj))
    action_map = {aid: (idx, fn) for idx, (aid, fn) in enumerate(actions)}

    clips = 0
    t0 = time.time()
    try:
        for b in range(nblocks):
            t = b * BLOCK / float(FS)
            for (k, a, z) in (sweeps or []):
                ctx.knob[k] = int(round(a + (z - a) * b / float(max(1, nblocks - 1))))
            while pending and pending[0][0] <= t:
                ev = pending.pop(0)
                act = ev[1] if len(ev) == 2 else ev[2]
                if act == "bypass" or act == 1:
                    ctx.bypassed ^= 1
                elif not ctx.bypassed:
                    if isinstance(act, str) and act.lower() in action_map:
                        aidx, afn = action_map[act.lower()]
                        ctx._cur_action_idx = aidx
                        try:
                            afn(ctx)
                        finally:
                            ctx._cur_action_idx = -1
                    elif isinstance(act, int) and 0 <= act < len(actions):
                        ctx._cur_action_idx = act
                        try:
                            actions[act][1](ctx)
                        finally:
                            ctx._cur_action_idx = -1

            i0 = b * BLOCK
            dry_l = sig_l[i0:i0 + BLOCK]
            dry_r = sig_r[i0:i0 + BLOCK]
            left = list(dry_l)
            right = list(dry_r)
            if ctx.bypassed:
                out_l[i0:i0 + BLOCK] = dry_l
                out_r[i0:i0 + BLOCK] = dry_r
                continue

            chg = 0
            for k in range(15):
                if abs(ctx.knob[k] - last_ctrl[k]) >= 8:
                    chg |= 1 << k
                    last_ctrl[k] = ctx.knob[k]
            ctx.knob_changed |= chg
            if hasattr(mod, "control"):
                mod.control(ctx)
            ctx.knob_changed = 0
            mod.process(ctx, left, right, BLOCK)

            if use_master:
                g = ctx.knob[KNOB_MASTER] * 8
                for i in range(BLOCK):
                    left[i] = soft_clip(mq12(left[i], g))
                    right[i] = soft_clip(mq12(right[i], g))
            for i in range(BLOCK):
                lv, rv = left[i], right[i]
                if abs(lv) > 32767 or abs(rv) > 32767:
                    clips += 1
                out_l[i0 + i] = clamp_s(lv, 32767)
                out_r[i0 + i] = clamp_s(rv, 32767)
    except fixed.Overflow32 as exc:
        raise SimError("estouro de 32 bits no bloco %d (%.2f s): %s" % (b, b * BLOCK / float(FS), exc))

    peak_in = max((abs(v) for v in samples), default=0)
    peak_out = max(max((abs(v) for v in out_l), default=0), max((abs(v) for v in out_r), default=0))
    return {
        "out_l": out_l, "out_r": out_r, "ctx": ctx, "seconds": total / float(FS), "clips": clips,
        "peak_in": peak_in, "peak_out": peak_out, "elapsed": time.time() - t0,
        "dc_l": sum(out_l) / float(max(1, total)),
    }


def describe_knobs(mod):
    raw_knobs = getattr(mod, "KNOBS", None)
    if not raw_knobs:
        return "(não declarado)"
    labels = {}
    if isinstance(raw_knobs, dict):
        names = list(raw_knobs.keys())
        labels.update({str(k).upper().replace("KNOB_", ""): str(v) for k, v in raw_knobs.items()})
    else:
        names = list(raw_knobs)
    extra_labels = getattr(mod, "KNOB_LABELS", None)
    if isinstance(extra_labels, dict):
        labels.update({str(k).upper().replace("KNOB_", ""): str(v) for k, v in extra_labels.items()})
    parts = []
    for n in names:
        key = str(n).upper().replace("KNOB_", "")
        lbl = labels.get(key)
        parts.append("%s (%s)" % (key, lbl) if lbl else key)
    return ", ".join(parts)
