# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 tankg-fx-base contributors
"""Interface web local (HTML + Python stdlib) para gerenciar bancos, editar slots Python
e testar efeitos offline com áudios fixos de guitarra (sem gravar na pedaleira).
"""
import array
import ast
import base64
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

from . import fixed, lint, project, report, runner, segfont, sim, templates, transpile

WEB_DIR = Path(__file__).resolve().parent / "web"
INDEX_HTML = WEB_DIR / "index.html"
FAVICON_ICO = WEB_DIR / "tankg_fx.ico"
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

def _read_py_meta(py_path):
    """Lê KNOBS, DEFAULT_KNOBS e USE_MASTER de um arquivo .py sem executá-lo."""
    knobs = []
    defaults = {}
    use_master = True
    try:
        tree = ast.parse(py_path.read_text(encoding="utf-8"), filename=str(py_path))
        for stmt in tree.body:
            if not (isinstance(stmt, ast.Assign) and len(stmt.targets) == 1 and isinstance(stmt.targets[0], ast.Name)):
                continue
            key = stmt.targets[0].id
            try:
                val = ast.literal_eval(stmt.value)
            except Exception:
                continue
            if key == "KNOBS" and isinstance(val, (list, tuple)):
                knobs = [str(x).upper().replace("KNOB_", "") for x in val]
            elif key == "DEFAULT_KNOBS" and isinstance(val, dict):
                defaults = {str(k).upper().replace("KNOB_", ""): int(v) for k, v in val.items()}
            elif key == "USE_MASTER":
                use_master = bool(val)
    except Exception:
        pass
    return knobs, defaults, use_master


def _safe_effect_name(name):
    return bool(re.fullmatch(r"[a-z][a-z0-9_]*", name or ""))


def build_state():
    data = project.load_manifest()
    c_effects = project.discover_effects()
    raw_banks = data.get("banks", [])

    bank_map = {}  # effect_name -> [1-based bank indices]
    banks_out = []
    for i, b in enumerate(raw_banks, 1):
        eff = b.get("effect")
        if eff:
            bank_map.setdefault(eff, []).append(i)
        py_p = project.SLOTS_PY / (eff + ".py") if eff else None
        c_p = project.SLOTS / (eff + ".c") if eff else None
        if not eff:
            origin = "empty"
            knobs = []
        elif py_p and py_p.exists():
            origin = "python"
            knobs, _defs, _um = _read_py_meta(py_p)
            if not knobs and eff in c_effects:
                knobs = [k[5:] for k in c_effects[eff].knobs]
        elif c_p and c_p.exists():
            origin = "c"
            knobs = [k[5:] for k in c_effects[eff].knobs] if eff in c_effects else []
        else:
            origin = "missing"
            knobs = []
        banks_out.append({
            "index": i,
            "seg": b.get("seg", " "),
            "rgb": b.get("rgb", [0, 0, 0]),
            "effect": eff,
            "use_master": bool(b.get("use_master", True)),
            "origin": origin,
            "knobs": knobs,
        })

    # Reúne todos os efeitos (Python e C)
    seen = set()
    effects_out = []
    if project.SLOTS_PY.is_dir():
        for py_file in sorted(project.SLOTS_PY.glob("*.py")):
            if py_file.name.startswith("_"):
                continue
            name = py_file.stem
            seen.add(name)
            knobs, defaults, um = _read_py_meta(py_file)
            effects_out.append({
                "name": name,
                "origin": "python",
                "editable": True,
                "banks": bank_map.get(name, []),
                "knobs": knobs,
                "default_knobs": defaults,
                "use_master": um,
            })

    for name, eff in sorted(c_effects.items()):
        if name in seen:
            continue
        effects_out.append({
            "name": name,
            "origin": "c",
            "editable": False,
            "banks": bank_map.get(name, []),
            "knobs": [k[5:] for k in eff.knobs],
            "default_knobs": {},
            "use_master": True,
        })

    bin_path = project.FIRMWARE / "build" / "tankg_fx_app.bin"
    if bin_path.exists():
        sz = bin_path.stat().st_size
        fw_info = {
            "exists": True,
            "size": sz,
            "max_size": runner.MAX_APP_BYTES,
            "pct": round(100.0 * sz / runner.MAX_APP_BYTES, 1),
            "sha": runner.sha256_of(bin_path),
        }
    else:
        fw_info = {"exists": False, "size": 0, "max_size": runner.MAX_APP_BYTES, "pct": 0.0, "sha": ""}

    return {
        "num_banks": project.num_banks(),
        "banks": banks_out,
        "effects": effects_out,
        "audio_clips": list_audio_clips(),
        "templates": [{"id": k, "title": v.title} for k, v in templates.TEMPLATES.items()],
        "seg_chars": segfont.available_chars(),
        "firmware": fw_info,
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
        seg = str(b.get("seg", " "))
        segfont.parse_seg(seg)
        rgb = b.get("rgb", [0, 0, 0])
        if not (isinstance(rgb, list) and len(rgb) == 3 and all(isinstance(v, (int, float)) for v in rgb)):
            raise project.TgfxError("banco %d: rgb deve ser [R, G, B]" % i)
        rgb_i = [max(0, min(255, int(round(v)))) for v in rgb]
        clean_banks.append({
            "seg": seg,
            "rgb": rgb_i,
            "effect": eff,
            "use_master": bool(b.get("use_master", True)),
        })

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
    code = payload.get("code")
    clip_id = str(payload.get("clip", "arpejo_guitarra")).strip()
    tail_s = float(payload.get("tail_s", 1.0))
    tail_s = max(0.0, min(4.0, tail_s))

    wav_in = clip_path(clip_id)
    samples, _src_rate = sim.read_wav(wav_in)

    if code is None:
        if not _safe_effect_name(name):
            raise project.TgfxError("efeito inválido para teste offline")
        py_path = project.SLOTS_PY / (name + ".py")
        if not py_path.exists():
            raise project.TgfxError("o teste offline em Python suporta slots em slots_py/*.py")
        code = py_path.read_text(encoding="utf-8")
        label = str(py_path)
    else:
        label = "slots_py/%s.py" % (name if _safe_effect_name(name) else "editor")

    try:
        mod = _exec_effect_code(code, label)
    except SyntaxError as exc:
        return {"ok": False, "error": "Erro de sintaxe na linha %s: %s" % (exc.lineno or "?", exc.msg)}
    except Exception as exc:
        return {"ok": False, "error": "Erro ao carregar código: %s" % exc}

    knobs = {}
    for k, v in (payload.get("knobs") or {}).items():
        idx = fixed.knob_index(k)
        knobs[idx] = max(0, min(1023, int(v)))

    events = []
    for ev in (payload.get("events") or []):
        events.append(sim.parse_event(str(ev)))

    try:
        res = sim.run_effect(mod, samples, knobs=knobs, events=events, tail_s=tail_s)
    except Exception as exc:
        return {"ok": False, "error": str(exc)}

    sim.write_wav(LAST_OUT_WAV, res["out_l"], res["out_r"])
    # Forma de onda mono combinada (pico de L/R)
    mono_out = [l if abs(l) >= abs(r) else r for l, r in zip(res["out_l"], res["out_r"])]
    stamp = int(time.time() * 1000)
    return {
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
    return {"ok": True, "duration_s": round(len(samples) / float(fixed.FS), 2), "state": build_state()}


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
        path = urllib.parse.urlparse(self.path).path
        try:
            if path in ("/", "/index.html"):
                return self._send_bytes(INDEX_HTML.read_bytes(), "text/html; charset=utf-8")
            if path == "/favicon.ico":
                if not FAVICON_ICO.exists():
                    return self._send_bytes(b"", "image/x-icon", 404)
                return self._send_bytes(FAVICON_ICO.read_bytes(), "image/x-icon")
            if path == "/api/state":
                return self._send_json(build_state())
            if path == "/api/tutorial":
                tut = project.DOCS / "TUTORIAL_AUDIO_DSP.md"
                if not tut.exists():
                    return self._send_json({"ok": False, "error": "tutorial não encontrado"}, 404)
                return self._send_json({
                    "ok": True,
                    "path": "docs/TUTORIAL_AUDIO_DSP.md",
                    "markdown": tut.read_text(encoding="utf-8"),
                })
            if path == "/api/docs":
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
                return self._send_json({"ok": True, "sections": sections})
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
        except (project.TgfxError, sim.SimError, ValueError) as exc:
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
            if path == "/api/test":
                return self._send_json(test_effect_offline(payload))
            if path == "/api/audio/upload":
                return self._send_json(upload_custom_wav(payload))
            if path == "/api/build":
                return self._send_json(run_build(payload))
            if path == "/api/flash":
                return self._send_json(launch_flash(payload))
            if path == "/api/shutdown":
                threading.Timer(0.15, self.server.shutdown).start()
                return self._send_json({"ok": True, "message": "Servidor encerrado."})
            return self._send_json({"ok": False, "error": "não encontrado"}, 404)
        except (project.TgfxError, sim.SimError, ValueError) as exc:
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
        except (project.TgfxError, sim.SimError, ValueError) as exc:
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
