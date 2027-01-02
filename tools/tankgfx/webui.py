# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 tankg-fx-base contributors
"""Interface web local (HTML + Python stdlib) para gerenciar bancos, editar slots Python
e testar efeitos offline com áudios fixos de guitarra (sem gravar na pedaleira).
"""
import array
import ast
import base64
import colorsys
import hashlib
import json
import math
import os
import random
import re
import subprocess
import sys
import tempfile
import threading
import time
import types
import urllib.parse
import urllib.request
import wave
import webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from . import csim, fixed, lint, project, report, runner, segfont, sim, templates, transpile

WEB_DIR = Path(__file__).resolve().parent / "web"
INDEX_HTML = WEB_DIR / "index.html"
FAVICON_ICO = WEB_DIR / "tankg_fx.ico"
PEDAL_COLORS_FILE = project.FIRMWARE / "pedal_colors.json"
PEDAL_TAGS_FILE = project.FIRMWARE / "pedal_tags.json"
DEFAULT_PEDAL_TAG = "FX"
AUDIO_DIR = project.PROTO / "audio_teste"
CUSTOM_WAV = AUDIO_DIR / "personalizado.wav"
LAST_OUT_WAV = AUDIO_DIR / "_last_out.wav"
MAX_UPLOAD_BYTES = 20 * 1024 * 1024

SYNTH_CLIPS = [
    ("arpejo_guitarra", "Sintético — Arpejo (~4,5 s)"),
    ("nota_unica_a3", "Sintético — Nota única A3 (~3,5 s)"),
    ("grave_e2", "Sintético — Riff grave E2 (~3,5 s)"),
]

REAL_DI_CLIPS = [
    ("di_guitarra_1", "Guitarra DI Real #1 — Clean (44,1 kHz)"),
    ("di_guitarra_2", "Guitarra DI Real #2 — Clean (44,1 kHz)"),
    ("di_guitarra_3", "Guitarra DI Real #3 — Clean (44,1 kHz)"),
    ("di_acordes_clean", "Guitarra DI Real — Acordes Clean"),
    ("di_riff_clean", "Guitarra DI Real — Riff Clean"),
]

BUILTIN_CLIPS = REAL_DI_CLIPS + SYNTH_CLIPS

FLASH_BATS = {
    "backup": "1_BACKUP.bat",
    "install": "2_INSTALL.bat",
    "restore": "3_RESTORE_FACTORY.bat",
    "status": "4_READ_REPORT.bat",
}


# ------------------------------------------------------------------ áudios fixos (Karplus-Strong)

def _ks_note(freq_hz, duration_s, rng, damp=0.996, pick_pos=0.22):
    """Sintetiza uma corda dedilhada usando Karplus-Strong (44.1 kHz, determinístico)."""
    n_out = int(duration_s * fixed.FS)
    period = max(2, int(round(fixed.FS / float(freq_hz))))
    delay = [0.0] * period
    # Excitação filtrada com leve efeito de palheta
    prev = 0.0
    for i in range(period):
        x = rng.uniform(-1.0, 1.0)
        y = 0.65 * x + 0.35 * prev
        prev = y
        delay[i] = y
    comb_off = max(1, int(period * pick_pos))
    exc = [delay[i] - 0.55 * delay[(i - comb_off) % period] for i in range(period)]
    out = [0.0] * n_out
    idx = 0
    for i in range(n_out):
        s0 = exc[idx]
        s1 = exc[(idx + 1) % period]
        nxt = damp * 0.5 * (s0 + s1)
        exc[idx] = nxt
        out[i] = s0
        idx = (idx + 1) % period
    # Pequeno fade-in e fade-out para evitar clique
    fade_in = min(64, n_out)
    for i in range(fade_in):
        out[i] *= i / float(fade_in)
    fade_out = min(1200, n_out)
    for i in range(fade_out):
        out[n_out - 1 - i] *= i / float(fade_out)
    return out


def _mix_sequence(notes, total_s, seed, target_peak=16500):
    rng = random.Random(seed)
    n_total = int(total_s * fixed.FS)
    mix = [0.0] * n_total
    for start_s, freq_hz, dur_s, gain, damp in notes:
        sig = _ks_note(freq_hz, dur_s, rng, damp=damp)
        i0 = int(start_s * fixed.FS)
        limit = min(len(sig), n_total - i0)
        for i in range(limit):
            mix[i0 + i] += sig[i] * gain
    peak = max((abs(v) for v in mix), default=1.0)
    scale = (target_peak / peak) if peak > 1e-6 else 1.0
    return [fixed.clamp_s(int(round(v * scale)), 32767) for v in mix]


def _write_mono_wav(path, samples):
    arr = array.array("h", (fixed.clamp_s(int(v), 32767) for v in samples))
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(fixed.FS)
        w.writeframes(arr.tobytes())


def ensure_fixed_audio():
    """Gera (uma vez) os 3 WAVs fixos de guitarra para teste offline."""
    AUDIO_DIR.mkdir(parents=True, exist_ok=True)
    arp = AUDIO_DIR / "arpejo_guitarra.wav"
    if not arp.exists():
        notes = [
            (0.05, 110.00, 2.2, 1.00, 0.9965),   # A2
            (0.45, 164.81, 1.9, 0.90, 0.9960),   # E3
            (0.85, 220.00, 1.8, 0.85, 0.9958),   # A3
            (1.25, 261.63, 1.6, 0.82, 0.9952),   # C4
            (1.65, 329.63, 1.7, 0.85, 0.9950),   # E4
            (2.20, 246.94, 1.6, 0.80, 0.9955),   # B3
            (2.60, 196.00, 1.7, 0.88, 0.9960),   # G3
            (3.05, 110.00, 1.4, 0.95, 0.9962),   # A2
            (3.12, 164.81, 1.3, 0.72, 0.9958),   # E3 (acorde final)
            (3.19, 220.00, 1.25, 0.68, 0.9954),  # A3
        ]
        _write_mono_wav(arp, _mix_sequence(notes, 4.5, seed=101))

    single = AUDIO_DIR / "nota_unica_a3.wav"
    if not single.exists():
        notes = [(0.08, 220.00, 3.2, 1.0, 0.9966)]
        _write_mono_wav(single, _mix_sequence(notes, 3.5, seed=202))

    low = AUDIO_DIR / "grave_e2.wav"
    if not low.exists():
        notes = [
            (0.06, 82.41, 1.2, 1.00, 0.9970),    # E2
            (0.95, 98.00, 1.0, 0.96, 0.9968),    # G2
            (1.75, 110.00, 1.1, 0.95, 0.9966),   # A2
            (2.55, 82.41, 0.9, 1.00, 0.9970),    # E2
        ]
        _write_mono_wav(low, _mix_sequence(notes, 3.5, seed=303))


def waveform_bars(samples, n_bars=220):
    n = len(samples)
    if n == 0 or n_bars <= 0:
        return [0] * n_bars
    bars = []
    step = n / float(n_bars)
    for b in range(n_bars):
        i0 = int(b * step)
        i1 = min(n, max(i0 + 1, int((b + 1) * step)))
        pk = 0
        for s in samples[i0:i1]:
            a = -s if s < 0 else s
            if a > pk:
                pk = a
        bars.append(min(1000, int(pk * 1000 // 32767)))
    return bars


def list_audio_clips():
    ensure_fixed_audio()
    clips = []
    for cid, label in REAL_DI_CLIPS:
        if (AUDIO_DIR / (cid + ".wav")).exists():
            clips.append({"id": cid, "label": label})
    for cid, label in SYNTH_CLIPS:
        clips.append({"id": cid, "label": label})
    if CUSTOM_WAV.exists():
        clips.append({"id": "personalizado", "label": "Meu áudio WAV carregado"})
    return clips


def clip_path(clip_id):
    ensure_fixed_audio()
    valid = {cid for cid, _ in BUILTIN_CLIPS}
    if clip_id in valid:
        p = AUDIO_DIR / (clip_id + ".wav")
        if p.exists():
            return p
    if clip_id == "personalizado" and CUSTOM_WAV.exists():
        return CUSTOM_WAV
    raise project.TgfxError("áudio de teste inválido: %r" % (clip_id,))


# ------------------------------------------------------------------ inspeção de efeitos e estado

def _default_master_meta():
    return {
        "label": "Volume Master",
        "hint": "Volume geral do banco (0..2x, unidade em 512)",
        "min": 0,
        "max": 1023,
        "step": 1,
        "decimals": 0,
        "scale": "raw",
        "bits": 0,
        "fw_lo": 0,
        "fw_hi": 1023,
        "unit": "",
        "custom_range": False,
        "choices": [],
    }


def _meta_from_range_entry(entry, label="", hint="", choices=None, unit=""):
    return {
        "label": label,
        "hint": hint or label,
        "min": entry["ui_min"],
        "max": entry["ui_max"],
        "step": entry["step"],
        "decimals": entry["decimals"],
        "scale": entry["scale"],
        "bits": entry["bits"],
        "fw_lo": entry["fw_lo"],
        "fw_hi": entry["fw_hi"],
        "unit": str(unit if unit is not None else entry.get("unit", "") or "").strip(),
        "custom_range": True,
        "choices": list(choices) if choices else [],
    }


def _raw_knob_meta(label="", hint="", choices=None, unit=""):
    return {
        "label": label,
        "hint": hint or label,
        "min": 0,
        "max": 1023,
        "step": 1,
        "decimals": 0,
        "scale": "raw",
        "bits": 0,
        "fw_lo": 0,
        "fw_hi": 1023,
        "unit": str(unit or "").strip(),
        "custom_range": False,
        "choices": list(choices) if choices else [],
    }


def _ast_eval_num_safe(node, env):
    try:
        return transpile._const_eval_num(node, env, "<webui>")
    except Exception:
        return None


def _parse_range_ast_safe(knob_name, v_node, env):
    if not isinstance(v_node, (ast.Tuple, ast.List)) or len(v_node.elts) not in (2, 3, 4):
        return None
    elts = v_node.elts
    if (len(elts) in (2, 3) and all(isinstance(e, ast.Call) and isinstance(e.func, ast.Name)
                                    and e.func.id in transpile.Q_SCALE_FUNCS and not e.keywords and len(e.args) == 1
                                    for e in elts[:2])
            and elts[0].func.id == elts[1].func.id):
        u0 = _ast_eval_num_safe(elts[0].args[0], env)
        u1 = _ast_eval_num_safe(elts[1].args[0], env)
        if u0 is None or u1 is None:
            return None
        if len(elts) == 3:
            if not (isinstance(elts[2], ast.Constant) and isinstance(elts[2].value, str)):
                return None
            spec = (u0, u1, elts[0].func.id, elts[2].value)
        else:
            spec = (u0, u1, elts[0].func.id)
    else:
        u0 = _ast_eval_num_safe(elts[0], env)
        u1 = _ast_eval_num_safe(elts[1], env)
        if u0 is None or u1 is None:
            return None
        if len(elts) == 4:
            if not (isinstance(elts[2], ast.Constant) and isinstance(elts[2].value, str)):
                return None
            if not (isinstance(elts[3], ast.Constant) and isinstance(elts[3].value, str)):
                return None
            spec = (u0, u1, elts[2].value, elts[3].value)
        elif len(elts) == 3:
            if not (isinstance(elts[2], ast.Constant) and isinstance(elts[2].value, str)):
                return None
            spec = (u0, u1, elts[2].value)
        else:
            spec = (u0, u1)
    try:
        return fixed.parse_knob_range_spec(knob_name, spec)
    except Exception:
        return None


def _read_py_meta_text(code_text, filename="<slot>"):
    """Lê KNOBS, KNOB_LABELS, KNOB_RANGES, KNOB_UNITS, KNOB_CHOICES, DEFAULT_KNOBS e USE_MASTER de código Python sem executá-lo."""
    knobs = []
    labels = {}
    ranges = {}
    units = {}
    choices = {}
    raw_defaults = {}
    use_master = True
    env = {}
    try:
        tree = ast.parse(code_text, filename=filename)
        for stmt in tree.body:
            if not (isinstance(stmt, ast.Assign) and len(stmt.targets) == 1 and isinstance(stmt.targets[0], ast.Name)):
                continue
            key = stmt.targets[0].id
            if key == "KNOBS":
                try:
                    val = ast.literal_eval(stmt.value)
                    if isinstance(val, (list, tuple)):
                        knobs = [str(x).upper().replace("KNOB_", "") for x in val]
                    elif isinstance(val, dict):
                        knobs = []
                        for k, v in val.items():
                            kn = str(k).upper().replace("KNOB_", "")
                            knobs.append(kn)
                            labels[kn] = str(v).strip()
                except Exception:
                    pass
            elif key == "KNOB_LABELS":
                try:
                    val = ast.literal_eval(stmt.value)
                    if isinstance(val, dict):
                        for k, v in val.items():
                            kn = str(k).upper().replace("KNOB_", "")
                            labels[kn] = str(v).strip()
                except Exception:
                    pass
            elif key == "KNOB_RANGES" and isinstance(stmt.value, ast.Dict):
                for k_node, v_node in zip(stmt.value.keys, stmt.value.values):
                    if isinstance(k_node, ast.Constant) and isinstance(k_node.value, str):
                        kn = str(k_node.value).upper().replace("KNOB_", "")
                        parsed = _parse_range_ast_safe(kn, v_node, env)
                        if parsed is not None:
                            ranges[kn] = parsed
            elif key == "KNOB_UNITS":
                try:
                    val = ast.literal_eval(stmt.value)
                    if isinstance(val, dict):
                        for k, v in val.items():
                            kn = str(k).upper().replace("KNOB_", "")
                            if isinstance(v, str):
                                units[kn] = v.strip()
                except Exception:
                    pass
            elif key == "KNOB_CHOICES":
                try:
                    val = ast.literal_eval(stmt.value)
                    if isinstance(val, dict):
                        for k, v in val.items():
                            if isinstance(v, (list, tuple)) and v:
                                kn = str(k).upper().replace("KNOB_", "")
                                choices[kn] = [str(item) for item in v]
                except Exception:
                    pass
            elif key == "DEFAULT_KNOBS":
                try:
                    val = ast.literal_eval(stmt.value)
                    if isinstance(val, dict):
                        for k, v in val.items():
                            if isinstance(v, (int, float)) and not isinstance(v, bool):
                                raw_defaults[str(k).upper().replace("KNOB_", "")] = v
                except Exception:
                    pass
            elif key == "USE_MASTER":
                try:
                    use_master = bool(ast.literal_eval(stmt.value))
                except Exception:
                    pass
            elif key not in ("STATE", "STATE_TYPES", "RAM_A", "RAM_B"):
                num = _ast_eval_num_safe(stmt.value, env)
                if num is not None:
                    env[key] = num

        # Infere faixas de chamadas knob_range/knob_snap/knob_q12/knob_q15 para knobs não listados em KNOB_RANGES
        for node in ast.walk(tree):
            if not (isinstance(node, ast.Call) and isinstance(node.func, ast.Name)):
                continue
            fn = node.func.id
            if fn not in ("knob_range", "knob_snap", "knob_q12", "knob_q15") or len(node.args) != 4:
                continue
            kn = None
            arg_k = node.args[1]
            if isinstance(arg_k, ast.Name) and arg_k.id.startswith("KNOB_"):
                kn = arg_k.id[5:]
            elif isinstance(arg_k, ast.Constant) and isinstance(arg_k.value, str):
                kn = arg_k.value.upper().replace("KNOB_", "")
            elif isinstance(arg_k, ast.Constant) and isinstance(arg_k.value, int) and 0 <= arg_k.value < len(fixed.KNOB_NAMES):
                kn = fixed.KNOB_NAMES[arg_k.value]
            if not kn or kn in ranges:
                continue
            u0 = _ast_eval_num_safe(node.args[2], env)
            u1 = _ast_eval_num_safe(node.args[3], env)
            if u0 is None or u1 is None:
                continue
            scale = "snap" if fn == "knob_snap" else ("int" if fn == "knob_range" else ("q12" if fn == "knob_q12" else "q15"))
            try:
                ranges[kn] = fixed.parse_knob_range_spec(kn, (u0, u1, scale))
            except Exception:
                pass
    except Exception:
        pass

    knob_meta = {}
    all_keys = (
        list(knobs)
        + [k for k in labels if k not in knobs]
        + [k for k in ranges if k not in knobs and k not in labels]
        + [k for k in choices if k not in knobs and k not in labels and k not in ranges]
        + [k for k in units if k not in knobs and k not in labels and k not in ranges and k not in choices]
    )
    for kn in all_keys:
        lbl = labels.get(kn, "")
        ch = choices.get(kn, [])
        u = units.get(kn) or (ranges[kn].get("unit", "") if kn in ranges else "")
        if kn in ranges:
            knob_meta[kn] = _meta_from_range_entry(ranges[kn], label=lbl, hint=lbl, choices=ch, unit=u)
        elif ch:
            entry = fixed.parse_knob_range_spec(kn, (0, len(ch) - 1, "snap"))
            knob_meta[kn] = _meta_from_range_entry(entry, label=lbl, hint=lbl, choices=ch, unit=u)
        elif lbl or u:
            knob_meta[kn] = _raw_knob_meta(label=lbl or kn, hint=lbl or kn, unit=u)
    if use_master and "MASTER" not in knob_meta:
        knob_meta["MASTER"] = _default_master_meta()

    defaults = {}
    for kn, val in raw_defaults.items():
        if kn in ranges:
            defaults[kn] = fixed.ui_to_raw_knob(val, ranges[kn]["ui_min"], ranges[kn]["ui_max"], scale=ranges[kn]["scale"])
        else:
            defaults[kn] = max(0, min(1023, int(round(val))))
    return knobs, defaults, use_master, knob_meta


def _read_py_meta(py_path):
    """Lê metadados de um arquivo slots_py/*.py sem executá-lo."""
    try:
        code_text = py_path.read_text(encoding="utf-8")
    except Exception:
        return [], {}, True, {"MASTER": _default_master_meta()}
    return _read_py_meta_text(code_text, filename=str(py_path))


_C_HARMONIST_INTERVALS = [
    "- Off", "-8ª", "-6ª", "-5ª", "-4ª", "-3ª", "0 Detune", "+3ª", "+4ª", "+5ª", "+6ª", "+8ª"
]

_C_KNOB_CHOICES = {
    "harmonist": {
        "TYPE": ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"],
        "MOD_FX": [
            "1 Maior", "2 Menor Nat.", "3 Menor Harm.", "4 Menor Melód.",
            "5 Dórico", "6 Mixolídio", "7 Frígio", "8 Lídio",
            "9 Fríg. Dom.", "A Penta Maior", "b Penta Menor", "u Blues Menor", "c Cromático",
        ],
        "DLY_TIME": _C_HARMONIST_INTERVALS,
        "RVB_DECAY": _C_HARMONIST_INTERVALS,
    },
}


_BASE_BUTTON_ACTIONS = [
    {"id": "none", "code": 0, "label": "Nenhum"},
    {"id": "bypass", "code": 1, "label": "Bypass"},
    {"id": "focus", "code": 2, "label": "Foco"},
]

_HEX_COLOR_RE = re.compile(r"^#[0-9a-fA-F]{6}$")


def _random_pedal_color():
    h = random.random()
    l = random.uniform(0.44, 0.56)
    s = random.uniform(0.58, 0.80)
    r, g, b = colorsys.hls_to_rgb(h, l, s)
    return "#%02x%02x%02x" % (int(round(r * 255)), int(round(g * 255)), int(round(b * 255)))


def _default_pedal_color_for(name):
    digest = hashlib.md5(name.encode("utf-8")).digest()
    h = digest[0] / 255.0
    l = 0.46 + (digest[1] / 255.0) * 0.10
    s = 0.60 + (digest[2] / 255.0) * 0.18
    r, g, b = colorsys.hls_to_rgb(h, l, s)
    return "#%02x%02x%02x" % (int(round(r * 255)), int(round(g * 255)), int(round(b * 255)))


def _load_pedal_colors():
    if not PEDAL_COLORS_FILE.exists():
        return {}
    try:
        data = json.loads(PEDAL_COLORS_FILE.read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else {}
    except Exception:
        return {}


def _save_pedal_colors(data):
    PEDAL_COLORS_FILE.write_text(json.dumps(data, indent=2, sort_keys=True), encoding="utf-8", newline="\n")


def _read_py_pedal_color(py_path):
    try:
        tree = ast.parse(py_path.read_text(encoding="utf-8"), filename=str(py_path))
    except Exception:
        return None
    for node in tree.body:
        if isinstance(node, ast.Assign):
            for t in node.targets:
                if isinstance(t, ast.Name) and t.id == "PEDAL_COLOR":
                    if isinstance(node.value, ast.Constant) and isinstance(node.value.value, str):
                        val = node.value.value.strip().lower()
                        if _HEX_COLOR_RE.match(val):
                            return val
    return None


def _inject_py_pedal_color(code_text, hex_color):
    hex_color = hex_color.strip().lower()
    if re.search(r"(?m)^PEDAL_COLOR\s*=\s*['\"]#[0-9a-fA-F]{6}['\"]", code_text):
        return re.sub(
            r"(?m)^PEDAL_COLOR\s*=\s*['\"]#[0-9a-fA-F]{6}['\"]",
            'PEDAL_COLOR = "%s"' % hex_color,
            code_text,
            count=1,
        )
    m = re.search(r"(?m)^USE_MASTER\s*=.*$", code_text)
    if m:
        pos = m.end()
        return code_text[:pos] + ('\nPEDAL_COLOR = "%s"' % hex_color) + code_text[pos:]
    return ('PEDAL_COLOR = "%s"\n' % hex_color) + code_text


def _get_effect_pedal_color(name, py_path=None, color_map=None):
    if py_path is not None and py_path.exists():
        py_col = _read_py_pedal_color(py_path)
        if py_col:
            return py_col
    cmap = color_map if color_map is not None else _load_pedal_colors()
    saved = str(cmap.get(name, "")).strip().lower()
    if _HEX_COLOR_RE.match(saved):
        return saved
    return _default_pedal_color_for(name)


def _read_py_button_actions(py_path):
    """Detecta ações registradas com @action("id", "Label") em um slot Python."""
    actions = [dict(a) for a in project.BASE_ACTIONS]
    seen = {a["id"] for a in actions}
    try:
        src = py_path.read_text(encoding="utf-8")
        tree = ast.parse(src, filename=str(py_path))
    except Exception:
        return actions

    idx = 0
    for stmt in tree.body:
        if not isinstance(stmt, ast.FunctionDef):
            continue
        for dec in stmt.decorator_list:
            if isinstance(dec, ast.Call) and isinstance(dec.func, ast.Name) and dec.func.id == "action":
                if not dec.args or not (isinstance(dec.args[0], ast.Constant) and isinstance(dec.args[0].value, str)):
                    continue
                act_id = dec.args[0].value.strip().lower()
                if not act_id or act_id in seen or idx >= project.FX_MAX_ACTIONS:
                    continue
                label = act_id
                if len(dec.args) >= 2 and isinstance(dec.args[1], ast.Constant) and isinstance(dec.args[1].value, str):
                    label = dec.args[1].value.strip() or act_id
                actions.append({"id": act_id, "code": project.FX_ACT_CUSTOM_BASE + idx, "label": label})
                seen.add(act_id)
                idx += 1
                break
    return actions


def _read_c_button_actions(name, eff=None):
    """Retorna as ações de footswitch registradas por um efeito em C (<NAME>_ACTIONS)."""
    actions = [dict(a) for a in project.BASE_ACTIONS]
    if eff is None:
        eff = project.discover_effects().get(name)
    if eff is not None:
        for a in eff.actions:
            actions.append({"id": a["id"], "code": a["code"], "label": a["label"]})
    return actions


def _normalize_pedal_tag(raw):
    s = re.sub(r"\s+", " ", str(raw or "").strip())
    if len(s) > 24:
        s = s[:24].strip()
    return s or DEFAULT_PEDAL_TAG


def _load_pedal_tags():
    if not PEDAL_TAGS_FILE.exists():
        return {}
    try:
        data = json.loads(PEDAL_TAGS_FILE.read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else {}
    except Exception:
        return {}


def _save_pedal_tags(data):
    PEDAL_TAGS_FILE.write_text(json.dumps(data, indent=2, sort_keys=True, ensure_ascii=False), encoding="utf-8", newline="\n")


def _read_py_pedal_tag(py_path):
    try:
        tree = ast.parse(py_path.read_text(encoding="utf-8"), filename=str(py_path))
    except Exception:
        return None
    for node in tree.body:
        if isinstance(node, ast.Assign):
            for t in node.targets:
                if isinstance(t, ast.Name) and t.id == "PEDAL_TAG":
                    if isinstance(node.value, ast.Constant) and isinstance(node.value.value, str):
                        return _normalize_pedal_tag(node.value.value)
    return None


def _inject_py_pedal_tag(code_text, tag):
    norm = _normalize_pedal_tag(tag)
    line = "PEDAL_TAG = %s" % json.dumps(norm, ensure_ascii=False)
    pat = r"(?m)^PEDAL_TAG\s*=\s*(?:\"[^\"]*\"|'[^']*')"
    if re.search(pat, code_text):
        return re.sub(pat, lambda _m: line, code_text, count=1)
    for anchor in (r"(?m)^PEDAL_COLOR\s*=.*$", r"(?m)^USE_MASTER\s*=.*$"):
        m = re.search(anchor, code_text)
        if m:
            pos = m.end()
            return code_text[:pos] + "\n" + line + code_text[pos:]
    return line + "\n" + code_text


def _read_c_pedal_tag(h_path):
    if not h_path or not h_path.exists():
        return None
    try:
        text = h_path.read_text(encoding="utf-8")
    except Exception:
        return None
    m = re.search(r'(?m)^\s*#\s*define\s+[A-Z0-9_]+_PEDAL_TAG\s+"([^"]+)"', text)
    if m:
        return _normalize_pedal_tag(m.group(1))
    return None


def _get_effect_pedal_tag(name, py_path=None, h_path=None, tag_map=None):
    tmap = tag_map if tag_map is not None else _load_pedal_tags()
    if py_path is not None and py_path.exists():
        py_tag = _read_py_pedal_tag(py_path)
        if py_tag:
            return py_tag
        saved = str(tmap.get(name, "")).strip()
        return _normalize_pedal_tag(saved) if saved else DEFAULT_PEDAL_TAG
    saved = str(tmap.get(name, "")).strip()
    if saved:
        return _normalize_pedal_tag(saved)
    c_tag = _read_c_pedal_tag(h_path)
    return c_tag if c_tag else DEFAULT_PEDAL_TAG


def _read_c_knob_meta(h_path, use_master=True):
    """Extrai labels e unidades de headers C (`- KNOB_X : descrição [ms]` e `<NAME>_KNOB_UNITS(X)`)."""
    meta = {}
    macro_units = {}
    eff_name = h_path.stem.lower() if h_path else ""
    known_choices = _C_KNOB_CHOICES.get(eff_name, {})
    if h_path and h_path.exists():
        try:
            text = h_path.read_text(encoding="utf-8")
            unfolded = re.sub(r"\\\r?\n", " ", text)
            for mm in re.finditer(r"#\s*define\s+[A-Z0-9_]+_KNOB_UNITS\s*\(\s*X\s*\)\s*([^\r\n]+)", unfolded):
                body = mm.group(1)
                for xm in re.finditer(r'X\(\s*(?:KNOB_)?([A-Z0-9_]+)\s*,\s*"([^"]*)"\s*\)', body):
                    macro_units[xm.group(1).strip().upper()] = xm.group(2).strip()
            for m in re.finditer(r"-\s*KNOB_([A-Z0-9_]+)\s*:\s*([^\r\n*]+)", text):
                kn = m.group(1).strip().upper()
                desc = m.group(2).strip()
                desc = re.sub(r"^\(motor\)\s*", "", desc).strip()
                inline_unit = ""
                um = re.search(r"\s*\[([^\[\]\s]{1,10})\]\s*$", desc)
                if um:
                    inline_unit = um.group(1).strip()
                    desc = desc[:um.start()].strip()
                hint = desc.rstrip(":").strip()
                short = re.split(r"\s*\(", hint, maxsplit=1)[0].rstrip(":+ ").strip()
                if not short:
                    short = hint
                unit = macro_units.get(kn, inline_unit)
                if kn and short:
                    ch = known_choices.get(kn)
                    if ch:
                        entry = fixed.parse_knob_range_spec(kn, (0, len(ch) - 1, "snap"))
                        meta[kn] = _meta_from_range_entry(entry, label=short, hint=hint, choices=ch, unit=unit)
                    else:
                        meta[kn] = _raw_knob_meta(label=short, hint=hint, unit=unit)
        except Exception:
            pass
    for kn, unit in macro_units.items():
        if kn not in meta:
            ch = known_choices.get(kn)
            if ch:
                entry = fixed.parse_knob_range_spec(kn, (0, len(ch) - 1, "snap"))
                meta[kn] = _meta_from_range_entry(entry, label=kn, hint=kn, choices=ch, unit=unit)
            else:
                meta[kn] = _raw_knob_meta(label=kn, hint=kn, unit=unit)
    for kn, ch in known_choices.items():
        if kn not in meta:
            entry = fixed.parse_knob_range_spec(kn, (0, len(ch) - 1, "snap"))
            meta[kn] = _meta_from_range_entry(entry, label=kn, hint=kn, choices=ch, unit=macro_units.get(kn, ""))
    if use_master and "MASTER" not in meta:
        meta["MASTER"] = _default_master_meta()
    return meta


def _safe_effect_name(name):
    return bool(re.fullmatch(r"[a-z][a-z0-9_]*", name or ""))


def _read_elf_sram_bytes():
    """Lê tamanho de (.ramtext + .bss) do último fw.elf compilado, ou 0 se indisponível."""
    elf = project.FIRMWARE / "build" / "fw.elf"
    objdump = runner.TOOLCHAIN_BIN / "llvm-objdump.exe"
    if not elf.exists() or not objdump.exists():
        return 0, 0
    try:
        rc, out = runner._run_captured([str(objdump), "-h", str(elf)], project.FIRMWARE)
        if rc != 0:
            return 0, 0
        ramtext = 0
        bss = 0
        for line in out.splitlines():
            m = re.match(r"^\s*\d+\s+(\.\w+)\s+([0-9a-fA-F]+)", line)
            if not m:
                continue
            if m.group(1) == ".ramtext":
                ramtext = int(m.group(2), 16)
            elif m.group(1) == ".bss":
                bss = int(m.group(2), 16)
        return ramtext, bss
    except Exception:
        return 0, 0


def _read_latest_report_summary():
    """Retorna resumo numérico do último firmware_status.bin (fallback quando MIDI está offline)."""
    try:
        import struct
        path = report.latest_status_file()
        if path is None:
            return None
        data = path.read_bytes()
        if len(data) < 1024:
            return None
        w = struct.unpack("<256I", data[:1024])
        if w[0] != 0x7A6B0001:
            return None
        i0, avg, worst = w[15], w[18], w[16]
        cpu_avg = round(100.0 * (1.0 - avg / float(i0)), 1) if i0 else None
        cpu_peak = round(100.0 * (1.0 - worst / float(i0)), 1) if i0 else None
        return {
            "file": str(path.relative_to(project.ROOT)),
            "cpu_avg": max(0.0, min(100.0, cpu_avg)) if cpu_avg is not None else None,
            "cpu_peak": max(0.0, min(100.0, cpu_peak)) if cpu_peak is not None else None,
            "overruns": int(w[17]),
            "clips": int(w[31]),
            "store_count": int(w[86] & 0xFF) if w[86] else None,
            "active_bank": int((w[86] >> 8) & 0xFF) if w[86] else int(w[46] & 0xF),
            "flash_saves": int(w[91]),
            "flash_save_rc": int(w[90]),
            "flash_boot_rc": int(w[89]),
            "catalog_count": int((w[86] >> 24) & 0xFF) if w[86] else None,
        }
    except Exception:
        return None


def build_state():
    data = project.load_manifest()
    c_effects = project.discover_effects()
    raw_banks = data.get("banks", [])
    mc = project.max_chain()

    bank_map = {}  # effect_name -> [1-based bank indices]
    banks_out = []
    for i, b in enumerate(raw_banks, 1):
        eff = b.get("effect")
        eff2 = b.get("effect2") or None
        if eff:
            bank_map.setdefault(eff, [])
            if i not in bank_map[eff]:
                bank_map[eff].append(i)
        if eff2:
            bank_map.setdefault(eff2, [])
            if i not in bank_map[eff2]:
                bank_map[eff2].append(i)
        for s_num in range(3, mc + 1):
            extra_eff = b.get("effect%d" % s_num) or None
            if extra_eff:
                bank_map.setdefault(extra_eff, [])
                if i not in bank_map[extra_eff]:
                    bank_map[extra_eff].append(i)
        py_p = project.SLOTS_PY / (eff + ".py") if eff else None
        c_p = project.SLOTS / (eff + ".c") if eff else None
        use_master = bool(b.get("use_master", True))
        knob_meta = {}
        if not eff:
            origin = "empty"
            knobs = []
        elif py_p and py_p.exists():
            origin = "python"
            knobs, _defs, _um, knob_meta = _read_py_meta(py_p)
            if not knobs and eff in c_effects:
                knobs = [k[5:] for k in c_effects[eff].knobs]
        elif c_p and c_p.exists():
            origin = "c"
            knobs = [k[5:] for k in c_effects[eff].knobs] if eff in c_effects else []
            knob_meta = _read_c_knob_meta(project.SLOTS / (eff + ".h"), use_master=use_master)
        else:
            origin = "missing"
            knobs = []
        entry_out = {
            "index": i,
            "name": str(b.get("name", "") or "").strip()[:32],
            "seg": b.get("seg", " "),
            "rgb": b.get("rgb", [0, 0, 0]),
            "effect": eff,
            "effect2": eff2,
            "use_master": use_master,
            "origin": origin,
            "knobs": knobs,
            "knob_meta": knob_meta,
        }
        if b.get("knobs1") is not None:
            entry_out["knobs1"] = b["knobs1"]
        if b.get("knobs2") is not None:
            entry_out["knobs2"] = b["knobs2"]
        for s_num in range(3, mc + 1):
            ek, kk = "effect%d" % s_num, "knobs%d" % s_num
            if b.get(ek) is not None:
                entry_out[ek] = b[ek]
            if b.get(kk) is not None:
                entry_out[kk] = b[kk]
        banks_out.append(entry_out)

    # Reúne todos os efeitos (Python e C)
    seen = set()
    effects_out = []
    eff_btn_ids = {}
    color_map = _load_pedal_colors()
    tag_map = _load_pedal_tags()
    if project.SLOTS_PY.is_dir():
        for py_file in sorted(project.SLOTS_PY.glob("*.py")):
            if py_file.name.startswith("_"):
                continue
            name = py_file.stem
            seen.add(name)
            knobs, defaults, um, knob_meta = _read_py_meta(py_file)
            btn_acts = _read_py_button_actions(py_file)
            eff_btn_ids[name] = [a["id"] for a in btn_acts]
            ce = c_effects.get(name)
            effects_out.append({
                "name": name,
                "origin": "python",
                "editable": True,
                "banks": bank_map.get(name, []),
                "knobs": knobs,
                "knob_meta": knob_meta,
                "button_actions": btn_acts,
                "default_knobs": defaults,
                "use_master": um,
                "pedal_color": _get_effect_pedal_color(name, py_file, color_map),
                "pedal_tag": _get_effect_pedal_tag(name, py_file, None, tag_map),
                "ram_a_bytes": ce.ram_a_bytes if ce else None,
                "ram_b_bytes": ce.ram_b_bytes if ce else None,
            })

    for name, eff in sorted(c_effects.items()):
        if name in seen:
            continue
        um = csim.effect_use_master(name)
        btn_acts = _read_c_button_actions(name, eff)
        eff_btn_ids[name] = [a["id"] for a in btn_acts]
        effects_out.append({
            "name": name,
            "origin": "c",
            "editable": False,
            "banks": bank_map.get(name, []),
            "knobs": [k[5:] for k in eff.knobs],
            "knob_meta": _read_c_knob_meta(eff.header, use_master=um),
            "button_actions": btn_acts,
            "default_knobs": {},
            "use_master": um,
            "pedal_color": _get_effect_pedal_color(name, None, color_map),
            "pedal_tag": _get_effect_pedal_tag(name, None, eff.header, tag_map),
            "ram_a_bytes": eff.ram_a_bytes,
            "ram_b_bytes": eff.ram_b_bytes,
        })

    # Preenche buttons1/buttons2 em cada banco com valor salvo ou padrão inteligente
    for b_out, b_raw in zip(banks_out, raw_banks):
        eff = b_out.get("effect")
        eff2 = b_out.get("effect2")
        is_chained = bool(eff and eff2)
        eff_obj1 = c_effects.get(eff)
        eff_obj2 = c_effects.get(eff2) if eff2 else None
        try:
            bm1 = project.normalize_button_map(b_raw.get("buttons1"), eff_obj1)
        except Exception:
            bm1 = None
        if bm1 is None:
            bm1 = project.default_button_map(eff, is_chained, 0, eff_obj1)
        try:
            bm2 = project.normalize_button_map(b_raw.get("buttons2"), eff_obj2)
        except Exception:
            bm2 = None
        if bm2 is None:
            bm2 = project.default_button_map(eff2, True, 1, eff_obj2) if eff2 else {k: ["none", "none"] for k in project.BTN_KEYS}
        b_out["buttons1"] = bm1
        b_out["buttons2"] = bm2
        for s_num in range(3, mc + 1):
            ek, bk = "effect%d" % s_num, "buttons%d" % s_num
            extra_eff = b_raw.get(ek) or None
            if extra_eff:
                eff_obj_n = c_effects.get(extra_eff)
                try:
                    bm_n = project.normalize_button_map(b_raw.get(bk), eff_obj_n)
                except Exception:
                    bm_n = None
                if bm_n is None:
                    bm_n = project.default_button_map(extra_eff, True, s_num - 1, eff_obj_n)
                b_out[bk] = bm_n

    bin_path = project.FIRMWARE / "build" / "tankg_fx_app.bin"
    ramtext_sz, bss_sz = _read_elf_sram_bytes()
    if bin_path.exists():
        sz = bin_path.stat().st_size
        fw_info = {
            "exists": True,
            "size": sz,
            "max_size": runner.MAX_APP_BYTES,
            "pct": round(100.0 * sz / runner.MAX_APP_BYTES, 1),
            "sha": runner.sha256_of(bin_path),
            "ramtext": ramtext_sz,
            "bss": bss_sz,
            "sram_used": ramtext_sz + bss_sz,
            "sram_max": runner.MAX_BSS_BYTES,
        }
    else:
        fw_info = {
            "exists": False,
            "size": 0,
            "max_size": runner.MAX_APP_BYTES,
            "pct": 0.0,
            "sha": "",
            "ramtext": ramtext_sz,
            "bss": bss_sz,
            "sram_used": ramtext_sz + bss_sz,
            "sram_max": runner.MAX_BSS_BYTES,
        }

    return {
        "num_banks": project.num_banks(),
        "max_chain": mc,
        "banks": banks_out,
        "effects": effects_out,
        "catalog": [{"id": i, "name": n} for i, n in enumerate(project.catalog_list(c_effects))],
        "audio_clips": list_audio_clips(),
        "templates": [{"id": k, "title": v.title} for k, v in templates.TEMPLATES.items()],
        "seg_chars": segfont.available_chars(),
        "firmware": fw_info,
        "last_report": _read_latest_report_summary(),
    }


def load_effect_detail(name):
    if not _safe_effect_name(name):
        raise project.TgfxError("nome de efeito inválido: %r" % (name,))
    state = build_state()
    entry = next((e for e in state["effects"] if e["name"] == name), None)
    if entry is None:
        raise project.TgfxError("efeito não encontrado: %s" % name)
    if entry["origin"] == "python":
        code = (project.SLOTS_PY / (name + ".py")).read_text(encoding="utf-8")
    else:
        c_path = project.SLOTS / (name + ".c")
        code = c_path.read_text(encoding="utf-8") if c_path.exists() else ""
    out = dict(entry)
    out["code"] = code
    return out


# ------------------------------------------------------------------ handlers de ação

def save_banks(payload):
    banks = payload.get("banks")
    if not isinstance(banks, list) or not (1 <= len(banks) <= 16):
        raise project.TgfxError("lista de bancos inválida (use de 1 a 16 bancos)")

    req_n = payload.get("num_banks")
    target_n = int(req_n) if req_n is not None else len(banks)
    if target_n != len(banks):
        raise project.TgfxError("num_banks (%d) difere da quantidade de bancos (%d)" % (target_n, len(banks)))

    if target_n != project.num_banks():
        project.set_num_banks(target_n)

    # Garante que slots Python selecionados estejam transpilados
    mc = project.max_chain()
    clean_banks = []
    for i, b in enumerate(banks, 1):
        eff = b.get("effect") or None
        if eff is not None:
            eff = str(eff).strip()
            if not eff or eff.lower() in ("none", "null", "vazio"):
                eff = None
        if eff is not None:
            py_p = project.SLOTS_PY / (eff + ".py")
            if py_p.exists():
                transpile.transpile_file(py_p, write=True)
        eff2 = b.get("effect2") or None
        if eff2 is not None:
            eff2 = str(eff2).strip()
            if not eff2 or eff2.lower() in ("none", "null", "vazio"):
                eff2 = None
        if eff2 is not None:
            py_p2 = project.SLOTS_PY / (eff2 + ".py")
            if py_p2.exists():
                transpile.transpile_file(py_p2, write=True)
        seg = str(b.get("seg", " "))
        segfont.parse_seg(seg)
        rgb = b.get("rgb", [0, 0, 0])
        if not (isinstance(rgb, list) and len(rgb) == 3 and all(isinstance(v, (int, float)) for v in rgb)):
            raise project.TgfxError("banco %d: rgb deve ser [R, G, B]" % i)
        rgb_i = [max(0, min(255, int(round(v)))) for v in rgb]
        ch_name = re.sub(r"\s+", " ", str(b.get("name", "") or "").strip())[:32]
        entry = {
            "seg": seg,
            "rgb": rgb_i,
            "effect": eff,
            "use_master": bool(b.get("use_master", True)),
        }
        if ch_name:
            entry["name"] = ch_name
        if eff2 is not None:
            entry["effect2"] = eff2
        k1 = project._normalize_knob_array(b.get("knobs1"))
        k2 = project._normalize_knob_array(b.get("knobs2"))
        if k1 is not None:
            entry["knobs1"] = k1
        if k2 is not None:
            entry["knobs2"] = k2
        effects_after = project.discover_effects()
        eff_obj1 = effects_after.get(eff) if eff else None
        eff_obj2 = effects_after.get(eff2) if eff2 else None
        bm1 = project.normalize_button_map(b.get("buttons1"), eff_obj1)
        bm2 = project.normalize_button_map(b.get("buttons2"), eff_obj2)
        if eff is not None and bm1 is not None:
            entry["buttons1"] = bm1
        if eff2 is not None and bm2 is not None:
            entry["buttons2"] = bm2
        for s_num in range(3, mc + 1):
            ek, kk, bk = "effect%d" % s_num, "knobs%d" % s_num, "buttons%d" % s_num
            eff_n = b.get(ek) or None
            if eff_n is not None:
                eff_n = str(eff_n).strip()
                if not eff_n or eff_n.lower() in ("none", "null", "vazio"):
                    eff_n = None
            if eff_n is not None:
                py_pn = project.SLOTS_PY / (eff_n + ".py")
                if py_pn.exists():
                    transpile.transpile_file(py_pn, write=True)
                entry[ek] = eff_n
            k_n = project._normalize_knob_array(b.get(kk))
            if k_n is not None:
                entry[kk] = k_n
            if eff_n is not None:
                eff_obj_n = project.discover_effects().get(eff_n)
                bm_n = project.normalize_button_map(b.get(bk), eff_obj_n)
                if bm_n is not None:
                    entry[bk] = bm_n
        clean_banks.append(entry)

    data = {"banks": clean_banks}
    effects = project.discover_effects()
    project.validate_manifest(data, effects)
    project.save_manifest(data)
    project.generate(write=True)
    return {"ok": True, "state": build_state()}


def create_effect(payload):
    name = str(payload.get("name", "")).strip().lower()
    if not _safe_effect_name(name):
        raise project.TgfxError("nome inválido %r: use letras minúsculas, números e _ (começando por letra)" % name)
    tpl_name = str(payload.get("template", "blank")).strip()
    if tpl_name not in templates.TEMPLATES:
        raise project.TgfxError("modelo inválido: %r" % tpl_name)
    project.SLOTS_PY.mkdir(parents=True, exist_ok=True)
    py_path = project.SLOTS_PY / (name + ".py")
    if py_path.exists() or (project.SLOTS / (name + ".c")).exists():
        raise project.TgfxError("já existe um efeito chamado '%s'" % name)

    tpl = templates.TEMPLATES[tpl_name]
    _h, _c, py_text = templates.render(tpl_name, name, tpl.knobs)
    py_text = py_text.replace("proto/%s.py" % name, "slots_py/%s.py" % name)
    raw_col = str(payload.get("pedal_color", "")).strip().lower()
    pedal_color = raw_col if _HEX_COLOR_RE.match(raw_col) else _random_pedal_color()
    py_text = _inject_py_pedal_color(py_text, pedal_color)
    if payload.get("pedal_tag") is not None and str(payload.get("pedal_tag", "")).strip() != "":
        py_text = _inject_py_pedal_tag(py_text, _normalize_pedal_tag(payload.get("pedal_tag")))
    py_path.write_text(py_text, encoding="utf-8", newline="\n")
    transpile.transpile_file(py_path, write=True)

    bank = payload.get("bank")
    if bank is not None and str(bank).strip() != "":
        bank_i = int(bank)
        data = project.load_manifest()
        if not (1 <= bank_i <= len(data["banks"])):
            raise project.TgfxError("banco inválido: %d" % bank_i)
        data["banks"][bank_i - 1]["effect"] = name
        if payload.get("seg"):
            segfont.parse_seg(payload["seg"])
            data["banks"][bank_i - 1]["seg"] = str(payload["seg"])
        if payload.get("rgb"):
            rgb = [max(0, min(255, int(v))) for v in payload["rgb"]]
            if len(rgb) == 3:
                data["banks"][bank_i - 1]["rgb"] = rgb
        project.save_manifest(data)
        project.generate(write=True)

    return {"ok": True, "name": name, "code": py_text, "state": build_state()}


def set_effect_color(name, payload):
    if not _safe_effect_name(name):
        raise project.TgfxError("nome inválido: %r" % (name,))
    raw_col = str(payload.get("color", "")).strip().lower()
    if not _HEX_COLOR_RE.match(raw_col):
        raise project.TgfxError("cor inválida: %r (use #rrggbb)" % (raw_col,))
    py_path = project.SLOTS_PY / (name + ".py")
    new_code = None
    if py_path.exists():
        old_code = py_path.read_text(encoding="utf-8")
        new_code = _inject_py_pedal_color(old_code, raw_col)
        py_path.write_text(new_code, encoding="utf-8", newline="\n")
    else:
        cmap = _load_pedal_colors()
        cmap[name] = raw_col
        _save_pedal_colors(cmap)
    res = {"ok": True, "name": name, "pedal_color": raw_col, "state": build_state()}
    if new_code is not None:
        res["code"] = new_code
    return res


def set_effect_tag(name, payload):
    if not _safe_effect_name(name):
        raise project.TgfxError("nome inválido: %r" % (name,))
    tag = _normalize_pedal_tag(payload.get("tag", ""))
    py_path = project.SLOTS_PY / (name + ".py")
    new_code = None
    if py_path.exists():
        old_code = py_path.read_text(encoding="utf-8")
        new_code = _inject_py_pedal_tag(old_code, tag)
        py_path.write_text(new_code, encoding="utf-8", newline="\n")
    else:
        tmap = _load_pedal_tags()
        tmap[name] = tag
        _save_pedal_tags(tmap)
    res = {"ok": True, "name": name, "pedal_tag": tag, "state": build_state()}
    if new_code is not None:
        res["code"] = new_code
    return res


def save_effect(name, payload):
    if not _safe_effect_name(name):
        raise project.TgfxError("nome de efeito inválido: %r" % (name,))
    py_path = project.SLOTS_PY / (name + ".py")
    if not py_path.exists():
        raise project.TgfxError("apenas slots Python (slots_py/*.py) podem ser editados aqui")
    code = payload.get("code")
    if not isinstance(code, str):
        raise project.TgfxError("campo 'code' ausente")

    py_path.write_text(code, encoding="utf-8", newline="\n")
    try:
        h_out, c_out, tr = transpile.transpile_file(py_path, write=True)
    except Exception as exc:
        return {"ok": False, "saved": True, "error": str(exc)}

    findings = lint.lint_file(h_out) + lint.lint_file(c_out)
    errs = [str(f) for f in findings if f.level == "E"]
    warns = [str(f) for f in findings if f.level == "W"]
    if errs:
        return {"ok": False, "saved": True, "error": "\n".join(errs), "warnings": warns}

    data = project.load_manifest()
    if any(b.get("effect") == name for b in data.get("banks", [])):
        project.generate(write=True)

    return {
        "ok": True,
        "saved": True,
        "ram_a_bytes": tr.ram_a_bytes,
        "ram_b_bytes": tr.ram_b_bytes,
        "knobs": [k[5:] for k in tr.knobs],
        "warnings": warns,
        "state": build_state(),
    }


def delete_effect(name):
    if not _safe_effect_name(name):
        raise project.TgfxError("nome de efeito inválido: %r" % (name,))
    py_path = project.SLOTS_PY / (name + ".py")
    if not py_path.exists():
        raise project.TgfxError("apenas slots Python (slots_py/*.py) podem ser excluídos")
    py_path.unlink()
    for target in (project.SLOTS / (name + ".h"), project.SLOTS / (name + ".c")):
        if target.exists():
            txt = target.read_text(encoding="utf-8")
            if transpile.GENERATED_TAG in txt:
                target.unlink()
    data = project.load_manifest()
    changed = False
    for b in data.get("banks", []):
        if b.get("effect") == name:
            b["effect"] = None
            changed = True
    if changed:
        project.save_manifest(data)
        project.generate(write=True)
    return {"ok": True, "state": build_state()}


def _is_c_effect(name):
    if not _safe_effect_name(name):
        return False
    return not (project.SLOTS_PY / (name + ".py")).exists() and (project.SLOTS / (name + ".c")).exists()


def _exec_effect_code(code, label):
    tools_str = str(project.TOOLS)
    if tools_str not in sys.path:
        sys.path.insert(0, tools_str)
    mod = types.ModuleType("webui_slot_preview")
    mod.__file__ = label
    compiled = compile(code, label, "exec")
    exec(compiled, mod.__dict__)
    if not hasattr(mod, "process"):
        raise sim.SimError("o código precisa definir `def process(ctx, L, R, n):`")
    return mod


def test_effect_offline(payload):
    name = str(payload.get("name", "preview")).strip()
    name2 = str(payload.get("name2") or "").strip() or None
    if name2 and name2.lower() in ("none", "null", "vazio"):
        name2 = None
    code = payload.get("code")
    clip_id = str(payload.get("clip", "arpejo_guitarra")).strip()
    tail_s = float(payload.get("tail_s", 1.0))
    tail_s = max(0.0, min(4.0, tail_s))

    wav_in = clip_path(clip_id)
    samples, _src_rate = sim.read_wav(wav_in)

    knobs = {}
    for k, v in (payload.get("knobs") or {}).items():
        idx = fixed.knob_index(k)
        knobs[idx] = max(0, min(1023, int(v)))

    events = []
    for ev in (payload.get("events") or []):
        events.append(sim.parse_event(str(ev)))

    knob_info = None
    stage1_master = False if name2 else None
    if _is_c_effect(name):
        try:
            res = csim.run_c_effect(name, samples, knobs=knobs, events=events, tail_s=tail_s, master=stage1_master)
        except Exception as exc:
            return {"ok": False, "error": str(exc)}
    else:
        if code is None:
            if not _safe_effect_name(name):
                raise project.TgfxError("efeito inválido para teste offline")
            py_path = project.SLOTS_PY / (name + ".py")
            if not py_path.exists():
                raise project.TgfxError("efeito não encontrado em slots_py/ nem em firmware/slots/: %s" % name)
            code = py_path.read_text(encoding="utf-8")
            label = str(py_path)
        else:
            label = "slots_py/%s.py" % (name if _safe_effect_name(name) else "editor")

        k_list, k_defs, k_um, k_meta = _read_py_meta_text(code, label)
        knob_info = {"knobs": k_list, "knob_meta": k_meta, "default_knobs": k_defs, "use_master": k_um}

        try:
            mod = _exec_effect_code(code, label)
        except SyntaxError as exc:
            return {"ok": False, "error": "Erro de sintaxe na linha %s: %s" % (exc.lineno or "?", exc.msg)}
        except Exception as exc:
            return {"ok": False, "error": "Erro ao carregar código: %s" % exc}

        try:
            res = sim.run_effect(mod, samples, knobs=knobs, events=events, tail_s=tail_s, master=stage1_master)
        except Exception as exc:
            return {"ok": False, "error": str(exc)}

    if name2:
        if not _safe_effect_name(name2):
            raise project.TgfxError("efeito 2 inválido para teste offline: %r" % (name2,))
        t1_elapsed = res["elapsed"]
        peak_in = res["peak_in"]
        if _is_c_effect(name2):
            try:
                mono_mid = [(l + r) >> 1 for l, r in zip(res["out_l"], res["out_r"])]
                res2 = csim.run_c_effect(name2, mono_mid, knobs=knobs, events=[], tail_s=0.0, master=None)
            except Exception as exc:
                return {"ok": False, "error": "Erro no efeito 2 (%s): %s" % (name2, exc)}
        else:
            py_path2 = project.SLOTS_PY / (name2 + ".py")
            if not py_path2.exists():
                raise project.TgfxError("efeito 2 não encontrado: %s" % name2)
            code2 = py_path2.read_text(encoding="utf-8")
            try:
                mod2 = _exec_effect_code(code2, str(py_path2))
                res2 = sim.run_effect(mod2, res["out_l"], knobs=knobs, events=[], tail_s=0.0, in_r=res["out_r"])
            except Exception as exc:
                return {"ok": False, "error": "Erro no efeito 2 (%s): %s" % (name2, exc)}
        res = {
            "out_l": res2["out_l"],
            "out_r": res2["out_r"],
            "peak_in": peak_in,
            "peak_out": res2["peak_out"],
            "clips": int(res["clips"]) + int(res2["clips"]),
            "dc_l": res2["dc_l"],
            "seconds": res2["seconds"],
            "elapsed": t1_elapsed + res2["elapsed"],
        }

    sim.write_wav(LAST_OUT_WAV, res["out_l"], res["out_r"])
    # Forma de onda mono combinada (pico de L/R)
    mono_out = [l if abs(l) >= abs(r) else r for l, r in zip(res["out_l"], res["out_r"])]
    stamp = int(time.time() * 1000)
    resp = {
        "ok": True,
        "peak_in_dbfs": round(fixed.dbfs(res["peak_in"]), 1),
        "peak_out_dbfs": round(fixed.dbfs(res["peak_out"]), 1),
        "clips": int(res["clips"]),
        "dc_l": round(res["dc_l"], 1),
        "seconds": round(res["seconds"], 2),
        "elapsed_ms": int(round(res["elapsed"] * 1000)),
        "wave_in": waveform_bars(samples, 220),
        "wave_out": waveform_bars(mono_out, 220),
        "in_url": "/api/audio/clip/%s?t=%d" % (urllib.parse.quote(clip_id), stamp),
        "out_url": "/api/audio/last?t=%d" % stamp,
    }
    if knob_info is not None:
        resp["knob_info"] = knob_info
    return resp


def upload_custom_wav(payload):
    b64 = payload.get("data_b64")
    if not isinstance(b64, str) or not b64:
        raise project.TgfxError("dados de áudio vazios")
    if "," in b64:
        b64 = b64.split(",", 1)[1]
    raw = base64.b64decode(b64)
    if len(raw) > MAX_UPLOAD_BYTES:
        raise project.TgfxError("arquivo muito grande (máx 20 MB)")
    ensure_fixed_audio()
    with tempfile.NamedTemporaryFile(suffix=".wav", delete=False) as tf:
        tmp_path = Path(tf.name)
        tf.write(raw)
    try:
        samples, _src_rate = sim.read_wav(tmp_path)
    finally:
        if tmp_path.exists():
            tmp_path.unlink()
    _write_mono_wav(CUSTOM_WAV, samples)
    _CLIP_CACHE.pop("personalizado", None)
    return {"ok": True, "duration_s": round(len(samples) / float(fixed.FS), 2), "state": build_state()}


# ------------------------------------------------------------------ streaming em tempo real

LIVE_CHUNK_BLOCKS = 48                    # 48 * 64 = 3072 frames (~69,66 ms por chunk)
_CLIP_CACHE = {}                          # clip_id -> (mtime_ns, padded_samples)
_LIVE_LOCK = threading.Lock()
_LIVE = {
    "active": False,
    "stages": [],
    "buttons": [],
    "use_master": True,
    "master_raw": 512,
    "clip_id": "",
    "samples": [],
    "pos": 0,
    "total_clips": 0,
}


def _close_stage_host(stage):
    if stage and stage.get("host") is not None:
        try:
            stage["host"].close()
        except Exception:
            pass
        stage["host"] = None


def _close_live_host_unlocked():
    for st in (_LIVE.get("stages") or []):
        _close_stage_host(st)
    _LIVE["stages"] = []
    _LIVE["buttons"] = []


def close_live_host():
    with _LIVE_LOCK:
        _LIVE["active"] = False
        _close_live_host_unlocked()


def _load_clip_padded(clip_id):
    p = clip_path(clip_id)
    mtime_ns = p.stat().st_mtime_ns
    cached = _CLIP_CACHE.get(clip_id)
    if cached and cached[0] == mtime_ns:
        return cached[1]
    samples, _sr = sim.read_wav(p)
    pad = (-len(samples)) % fixed.BLOCK
    if pad:
        samples = list(samples) + [0] * pad
    if not samples:
        samples = [0] * fixed.BLOCK
    _CLIP_CACHE[clip_id] = (mtime_ns, samples)
    return samples


def _init_live_ctx(mod, knobs_dict):
    ctx = sim.Ctx()
    sim.configure_ctx_knobs(ctx, mod, knobs_dict)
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
    ctx.knob_changed = 0xFFFF
    if hasattr(mod, "init"):
        mod.init(ctx)
    return ctx


def _build_live_stage(name, code, knobs_dict):
    """Cria um estágio de tempo real ('c' ou 'py') com use_master=False (MASTER é aplicado no final)."""
    if _is_c_effect(name):
        csim.ensure_tcc()
        exe = csim.build_host(name)
        host = csim.HostProcess(exe)
        try:
            knobs16 = csim.knobs_to_16(knobs_dict or {})
            use_master = csim.effect_use_master(name)
            rgb = csim.effect_rgb(name)
            meta = host.reset(knobs16, use_master=False, rgb=rgb, engaged=True)
        except Exception:
            host.close()
            raise
        eff_obj = project.discover_effects().get(name)
        act_ids = [a["id"] for a in (eff_obj.actions if eff_obj else [])]
        return {
            "kind": "c",
            "name": name,
            "host": host,
            "knobs16": knobs16,
            "use_master": use_master,
            "bypassed": int(meta["bypassed"]),
            "rgb": list(meta["rgb"]),
            "act_rgb": [list(c) for c in meta["act_rgb"]],
            "action_ids": act_ids,
            "base_rgb": list(rgb),
        }, None

    if code is None:
        if not _safe_effect_name(name):
            raise project.TgfxError("efeito inválido para reprodução em tempo real: %r" % (name,))
        py_path = project.SLOTS_PY / (name + ".py")
        if not py_path.exists():
            raise project.TgfxError("efeito não encontrado em slots_py/ nem em firmware/slots/: %s" % name)
        code = py_path.read_text(encoding="utf-8")
        label = str(py_path)
    else:
        label = "slots_py/%s.py" % (name if _safe_effect_name(name) else "editor")

    k_list, k_defs, k_um, k_meta = _read_py_meta_text(code, label)
    knob_info = {"knobs": k_list, "knob_meta": k_meta, "default_knobs": k_defs, "use_master": k_um}
    mod = _exec_effect_code(code, label)
    ctx = _init_live_ctx(mod, knobs_dict or {})
    py_actions = []
    for attr in dir(mod):
        obj = getattr(mod, attr, None)
        if callable(obj) and hasattr(obj, "_tg_action_id"):
            py_actions.append((obj._tg_action_id, obj))
    return {
        "kind": "py",
        "name": name,
        "mod": mod,
        "ctx": ctx,
        "last_ctrl": list(ctx.knob),
        "use_master": bool(getattr(mod, "USE_MASTER", True)),
        "bypassed": int(ctx.bypassed),
        "rgb": list(ctx.rgb),
        "act_rgb": [list(c) for c in ctx.act_rgb],
        "action_ids": [a[0] for a in py_actions],
        "action_fns": {a[0]: (idx, a[1]) for idx, a in enumerate(py_actions)},
    }, knob_info


def _action_ring_rgb_live(stage, act_id, base_rgb):
    if not stage or not act_id or act_id == "none":
        return None
    r_main = stage.get("rgb") or [0, 0, 0]
    br = r_main if any(r_main) else base_rgb
    if act_id == "bypass":
        if stage["bypassed"]:
            return [c >> 3 if (c >> 3) else (4 if c else 0) for c in br]
        return list(br)
    if act_id == "focus":
        return None
    if stage["bypassed"]:
        return None
    act_ids = stage.get("action_ids") or []
    if act_id in act_ids:
        idx = act_ids.index(act_id)
        act_rgb = stage.get("act_rgb") or []
        col = act_rgb[idx] if idx < len(act_rgb) else [0, 0, 0]
        return list(col) if any(col) else None
    return None


_LIVE_DEFAULT_RGB = [
    [16, 36, 64],
    [8, 48, 48],
    [48, 24, 8],
    [40, 8, 48],
    [8, 48, 16],
]


def _combined_live_rgb(stages, buttons_list=None):
    stages = list(stages or [])
    n = len(stages)
    is_chained = n > 1
    bms = []
    bases = []
    for i, st in enumerate(stages):
        bm = buttons_list[i] if (buttons_list and i < len(buttons_list) and buttons_list[i]) else None
        if not bm:
            bm = project.default_button_map(st["name"], is_chained, i)
        bms.append(bm)
        bases.append(st.get("base_rgb") if st.get("base_rgb") else _LIVE_DEFAULT_RGB[i % len(_LIVE_DEFAULT_RGB)])

    out = []
    all_none = True
    for key in project.BTN_KEYS:
        taps = []
        holds = []
        for i in range(n):
            t_act, h_act = bms[i].get(key, ["none", "none"])
            taps.append(t_act)
            holds.append(h_act)
            if t_act != "none" or h_act != "none":
                all_none = False
        col = None
        for i in range(n):
            col = _action_ring_rgb_live(stages[i], taps[i], bases[i])
            if col:
                break
        if not col:
            for i in range(n):
                col = _action_ring_rgb_live(stages[i], holds[i], bases[i])
                if col:
                    break
        out.append(col or [0, 0, 0])
    if all_none and n > 0 and not stages[0]["bypassed"]:
        out[0] = list(bases[0])
    return out


def live_start(payload):
    code = payload.get("code")
    code2 = payload.get("code2")
    clip_id = str(payload.get("clip", "di_guitarra_1")).strip()
    keep_pos = bool(payload.get("keep_pos", False))

    raw_effects = payload.get("effects")
    if isinstance(raw_effects, list):
        effects = []
        for item in raw_effects:
            nm = str(item or "").strip()
            if nm and nm.lower() not in ("none", "null", "vazio"):
                effects.append(nm)
    else:
        name = str(payload.get("name", "live")).strip()
        name2 = str(payload.get("name2") or "").strip() or None
        if name2 and name2.lower() in ("none", "null", "vazio"):
            name2 = None
        effects = [name] + ([name2] if name2 else [])

    if not effects:
        return {"ok": False, "error": "Nenhum efeito informado para reprodução em tempo real."}

    max_c = project.max_chain()
    effects = effects[:max_c]

    raw_knobs_list = payload.get("knobs_list")
    if isinstance(raw_knobs_list, list):
        knobs_list = [k if isinstance(k, dict) else {} for k in raw_knobs_list]
    else:
        k1 = payload.get("knobs1") if payload.get("knobs1") is not None else (payload.get("knobs") or {})
        k2 = payload.get("knobs2") if payload.get("knobs2") is not None else (payload.get("knobs") or {})
        knobs_list = [k1, k2]

    raw_buttons_list = payload.get("buttons_list")
    if isinstance(raw_buttons_list, list):
        buttons_in = raw_buttons_list
    else:
        buttons_in = [payload.get("buttons1"), payload.get("buttons2")]

    master_raw = payload.get("master")
    if master_raw is None:
        master_raw = (knobs_list[0] if knobs_list else {}).get("MASTER", 512)
    master_raw = max(0, min(1023, int(round(master_raw))))

    samples = _load_clip_padded(clip_id)

    stages = []
    knob_info1 = None
    for i, eff_name in enumerate(effects):
        k_dict = knobs_list[i] if i < len(knobs_list) else {}
        eff_code = code if i == 0 else (code2 if i == 1 else None)
        try:
            st, ki = _build_live_stage(eff_name, eff_code, k_dict)
            if i == 0:
                knob_info1 = ki
            stages.append(st)
        except SyntaxError as exc:
            for prev in stages:
                _close_stage_host(prev)
            return {"ok": False, "error": "Erro de sintaxe (FX%d) na linha %s: %s" % (i + 1, exc.lineno or "?", exc.msg)}
        except Exception as exc:
            for prev in stages:
                _close_stage_host(prev)
            return {"ok": False, "error": "Erro ao iniciar FX%d (%s): %s" % (i + 1, eff_name, exc)}

    use_master = payload.get("use_master")
    if use_master is None:
        use_master = any(bool(s["use_master"]) for s in stages)
    else:
        use_master = bool(use_master)

    is_chained = len(stages) > 1
    bms = []
    for i, eff_name in enumerate(effects):
        raw_bm = buttons_in[i] if i < len(buttons_in) else None
        bm = project.normalize_button_map(raw_bm) or project.default_button_map(eff_name, is_chained, i)
        bms.append(bm)

    with _LIVE_LOCK:
        prev_pos = _LIVE["pos"] if (keep_pos and _LIVE["active"]) else 0
        pos = ((prev_pos % len(samples)) // fixed.BLOCK) * fixed.BLOCK
        _close_live_host_unlocked()
        _LIVE["active"] = True
        _LIVE["stages"] = stages
        _LIVE["buttons"] = bms
        _LIVE["use_master"] = use_master
        _LIVE["master_raw"] = master_raw
        _LIVE["clip_id"] = clip_id
        _LIVE["samples"] = samples
        _LIVE["pos"] = pos
        _LIVE["total_clips"] = 0 if not keep_pos else _LIVE["total_clips"]
        rgb_copy = _combined_live_rgb(stages, bms)
        byp_list = [int(s["bypassed"]) for s in stages]

    resp = {
        "ok": True,
        "duration_s": round(len(samples) / float(fixed.FS), 2),
        "pos_s": round(pos / float(fixed.FS), 2),
        "bypassed": byp_list[0],
        "bypassed2": byp_list[1] if len(byp_list) > 1 else 0,
        "bypassed_list": byp_list,
        "rgb": rgb_copy,
    }
    if knob_info1 is not None:
        resp["knob_info"] = knob_info1
    return resp


def live_set_clip(payload):
    clip_id = str(payload.get("clip", "")).strip()
    samples = _load_clip_padded(clip_id)
    with _LIVE_LOCK:
        _LIVE["clip_id"] = clip_id
        _LIVE["samples"] = samples
        _LIVE["pos"] = 0
        dur_s = round(len(samples) / float(fixed.FS), 2)
    return {"ok": True, "clip": clip_id, "duration_s": dur_s}


def _apply_stage_knobs(stage, knobs_dict):
    if not stage or not knobs_dict:
        return
    if stage["kind"] == "c":
        arr = stage["knobs16"]
        for k, v in knobs_dict.items():
            idx = fixed.knob_index(k)
            arr[idx] = max(0, min(1023, int(v)))
    else:
        ctx = stage["ctx"]
        for k, v in knobs_dict.items():
            idx = fixed.knob_index(k)
            ctx.knob[idx] = max(0, min(1023, int(v)))


def _dispatch_live_action(stage, act_id):
    if not stage or not act_id or act_id in ("none", "focus"):
        return []
    if act_id == "bypass":
        stage["bypassed"] ^= 1
        if stage["kind"] == "py":
            stage["ctx"].bypassed = stage["bypassed"]
        return []
    if stage["bypassed"]:
        return []
    act_ids = stage.get("action_ids") or []
    if act_id not in act_ids:
        return []
    idx = act_ids.index(act_id)
    if stage["kind"] == "c":
        return [csim.encode_action_byte(project.FX_ACT_CUSTOM_BASE + idx)]
    afn_map = stage.get("action_fns") or {}
    if act_id in afn_map:
        aidx, fn = afn_map[act_id]
        ctx = stage["ctx"]
        ctx._cur_action_idx = aidx
        try:
            fn(ctx)
        finally:
            ctx._cur_action_idx = -1
        stage["bypassed"] = int(ctx.bypassed)
        stage["rgb"] = list(ctx.rgb)
        stage["act_rgb"] = [list(c) for c in ctx.act_rgb]
    return []


def _process_stage_chunk(stage, in_l, in_r, n_blocks, c_events):
    """Processa n_blocks de 64 frames através de um estágio (in_l, in_r -> out_l, out_r)."""
    block_sz = fixed.BLOCK
    total_frames = n_blocks * block_sz
    src_r = in_l if in_r is None else in_r
    if stage["bypassed"]:
        return list(in_l), list(src_r)

    if stage["kind"] == "c":
        if in_r is None:
            mono = array.array("h", (fixed.clamp_s(int(v), 32767) for v in in_l))
        else:
            mono = array.array("h", (fixed.clamp_s((int(l) + int(r)) >> 1, 32767) for l, r in zip(in_l, in_r)))
        pcm_bytes, rmeta = stage["host"].process(mono, stage["knobs16"], events=bytes(c_events))
        stage["bypassed"] = int(rmeta["bypassed"])
        stage["rgb"] = list(rmeta["rgb"])
        stage["act_rgb"] = [list(c) for c in rmeta["act_rgb"]]
        inter = array.array("h")
        inter.frombytes(pcm_bytes)
        return list(inter[0::2]), list(inter[1::2])

    mod = stage["mod"]
    ctx = stage["ctx"]
    last_ctrl = stage["last_ctrl"]
    ctrl_fn = getattr(mod, "control", None)
    proc_fn = mod.process
    out_l = [0] * total_frames
    out_r = [0] * total_frames

    for b in range(n_blocks):
        i0 = b * block_sz
        if ctx.bypassed:
            out_l[i0:i0 + block_sz] = in_l[i0:i0 + block_sz]
            out_r[i0:i0 + block_sz] = src_r[i0:i0 + block_sz]
            continue
        chg = 0
        for k in range(15):
            if abs(ctx.knob[k] - last_ctrl[k]) >= 8:
                chg |= 1 << k
                last_ctrl[k] = ctx.knob[k]
        ctx.knob_changed |= chg
        if ctrl_fn is not None:
            ctrl_fn(ctx)
        ctx.knob_changed = 0

        left = list(in_l[i0:i0 + block_sz])
        right = list(src_r[i0:i0 + block_sz])
        proc_fn(ctx, left, right, block_sz)
        out_l[i0:i0 + block_sz] = left
        out_r[i0:i0 + block_sz] = right

    stage["bypassed"] = int(ctx.bypassed)
    stage["rgb"] = list(ctx.rgb)
    stage["act_rgb"] = [list(c) for c in ctx.act_rgb]
    return out_l, out_r


def live_step_chunk(payload):
    """Processa um chunk estéreo s16 interleaved (1..FX_MAX_CHAIN efeitos com knobs separados)."""
    raw_knobs_list = payload.get("knobs_list")
    if isinstance(raw_knobs_list, list):
        knobs_list = [k if isinstance(k, dict) else {} for k in raw_knobs_list]
    else:
        k1 = payload.get("knobs1") if payload.get("knobs1") is not None else (payload.get("knobs") or {})
        k2 = payload.get("knobs2") if payload.get("knobs2") is not None else (payload.get("knobs") or {})
        knobs_list = [k1, k2]

    raw_buttons_list = payload.get("buttons_list")
    if isinstance(raw_buttons_list, list):
        buttons_in = raw_buttons_list
    else:
        buttons_in = [payload.get("buttons1"), payload.get("buttons2")]

    raw_events = payload.get("events") or []
    seek_ratio = payload.get("seek_ratio")
    req_frames = int(payload.get("frames") or (LIVE_CHUNK_BLOCKS * fixed.BLOCK))
    n_blocks = max(1, min(96, req_frames // fixed.BLOCK))

    with _LIVE_LOCK:
        stages = _LIVE.get("stages") or []
        if not _LIVE["active"] or not stages:
            return None, {"ok": False, "error": "sessão em tempo real não iniciada"}

        is_chained = len(stages) > 1
        bms = _LIVE.get("buttons") or []
        while len(bms) < len(stages):
            i = len(bms)
            bms.append(project.default_button_map(stages[i]["name"], is_chained, i))

        for i, st in enumerate(stages):
            if i < len(knobs_list):
                _apply_stage_knobs(st, knobs_list[i])
            if i < len(buttons_in) and buttons_in[i] is not None:
                bms[i] = project.normalize_button_map(buttons_in[i])
        _LIVE["buttons"] = bms

        if payload.get("master") is not None:
            _LIVE["master_raw"] = max(0, min(1023, int(round(payload.get("master")))))
        elif knobs_list and "MASTER" in knobs_list[0]:
            _LIVE["master_raw"] = max(0, min(1023, int(round(knobs_list[0]["MASTER"]))))

        c_events = [[] for _ in stages]
        try:
            for ev in raw_events:
                txt = str(ev).strip().lower()
                mb = re.fullmatch(r"byp:(\d+)", txt)
                if mb:
                    sidx = int(mb.group(1))
                    if 0 <= sidx < len(stages):
                        _dispatch_live_action(stages[sidx], "bypass")
                    continue
                m = re.fullmatch(r"(tap|hold):([abcd])", txt)
                if not m:
                    continue
                kind, btn_ch = m.group(1), m.group(2)
                b_key = btn_ch.upper()
                g_idx = 0 if kind == "tap" else 1
                for i, st in enumerate(stages):
                    act = bms[i].get(b_key, ["none", "none"])[g_idx]
                    c_events[i].extend(_dispatch_live_action(st, act))
        except Exception as exc:
            _LIVE["active"] = False
            _close_live_host_unlocked()
            return None, {"ok": False, "error": "Erro em evento de footswitch: %s" % exc}

        samples = _LIVE["samples"]
        n_samples = len(samples)
        pos = _LIVE["pos"]
        if seek_ratio is not None:
            sr = max(0.0, min(0.9999, float(seek_ratio)))
            pos = (int(sr * n_samples) // fixed.BLOCK) * fixed.BLOCK

        block_sz = fixed.BLOCK
        in_l = []
        peak_in = 0
        for _ in range(n_blocks):
            if pos >= n_samples:
                pos = 0
            seg = samples[pos:pos + block_sz]
            pos += block_sz
            for v in seg:
                av = -v if v < 0 else v
                if av > peak_in:
                    peak_in = av
            in_l.extend(seg)

        try:
            out_l, out_r = in_l, None
            for i, st in enumerate(stages):
                out_l, out_r = _process_stage_chunk(st, out_l, out_r, n_blocks, c_events[i])
        except fixed.Overflow32 as exc:
            _LIVE["active"] = False
            _close_live_host_unlocked()
            return None, {"ok": False, "error": "Estouro de 32 bits em tempo real: %s" % exc}
        except Exception as exc:
            _LIVE["active"] = False
            _close_live_host_unlocked()
            return None, {"ok": False, "error": "Erro em tempo real: %s" % exc}

        mq12_fn = fixed.mq12
        sc_fn = fixed.soft_clip
        clamp_fn = fixed.clamp_s
        use_master = _LIVE["use_master"]
        g = _LIVE["master_raw"] * 8
        pcm = array.array("h")
        peak_out = 0
        chunk_clips = 0
        for lv, rv in zip(out_l, out_r):
            if use_master:
                lv = sc_fn(mq12_fn(lv, g))
                rv = sc_fn(mq12_fn(rv, g))
            if lv > 32767 or lv < -32767 or rv > 32767 or rv < -32767:
                chunk_clips += 1
            al = -lv if lv < 0 else lv
            ar = -rv if rv < 0 else rv
            if al > peak_out:
                peak_out = al
            if ar > peak_out:
                peak_out = ar
            pcm.append(clamp_fn(lv, 32767))
            pcm.append(clamp_fn(rv, 32767))

        _LIVE["pos"] = pos
        _LIVE["total_clips"] += chunk_clips
        byp_list = [int(s["bypassed"]) for s in stages]
        meta = {
            "pos": round(pos / float(n_samples), 4),
            "pos_s": round(pos / float(fixed.FS), 2),
            "dur_s": round(n_samples / float(fixed.FS), 2),
            "peak_in": round(fixed.dbfs(peak_in), 1),
            "peak_out": round(fixed.dbfs(peak_out), 1),
            "clips": int(_LIVE["total_clips"]),
            "chunk_clips": int(chunk_clips),
            "bypassed": byp_list[0],
            "bypassed2": byp_list[1] if len(byp_list) > 1 else 0,
            "bypassed_list": byp_list,
            "rgb": _combined_live_rgb(stages, bms),
        }
        return pcm.tobytes(), meta


def _max_mtime(paths):
    best = 0
    for p in paths:
        try:
            m = p.stat().st_mtime_ns
            if m > best:
                best = m
        except OSError:
            pass
    return best


def watch_versions():
    """Assinaturas de modificação usadas pelo site para recarregar sozinho."""
    slot_files = list(project.SLOTS_PY.glob("*.py")) + list(project.SLOTS.glob("*.c")) + list(project.SLOTS.glob("*.h"))
    slot_files.append(project.FIRMWARE / "banks.json")
    slot_files.append(PEDAL_COLORS_FILE)
    return {
        "ok": True,
        "web": _max_mtime([INDEX_HTML]),
        "slots": _max_mtime(slot_files),
        "slot_count": len(slot_files),
    }


def run_build(payload):
    run_fsim = bool(payload.get("run_fsim", True))
    lines = []
    try:
        tr_list = transpile.transpile_all(write=True)
        for h_out, c_out, tr in tr_list:
            lines.append("Transpilado %s -> %s, %s" % (tr.path.name, h_out.name, c_out.name))
        _txt, changed = project.generate(write=True)
        if changed:
            lines.append("firmware/fx_slots.c atualizado a partir de firmware/banks.json.")
        _files, findings = lint.lint_all()
        errs = [str(f) for f in findings if f.level == "E"]
        for f in findings:
            lines.append(str(f))
        if errs:
            return {"ok": False, "log": "\n".join(lines), "state": build_state()}
    except Exception as exc:
        lines.append("ERRO: %s" % exc)
        return {"ok": False, "log": "\n".join(lines), "state": build_state()}

    rc, out, info = runner.build_py(no_sync=False)
    lines.append(out.rstrip())
    resp = {
        "ok": rc == 0,
        "log": "\n".join(lines),
        "size": info.get("size"),
        "bss": info.get("bss"),
        "sha": info.get("sha"),
        "fsim_ok": None,
        "fsim_log": "",
    }
    if rc == 0 and run_fsim:
        frc, fout = runner.fsim()
        resp["fsim_ok"] = (frc == 0)
        resp["fsim_log"] = fout.rstrip()
        if frc != 0:
            resp["ok"] = False
    resp["state"] = build_state()
    return resp


def read_report():
    path = report.latest_status_file()
    if path is None:
        return {"ok": False, "error": "Nenhum status_*/firmware_status.bin encontrado em installer/."}
    lines, warns = report.decode(path.read_bytes())
    return {"ok": True, "file": str(path.relative_to(project.ROOT)), "lines": lines, "warns": warns}


def launch_flash(payload):
    mode = str(payload.get("mode", "")).strip().lower()
    if mode not in FLASH_BATS:
        raise project.TgfxError("modo de gravação inválido: %r" % mode)
    bat = project.INSTALLER / FLASH_BATS[mode]
    if not bat.exists():
        raise project.TgfxError("arquivo não encontrado: %s" % bat)
    subprocess.Popen(["cmd", "/c", "start", "", str(bat)], cwd=str(project.INSTALLER))
    return {"ok": True, "message": "Janela do terminal aberta: %s" % bat.name}


# ------------------------------------------------------------------ servidor HTTP

class _Handler(BaseHTTPRequestHandler):
    def log_message(self, _fmt, *_args):
        pass

    def _send_json(self, obj, status=200):
        raw = json.dumps(obj, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def _send_bytes(self, raw, ctype, status=200):
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def _read_json(self):
        length = int(self.headers.get("Content-Length") or "0")
        if length <= 0:
            return {}
        if length > 30 * 1024 * 1024:
            raise project.TgfxError("requisição muito grande")
        return json.loads(self.rfile.read(length).decode("utf-8"))

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        path = parsed.path
        qs = urllib.parse.parse_qs(parsed.query)
        try:
            if path in ("/", "/index.html"):
                return self._send_bytes(INDEX_HTML.read_bytes(), "text/html; charset=utf-8")
            if path == "/favicon.ico":
                if not FAVICON_ICO.exists():
                    return self._send_bytes(b"", "image/x-icon", 404)
                return self._send_bytes(FAVICON_ICO.read_bytes(), "image/x-icon")
            if path == "/api/state":
                return self._send_json(build_state())
            if path == "/api/version":
                return self._send_json(watch_versions())
            if path == "/api/tutorial":
                lang = (qs.get("lang", ["pt"])[0] or "pt").lower()
                fname = "TUTORIAL_AUDIO_DSP.en.md" if lang == "en" else "TUTORIAL_AUDIO_DSP.md"
                tut = project.DOCS / fname
                if not tut.exists():
                    return self._send_json({"ok": False, "error": "tutorial não encontrado"}, 404)
                return self._send_json({
                    "ok": True,
                    "lang": "en" if lang == "en" else "pt",
                    "path": "docs/" + fname,
                    "markdown": tut.read_text(encoding="utf-8"),
                })
            if path == "/api/docs":
                lang = (qs.get("lang", ["pt"])[0] or "pt").lower()
                if lang == "en":
                    defs = [
                        ("referencia", "Function Reference", "REFERENCIA_FUNCOES.en.md"),
                        ("tutorial", "Tutorial: Creating an Effect", "TUTORIAL_AUDIO_DSP.en.md"),
                    ]
                else:
                    lang = "pt"
                    defs = [
                        ("referencia", "Referência de Funções", "REFERENCIA_FUNCOES.md"),
                        ("tutorial", "Tutorial: Como Criar um Efeito", "TUTORIAL_AUDIO_DSP.md"),
                    ]
                sections = []
                for sid, title, fname in defs:
                    p = project.DOCS / fname
                    if p.exists():
                        sections.append({
                            "id": sid,
                            "title": title,
                            "path": "docs/" + fname,
                            "markdown": p.read_text(encoding="utf-8"),
                        })
                return self._send_json({"ok": True, "lang": lang, "sections": sections})
            if path == "/api/report":
                return self._send_json(read_report())
            if path == "/api/audio/last":
                if not LAST_OUT_WAV.exists():
                    return self._send_json({"ok": False, "error": "nenhum áudio processado ainda"}, 404)
                return self._send_bytes(LAST_OUT_WAV.read_bytes(), "audio/wav")
            m = re.fullmatch(r"/api/audio/clip/([a-z0-9_]+)", path)
            if m:
                return self._send_bytes(clip_path(m.group(1)).read_bytes(), "audio/wav")
            m = re.fullmatch(r"/api/effect/([a-z0-9_]+)", path)
            if m:
                return self._send_json(load_effect_detail(m.group(1)))
            return self._send_json({"ok": False, "error": "não encontrado"}, 404)
        except (project.TgfxError, sim.SimError, csim.CSimError, ValueError) as exc:
            return self._send_json({"ok": False, "error": str(exc)}, 400)
        except Exception as exc:
            return self._send_json({"ok": False, "error": "erro interno: %s" % exc}, 500)

    def do_POST(self):
        path = urllib.parse.urlparse(self.path).path
        try:
            payload = self._read_json()
            if path == "/api/banks":
                return self._send_json(save_banks(payload))
            if path == "/api/effect/new":
                return self._send_json(create_effect(payload))
            m = re.fullmatch(r"/api/effect/([a-z0-9_]+)/save", path)
            if m:
                return self._send_json(save_effect(m.group(1), payload))
            m = re.fullmatch(r"/api/effect/([a-z0-9_]+)/color", path)
            if m:
                return self._send_json(set_effect_color(m.group(1), payload))
            m = re.fullmatch(r"/api/effect/([a-z0-9_]+)/tag", path)
            if m:
                return self._send_json(set_effect_tag(m.group(1), payload))
            if path == "/api/test":
                return self._send_json(test_effect_offline(payload))
            if path == "/api/live/start":
                return self._send_json(live_start(payload))
            if path == "/api/live/clip":
                return self._send_json(live_set_clip(payload))
            if path == "/api/live/chunk":
                pcm_bytes, meta = live_step_chunk(payload)
                if pcm_bytes is None:
                    return self._send_json(meta, 400)
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Cache-Control", "no-store")
                self.send_header("X-TankG-Meta", json.dumps(meta, separators=(",", ":")))
                self.send_header("Content-Length", str(len(pcm_bytes)))
                self.end_headers()
                self.wfile.write(pcm_bytes)
                return
            if path == "/api/audio/upload":
                return self._send_json(upload_custom_wav(payload))
            if path == "/api/build":
                return self._send_json(run_build(payload))
            if path == "/api/flash":
                return self._send_json(launch_flash(payload))
            if path == "/api/shutdown":
                close_live_host()
                threading.Timer(0.15, self.server.shutdown).start()
                return self._send_json({"ok": True, "message": "Servidor encerrado."})
            return self._send_json({"ok": False, "error": "não encontrado"}, 404)
        except (project.TgfxError, sim.SimError, csim.CSimError, ValueError) as exc:
            return self._send_json({"ok": False, "error": str(exc)}, 400)
        except Exception as exc:
            return self._send_json({"ok": False, "error": "erro interno: %s" % exc}, 500)

    def do_DELETE(self):
        path = urllib.parse.urlparse(self.path).path
        try:
            m = re.fullmatch(r"/api/effect/([a-z0-9_]+)", path)
            if m:
                return self._send_json(delete_effect(m.group(1)))
            return self._send_json({"ok": False, "error": "não encontrado"}, 404)
        except (project.TgfxError, sim.SimError, csim.CSimError, ValueError) as exc:
            return self._send_json({"ok": False, "error": str(exc)}, 400)
        except Exception as exc:
            return self._send_json({"ok": False, "error": "erro interno: %s" % exc}, 500)


def create_server(port=8765):
    ensure_fixed_audio()
    for p in range(port, port + 21):
        try:
            return ThreadingHTTPServer(("127.0.0.1", p), _Handler), p
        except OSError:
            continue
    return ThreadingHTTPServer(("127.0.0.1", 0), _Handler), 0


def _is_already_running(port):
    try:
        with urllib.request.urlopen("http://127.0.0.1:%d/api/state" % port, timeout=0.4) as resp:
            if resp.status == 200:
                data = json.loads(resp.read().decode("utf-8"))
                return isinstance(data, dict) and "banks" in data
    except Exception:
        return False
    return False


def serve(port=8765, open_browser=True):
    # pythonw.exe (sem janela de terminal) define stdout/stderr como None
    if sys.stdout is None:
        sys.stdout = open(os.devnull, "w")
    if sys.stderr is None:
        sys.stderr = open(os.devnull, "w")

    if _is_already_running(port):
        url = "http://127.0.0.1:%d/" % port
        print("Tank-G FX Studio já está aberto em: %s" % url)
        if open_browser:
            webbrowser.open(url)
        return 0

    server, actual_port = create_server(port)
    actual_port = server.server_address[1]
    url = "http://127.0.0.1:%d/" % actual_port
    print("Tank-G FX Studio rodando em: %s" % url)
    print("Pressione Ctrl+C ou clique em 'Encerrar' na interface para fechar.")
    if open_browser:
        threading.Timer(0.35, lambda: webbrowser.open(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nEncerrado.")
    finally:
        server.server_close()
    return 0
