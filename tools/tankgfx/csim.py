# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 tankg-fx-base contributors
"""Compilador e host subprocesso para preview de efeitos C (firmware/slots/*.c) no PC.

Baixa TinyCC 0.9.27 win64 para tools/hostcc/ (ignorado pelo git) na primeira execução,
verifica o SHA-256 do zip, compila cada efeito C em firmware/build/hostsim/ e o executa
em um processo separado via pipe binário.
"""
import array
import atexit
import hashlib
import os
import struct
import subprocess
import tempfile
import threading
import time
import zipfile
from pathlib import Path

from . import fixed, project

HOSTCC_DIR = project.TOOLS / "hostcc"
TCC_EXE = HOSTCC_DIR / "tcc" / "tcc.exe"
TCC_URL = "https://download.savannah.gnu.org/releases/tinycc/tcc-0.9.27-win64-bin.zip"
TCC_ZIP_SHA256 = "34a721949a2583fdff725312da092fa0f5f1f284b702e6f811c6954714faabb2"

HOST_C = Path(__file__).resolve().parent / "host" / "tg_host.c"
HOSTSIM_DIR = project.FIRMWARE / "build" / "hostsim"

REQ_MAGIC = 0x31484754  # 'TGH1'
RSP_MAGIC = 0x54474833  # 'TGH3'

CMD_RESET = 1
CMD_PROCESS = 2
CMD_QUIT = 3

FLAG_USE_MASTER = 1
FLAG_ENGAGED = 2

MAX_FRAMES_PER_CALL = 65536
WATCHDOG_S = 10.0

_REQ_STRUCT = struct.Struct("<IIIIII16H")      # 56 bytes
_RSP_STRUCT = struct.Struct("<IIIIII28BI4I")   # 72 bytes

_CREATE_NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)

_ACTIVE_HOSTS = set()
_ACTIVE_LOCK = threading.Lock()


class CSimError(Exception):
    """Erro ao baixar TinyCC, compilar ou executar um efeito C no PC."""


def _sha256_file(path):
    h = hashlib.sha256()
    with open(str(path), "rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def ensure_tcc():
    """Garante que tools/hostcc/tcc/tcc.exe existe (baixando com curl e validando SHA-256)."""
    if TCC_EXE.exists():
        return TCC_EXE

    HOSTCC_DIR.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(suffix=".zip", delete=False) as tf:
        zip_tmp = Path(tf.name)
    try:
        try:
            proc = subprocess.run(
                ["curl.exe", "-L", "--fail", "-sS", "-o", str(zip_tmp), TCC_URL],
                capture_output=True,
                text=True,
                timeout=120,
                creationflags=_CREATE_NO_WINDOW,
            )
        except Exception as exc:
            raise CSimError("Falha ao executar curl.exe para baixar o TinyCC: %s" % exc)
        if proc.returncode != 0:
            err = (proc.stderr or proc.stdout or "").strip()
            raise CSimError("Falha ao baixar TinyCC (%s): %s" % (TCC_URL, err or ("exit %d" % proc.returncode)))

        got_sha = _sha256_file(zip_tmp).lower()
        if got_sha != TCC_ZIP_SHA256:
            raise CSimError(
                "SHA-256 inesperado para tcc-0.9.27-win64-bin.zip: %s (esperado %s)"
                % (got_sha, TCC_ZIP_SHA256)
            )

        try:
            with zipfile.ZipFile(str(zip_tmp), "r") as zf:
                names = zf.namelist()
                if "tcc/tcc.exe" not in names:
                    raise CSimError("zip do TinyCC não contém tcc/tcc.exe")
                if not any(n.startswith("tcc/lib/") for n in names):
                    raise CSimError("zip do TinyCC não contém tcc/lib/")
                if "tcc/include/winapi/windows.h" not in names:
                    raise CSimError("zip do TinyCC não contém tcc/include/winapi/windows.h")
                zf.extractall(str(HOSTCC_DIR))
        except zipfile.BadZipFile as exc:
            raise CSimError("Arquivo zip do TinyCC corrompido: %s" % exc)
    finally:
        if zip_tmp.exists():
            try:
                zip_tmp.unlink()
            except OSError:
                pass

    if not TCC_EXE.exists():
        raise CSimError("TinyCC extraído, mas %s não foi encontrado" % TCC_EXE)
    return TCC_EXE


def tcc_version():
    tcc = ensure_tcc()
    proc = subprocess.run(
        [str(tcc), "-v"],
        capture_output=True,
        text=True,
        timeout=15,
        creationflags=_CREATE_NO_WINDOW,
    )
    out = ((proc.stdout or "") + (proc.stderr or "")).strip()
    return out.splitlines()[0] if out else "TinyCC"


def c_effect_names():
    effects = project.discover_effects()
    names = []
    for name in sorted(effects):
        if (project.SLOTS / (name + ".c")).exists():
            names.append(name)
    return names


def effect_use_master(name):
    try:
        data = project.load_manifest()
        for b in data.get("banks", []):
            if b.get("effect") == name:
                return bool(b.get("use_master", True))
    except Exception:
        pass
    return True


def effect_rgb(name):
    try:
        data = project.load_manifest()
        for b in data.get("banks", []):
            if b.get("effect") == name:
                rgb = b.get("rgb")
                if isinstance(rgb, list) and len(rgb) == 3:
                    return [max(0, min(255, int(v))) for v in rgb]
    except Exception:
        pass
    return [16, 36, 64]


def _render_glue(name, eff):
    def cb(key):
        return ("%s_%s" % (name, key)) if key in eff.callbacks else "0"

    macro = eff.knob_macro if eff.knob_macro else "0"
    actions_decl = ""
    actions_ptr = "0"
    actions_cnt = "0u"
    if eff.actions:
        fns = ", ".join(a["fn"] for a in eff.actions)
        actions_decl = "static const fx_action_fn _tg_host_actions[%du] = { %s };\n\n" % (len(eff.actions), fns)
        actions_ptr = "_tg_host_actions"
        actions_cnt = "%du" % len(eff.actions)
    return (
        "/* Auto-generated by tools/tankgfx/csim.py */\n"
        '#include "fx_api.h"\n'
        '#include "slots/%s.h"\n\n'
        "%s"
        "const struct fx_bank TG_HOST_BANK = {\n"
        "    .seg               = 0u,\n"
        "    .rgb               = {0u, 0u, 0u},\n"
        "    .use_master        = 1u,\n"
        "    .slot_count        = 1u,\n"
        "    .ram_overflow_mask = 0u,\n"
        "    .slots = {\n"
        "        {\n"
        "            .knobs        = %s,\n"
        "            .ram_a_off    = 0u,\n"
        "            .ram_b_off    = 0u,\n"
        "            .ram_a_bytes  = FX_RAM_A_SIZE,\n"
        "            .ram_b_bytes  = FX_RAM_B_SIZE,\n"
        "            .init         = %s,\n"
        "            .control      = %s,\n"
        "            .process      = %s,\n"
        "            .actions      = %s,\n"
        "            .action_count = %s\n"
        "        }\n"
        "    }\n"
        "};\n"
        % (name, actions_decl, macro, cb("init"), cb("control"), cb("process"), actions_ptr, actions_cnt)
    )


def _prune_old_exes(name, keep_exe):
    try:
        for p in HOSTSIM_DIR.glob("%s_*.exe" % name):
            if p.resolve() != keep_exe.resolve():
                try:
                    p.unlink()
                except OSError:
                    pass
    except OSError:
        pass


def build_host(name):
    """Compila firmware/slots/<name>.c + tg_host.c em firmware/build/hostsim/<name>_<hash>.exe."""
    tcc = ensure_tcc()
    effects = project.discover_effects()
    if name not in effects:
        raise CSimError("efeito C não encontrado em firmware/slots/: %s" % name)
    c_path = project.SLOTS / (name + ".c")
    h_path = project.SLOTS / (name + ".h")
    if not c_path.exists() or not h_path.exists():
        raise CSimError("arquivos %s.{c,h} ausentes em firmware/slots/" % name)

    eff = effects[name]
    glue_text = _render_glue(name, eff)
    flags = ["-Wall", "-I", str(project.FIRMWARE)]

    h = hashlib.sha256()
    for p in (
        c_path,
        h_path,
        project.FIRMWARE / "fx_api.h",
        project.FIRMWARE / "tg_types.h",
        project.FIRMWARE / "fx_dsp.h",
        HOST_C,
    ):
        h.update(p.name.encode("utf-8"))
        h.update(b"\0")
        h.update(p.read_bytes())
        h.update(b"\0")
    h.update(glue_text.encode("utf-8"))
    h.update(b"\0")
    h.update(" ".join(flags).encode("utf-8"))
    digest = h.hexdigest()[:12]

    HOSTSIM_DIR.mkdir(parents=True, exist_ok=True)
    glue_path = HOSTSIM_DIR / ("%s_glue.c" % name)
    exe_path = HOSTSIM_DIR / ("%s_%s.exe" % (name, digest))

    if exe_path.exists():
        return exe_path

    glue_path.write_text(glue_text, encoding="utf-8", newline="\n")
    cmd = [
        str(tcc),
        *flags,
        "-o", str(exe_path),
        str(HOST_C),
        str(glue_path),
        str(c_path),
    ]
    try:
        proc = subprocess.run(
            cmd,
            capture_output=True,
            text=True,
            timeout=60,
            creationflags=_CREATE_NO_WINDOW,
        )
    except Exception as exc:
        raise CSimError("Falha ao compilar %s.c com TinyCC: %s" % (name, exc))

    if proc.returncode != 0 or not exe_path.exists():
        msg = ((proc.stdout or "") + "\n" + (proc.stderr or "")).strip()
        raise CSimError("Erro ao compilar %s.c para o PC:\n%s" % (name, msg or ("exit %d" % proc.returncode)))

    _prune_old_exes(name, exe_path)
    return exe_path


def _read_exact(stream, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = stream.read(n - len(buf))
        if not chunk:
            return None
        buf.extend(chunk)
    return bytes(buf)


def encode_action_byte(act_code):
    return int(act_code) & 0xFF


def knobs_to_16(knobs=None):
    out = [512] * 16
    if not knobs:
        return out
    for k, v in knobs.items():
        if isinstance(k, int):
            idx = k
        else:
            idx = fixed.knob_index(k)
        if 0 <= idx < 16:
            out[idx] = max(0, min(1023, int(v)))
    return out


class HostProcess(object):
    """Subprocesso isolado executando um efeito C compilado com tg_host.c."""

    def __init__(self, exe_path):
        self.exe_path = Path(exe_path)
        self.proc = subprocess.Popen(
            [str(self.exe_path)],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            bufsize=0,
            creationflags=_CREATE_NO_WINDOW,
        )
        self._closed = False
        self._lock = threading.Lock()
        with _ACTIVE_LOCK:
            _ACTIVE_HOSTS.add(self)

    def _crash_error(self):
        rc = self.proc.poll()
        return CSimError(
            "o efeito C travou (acesso inválido de memória ou loop infinito?) — código %s"
            % (rc if rc is not None else "EOF")
        )

    def _call(self, cmd, frames, events_bytes, knobs16, flags, rgb_packed, pcm_bytes):
        if self._closed:
            raise CSimError("host C já encerrado")
        header = _REQ_STRUCT.pack(
            REQ_MAGIC,
            int(cmd),
            int(frames),
            len(events_bytes),
            int(flags),
            int(rgb_packed),
            *[max(0, min(1023, int(x))) for x in knobs16[:16]],
        )
        timed_out = [False]

        def _on_timeout():
            timed_out[0] = True
            try:
                self.proc.kill()
            except OSError:
                pass

        timer = threading.Timer(WATCHDOG_S, _on_timeout)
        timer.daemon = True
        timer.start()
        try:
            try:
                self.proc.stdin.write(header)
                if events_bytes:
                    self.proc.stdin.write(events_bytes)
                if pcm_bytes:
                    self.proc.stdin.write(pcm_bytes)
                self.proc.stdin.flush()
            except OSError:
                if timed_out[0]:
                    raise CSimError("o efeito C excedeu o limite de %.0f s (loop infinito?)" % WATCHDOG_S)
                raise self._crash_error()

            rsp_raw = _read_exact(self.proc.stdout, _RSP_STRUCT.size)
            if rsp_raw is None:
                if timed_out[0]:
                    raise CSimError("o efeito C excedeu o limite de %.0f s (loop infinito?)" % WATCHDOG_S)
                raise self._crash_error()
            unpacked = _RSP_STRUCT.unpack(rsp_raw)
            magic = unpacked[0]
            if magic != RSP_MAGIC:
                raise CSimError("resposta inválida do host C (magic=0x%08X)" % magic)
            r_frames, r_bypassed, r_clips, r_peak_in, r_peak_out = unpacked[1:6]
            rgb_flat = unpacked[6:33]
            popup = unpacked[34]
            dbg = list(unpacked[35:39])
            out_pcm = b""
            if r_frames > 0:
                out_pcm = _read_exact(self.proc.stdout, r_frames * 4)
                if out_pcm is None:
                    if timed_out[0]:
                        raise CSimError("o efeito C excedeu o limite de %.0f s (loop infinito?)" % WATCHDOG_S)
                    raise self._crash_error()
        finally:
            timer.cancel()

        rgb = [rgb_flat[0], rgb_flat[1], rgb_flat[2]]
        act_rgb = [
            [rgb_flat[3 + i * 3], rgb_flat[4 + i * 3], rgb_flat[5 + i * 3]]
            for i in range(project.FX_MAX_ACTIONS)
        ]
        meta = {
            "frames": int(r_frames),
            "bypassed": int(r_bypassed),
            "clips": int(r_clips),
            "peak_in": int(r_peak_in),
            "peak_out": int(r_peak_out),
            "rgb": rgb,
            "act_rgb": act_rgb,
            "popup_seg": int(popup & 0xFF),
            "popup_t": int((popup >> 16) & 0xFFFF),
            "dbg": dbg,
        }
        return out_pcm, meta

    def reset(self, knobs16, use_master=True, rgb=(16, 36, 64), engaged=True):
        with self._lock:
            flags = (FLAG_USE_MASTER if use_master else 0) | (FLAG_ENGAGED if engaged else 0)
            rgb_packed = (int(rgb[0]) & 0xFF) | ((int(rgb[1]) & 0xFF) << 8) | ((int(rgb[2]) & 0xFF) << 16)
            _pcm, meta = self._call(CMD_RESET, 0, b"", knobs16, flags, rgb_packed, b"")
            return meta

    def process(self, int16_array, knobs16, events=None):
        with self._lock:
            if isinstance(int16_array, (bytes, bytearray)):
                pcm_bytes = bytes(int16_array)
                frames = len(pcm_bytes) // 2
            else:
                if hasattr(int16_array, "typecode") and int16_array.typecode == "h":
                    arr = int16_array
                else:
                    arr = array.array("h", (fixed.clamp_s(int(v), 32767) for v in int16_array))
                frames = len(arr)
                pcm_bytes = arr.tobytes()

            if isinstance(events, (bytes, bytearray)):
                ev_bytes = bytes(events)
            elif events:
                b = bytearray()
                for ev in events:
                    if isinstance(ev, int):
                        b.append(ev & 0xFF)
                    else:
                        b.append(encode_action_byte(ev))
                ev_bytes = bytes(b)
            else:
                ev_bytes = b""

            return self._call(CMD_PROCESS, frames, ev_bytes, knobs16, 0, 0, pcm_bytes)

    def close(self):
        with self._lock:
            if self._closed:
                return
            self._closed = True
        with _ACTIVE_LOCK:
            _ACTIVE_HOSTS.discard(self)
        try:
            if self.proc.poll() is None and self.proc.stdin:
                header = _REQ_STRUCT.pack(REQ_MAGIC, CMD_QUIT, 0, 0, 0, 0, *([0] * 16))
                self.proc.stdin.write(header)
                self.proc.stdin.flush()
        except OSError:
            pass
        try:
            if self.proc.poll() is None:
                self.proc.kill()
        except OSError:
            pass
        try:
            self.proc.wait(timeout=1.0)
        except Exception:
            pass
        for s in (self.proc.stdin, self.proc.stdout):
            if s is not None:
                try:
                    s.close()
                except OSError:
                    pass


def _close_all_hosts():
    with _ACTIVE_LOCK:
        hosts = list(_ACTIVE_HOSTS)
    for h in hosts:
        h.close()


atexit.register(_close_all_hosts)


def run_c_effect(name, samples, knobs=None, events=None, tail_s=1.0, master=None):
    """Executa um efeito C compilado sobre 'samples' (lista Q15) e devolve o mesmo dict que sim.run_effect."""
    exe = build_host(name)
    use_master = effect_use_master(name) if master is None else bool(master)
    rgb = effect_rgb(name)
    knobs16 = knobs_to_16(knobs)

    block = fixed.BLOCK
    fs = fixed.FS
    n_in = len(samples)
    total = n_in + int(tail_s * fs)
    total = (total + block - 1) // block * block
    sig = array.array("h", (fixed.clamp_s(int(v), 32767) for v in samples))
    if total > n_in:
        sig.extend([0] * (total - n_in))
    nblocks = total // block

    eff = project.discover_effects().get(name)
    act_code_map = {a["id"]: a["code"] for a in (eff.actions if eff else [])}
    ev_by_block = {}
    for ev in (events or []):
        if len(ev) == 2:
            t_s, act = ev
        else:
            t_s, _kind, act = ev
        b = int(round(float(t_s) * fs / float(block)))
        if b < 0:
            b = 0
        elif b >= nblocks:
            continue
        if isinstance(act, int):
            code = act
        else:
            s = str(act).strip().lower()
            code = project.BASE_ACT_TO_CODE.get(s, act_code_map.get(s, 0))
        if code:
            ev_by_block.setdefault(b, []).append(encode_action_byte(code))

    boundaries = sorted(set([0, nblocks] + list(ev_by_block.keys())))
    out_l = []
    out_r = []
    clips = 0
    peak_out = 0
    last_meta = None

    host = HostProcess(exe)
    try:
        last_meta = host.reset(knobs16, use_master=use_master, rgb=rgb, engaged=True)
        t0 = time.time()
        max_blocks_per_call = MAX_FRAMES_PER_CALL // block
        for idx in range(len(boundaries) - 1):
            b0 = boundaries[idx]
            b1 = boundaries[idx + 1]
            pending_ev = bytes(ev_by_block.get(b0, ()))
            cur = b0
            while cur < b1:
                end = min(b1, cur + max_blocks_per_call)
                chunk = sig[cur * block:end * block]
                pcm_bytes, meta = host.process(chunk, knobs16, events=pending_ev)
                pending_ev = b""
                last_meta = meta
                clips += meta["clips"]
                if meta["peak_out"] > peak_out:
                    peak_out = meta["peak_out"]
                inter = array.array("h")
                inter.frombytes(pcm_bytes)
                out_l.extend(inter[0::2])
                out_r.extend(inter[1::2])
                cur = end
        elapsed = time.time() - t0
    finally:
        host.close()

    peak_in = max((abs(v) for v in samples), default=0)
    return {
        "out_l": out_l,
        "out_r": out_r,
        "ctx": last_meta,
        "seconds": total / float(fs),
        "clips": clips,
        "peak_in": peak_in,
        "peak_out": peak_out,
        "elapsed": elapsed,
        "dc_l": sum(out_l) / float(max(1, total)),
    }
