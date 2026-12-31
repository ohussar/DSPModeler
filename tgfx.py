#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 tankg-fx-base contributors
"""tgfx.py — CLI unificada em Python para programar efeitos na M-VAVE Tank-G v2.

Exemplos:
  python tgfx.py status
  python tgfx.py new meu_eco --template echo --bank 3
  python tgfx.py proto slots_py/meu_eco.py --tone 220 --out teste.wav
  python tgfx.py build --fsim
  python tgfx.py install
  python tgfx.py report
"""
import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT / "tools"))

from tankgfx import csim, lint, project, report, runner, segfont, sim, templates, transpile, webui  # noqa: E402
from tankgfx.fixed import dbfs  # noqa: E402


def _parse_rgb(text):
    parts = [p.strip() for p in text.split(",")]
    if len(parts) != 3:
        raise project.TgfxError("rgb deve ter 3 números separados por vírgula (ex.: 16,36,64)")
    vals = [int(p) for p in parts]
    if not all(0 <= v <= 255 for v in vals):
        raise project.TgfxError("valores RGB devem estar entre 0 e 255")
    return vals


def _effect_origin(name):
    if not name:
        return "vazio"
    py_path = project.SLOTS_PY / (name + ".py")
    if py_path.exists():
        return "Python (slots_py/%s)" % py_path.name
    c_path = project.SLOTS / (name + ".c")
    if c_path.exists():
        return "C (firmware/slots/%s)" % c_path.name
    return "ausente"


def cmd_status(_args):
    data = project.load_manifest()
    effects = project.discover_effects()
    banks = data.get("banks", [])
    print("Bancos configurados (%d, FX_NUM_BANKS=%d):" % (len(banks), project.num_banks()))
    for i, b in enumerate(banks, 1):
        eff_name = b.get("effect")
        eff2_name = b.get("effect2")
        rgb = b.get("rgb", [0, 0, 0])
        origin = _effect_origin(eff_name)
        master = "MASTER=on" if b.get("use_master", True) else "MASTER=off"
        label = ("%s -> %s" % (eff_name, eff2_name)) if (eff_name and eff2_name) else (eff_name or "(pass-through)")
        knobs = ""
        if eff_name and eff_name in effects and effects[eff_name].knobs:
            knobs = " | knobs: " + ", ".join(k[5:] for k in effects[eff_name].knobs)
        if eff2_name and eff2_name in effects and effects[eff2_name].knobs:
            knobs += " | fx2: " + ", ".join(k[5:] for k in effects[eff2_name].knobs)
        print("  %d. [%s] RGB(%d,%d,%d) %-24s  %-30s  %s%s"
              % (i, b.get("seg", "?"), rgb[0], rgb[1], rgb[2],
                 label, origin, master, knobs))

    bin_path = project.FIRMWARE / "build" / "tankg_fx_app.bin"
    if bin_path.exists():
        sz = bin_path.stat().st_size
        pct = 100.0 * sz / runner.MAX_APP_BYTES
        print("\nÚltimo binário: %s (%d bytes / %d, %.1f%% do slot 098)"
              % (bin_path.relative_to(ROOT), sz, runner.MAX_APP_BYTES, pct))
        print("SHA-256: %s" % runner.sha256_of(bin_path))


def cmd_gen(_args):
    _txt, changed = project.generate(write=True)
    print("firmware/fx_slots.c %s a partir de firmware/banks.json."
          % ("atualizado" if changed else "já estava atualizado"))


def cmd_transpile(args):
    if args.file:
        h_out, c_out, tr = transpile.transpile_file(args.file, write=True)
        print("Transpilado %s -> %s, %s (RAM_A=%d B, RAM_B=%d B)"
              % (args.file, h_out.relative_to(ROOT), c_out.relative_to(ROOT), tr.ram_a_bytes, tr.ram_b_bytes))
    else:
        res = transpile.transpile_all(write=True)
        if not res:
            print("Nenhum arquivo Python encontrado em slots_py/.")
            return
        for h_out, c_out, tr in res:
            print("Transpilado %s -> %s, %s (RAM_A=%d B, RAM_B=%d B)"
                  % (tr.path.relative_to(ROOT), h_out.relative_to(ROOT), c_out.relative_to(ROOT),
                     tr.ram_a_bytes, tr.ram_b_bytes))


def cmd_new(args):
    name = args.name.strip().lower()
    if not re.fullmatch(r"[a-z][a-z0-9_]*", name):
        raise project.TgfxError("nome inválido %r: use letras minúsculas, números e _ (começando por letra)" % name)

    tpl = templates.TEMPLATES[args.template]
    h_text, c_text, py_text = templates.render(args.template, name, tpl.knobs)

    if args.c:
        project.SLOTS.mkdir(parents=True, exist_ok=True)
        project.PROTO.mkdir(parents=True, exist_ok=True)
        h_path = project.SLOTS / (name + ".h")
        c_path = project.SLOTS / (name + ".c")
        py_path = project.PROTO / (name + ".py")
        for p in (h_path, c_path, py_path):
            if p.exists():
                raise project.TgfxError("arquivo já existe: %s" % p)
        h_path.write_text(h_text, encoding="utf-8", newline="\n")
        c_path.write_text(c_text, encoding="utf-8", newline="\n")
        py_path.write_text(py_text, encoding="utf-8", newline="\n")
        print("Criado efeito em C + protótipo Python:")
        print("  %s" % h_path.relative_to(ROOT))
        print("  %s" % c_path.relative_to(ROOT))
        print("  %s" % py_path.relative_to(ROOT))
    else:
        project.SLOTS_PY.mkdir(parents=True, exist_ok=True)
        py_path = project.SLOTS_PY / (name + ".py")
        if py_path.exists():
            raise project.TgfxError("arquivo já existe: %s" % py_path)
        header = (
            "# SPDX-License-Identifier: GPL-3.0-only\n"
            "# Slot Python dual-use: simula em PC (`python tgfx.py proto`) e transpila para C (`python tgfx.py build`).\n"
        )
        # Substitui docstring do template para refletir slots_py/
        body = py_text.replace("proto/%s.py" % name, "slots_py/%s.py" % name)
        py_path.write_text(body if body.startswith("# SPDX") else header + body, encoding="utf-8", newline="\n")
        h_out, c_out, _tr = transpile.transpile_file(py_path, write=True)
        print("Criado slot Python e transpilado para C:")
        print("  %s" % py_path.relative_to(ROOT))
        print("  %s" % h_out.relative_to(ROOT))
        print("  %s" % c_out.relative_to(ROOT))

    if args.bank is not None:
        _do_assign(args.bank, name, args.seg, args.rgb, use_master=True)


def _do_assign(bank_num, effect_arg, seg=None, rgb=None, use_master=None, effect2_arg=None):
    data = project.load_manifest()
    banks = data["banks"]
    if not 1 <= bank_num <= len(banks):
        raise project.TgfxError("banco inválido: %d (disponíveis: 1..%d)" % (bank_num, len(banks)))
    entry = banks[bank_num - 1]
    eff_name = None if effect_arg.lower() in ("none", "vazio", "null", "-") else effect_arg
    if eff_name is not None:
        py_path = project.SLOTS_PY / (eff_name + ".py")
        if py_path.exists():
            transpile.transpile_file(py_path, write=True)
        effects = project.discover_effects()
        if eff_name not in effects:
            raise project.TgfxError("efeito %r não encontrado em firmware/slots/ nem em slots_py/" % eff_name)
    entry["effect"] = eff_name
    if effect2_arg is not None:
        eff2_name = None if effect2_arg.lower() in ("none", "vazio", "null", "-") else effect2_arg
        if eff2_name is not None:
            py_path2 = project.SLOTS_PY / (eff2_name + ".py")
            if py_path2.exists():
                transpile.transpile_file(py_path2, write=True)
            effects = project.discover_effects()
            if eff2_name not in effects:
                raise project.TgfxError("efeito 2 %r não encontrado em firmware/slots/ nem em slots_py/" % eff2_name)
            entry["effect2"] = eff2_name
        else:
            entry.pop("effect2", None)
    if seg is not None:
        segfont.parse_seg(seg)
        entry["seg"] = seg
    if rgb is not None:
        entry["rgb"] = _parse_rgb(rgb)
    if use_master is not None:
        entry["use_master"] = use_master
    effects = project.discover_effects()
    project.validate_manifest(data, effects)
    project.save_manifest(data)
    project.generate(write=True)
    chain_str = ("%s -> %s" % (eff_name, entry["effect2"])) if (eff_name and entry.get("effect2")) else (eff_name or "(vazio)")
    print("Banco %d atualizado: display=%s, efeito=%s, RGB=%s"
          % (bank_num, entry["seg"], chain_str, entry["rgb"]))


def cmd_assign(args):
    um = False if args.no_master else (True if args.master else None)
    _do_assign(args.bank, args.effect, args.seg, args.rgb, use_master=um, effect2_arg=args.effect2)


def cmd_set_banks(args):
    n = project.set_num_banks(args.count)
    project.generate(write=True)
    print("FX_NUM_BANKS ajustado para %d em firmware/fx_api.h e firmware/banks.json." % n)


def cmd_proto(args):
    if args.input:
        samples, src_rate = sim.read_wav(args.input)
        print("Entrada: %s (%d amostras, taxa original %d Hz)" % (args.input, len(samples), src_rate))
    else:
        samples = sim.synth_pluck(freq_hz=args.tone, seconds=args.seconds)
        print("Entrada: guitarra sintética %.1f Hz, %.1f s (%d amostras)" % (args.tone, args.seconds, len(samples)))

    knobs = dict(sim.parse_knob_assign(k) for k in (args.knob or []))
    sweeps = [sim.parse_sweep(s) for s in (args.sweep or [])]
    events = [sim.parse_event(e) for e in (args.event or [])]

    p = Path(args.file)
    if p.suffix.lower() == ".c":
        if sweeps:
            raise project.TgfxError("--sweep ainda não é suportado para efeitos em C; use --knob ou --event")
        name = p.stem
        res = csim.run_c_effect(name, samples, knobs=knobs, events=events, tail_s=args.tail)
        effects = project.discover_effects()
        eff = effects.get(name)
        print("Efeito C: %s (knobs: %s)" % (name, ", ".join(k[5:] for k in eff.knobs) if eff and eff.knobs else "(não declarado)"))
    else:
        mod = sim.load_effect(args.file)
        res = sim.run_effect(mod, samples, knobs=knobs, sweeps=sweeps, events=events, tail_s=args.tail)
        print("Knobs declarados: %s" % sim.describe_knobs(mod))
    print("Duração: %.2f s (processado em %.2f s)" % (res["seconds"], res["elapsed"]))
    print("Níveis: entrada %.1f dBFS | saída %.1f dBFS | clips=%d | DC=%.1f"
          % (dbfs(res["peak_in"]), dbfs(res["peak_out"]), res["clips"], res["dc_l"]))
    if args.out:
        sim.write_wav(args.out, res["out_l"], res["out_r"])
        print("Salvo: %s" % args.out)


def cmd_hostcc(_args):
    exe = csim.ensure_tcc()
    ver = csim.tcc_version()
    print("TinyCC pronto: %s" % exe)
    print("Versão: %s" % ver)
    return 0


def cmd_lint(_args):
    files, findings = lint.lint_all()
    errs = sum(1 for f in findings if f.level == "E")
    for f in findings:
        print(f)
    print("Lint concluído: %d arquivo(s), %d erro(s), %d aviso(s)." % (len(files), errs, len(findings) - errs))
    if errs:
        return 1
    return 0


def cmd_build(args):
    # 1. Transpila todos os slots_py/*.py
    tr_list = transpile.transpile_all(write=True)
    for h_out, c_out, tr in tr_list:
        print("Transpilado %s -> %s, %s" % (tr.path.relative_to(ROOT), h_out.relative_to(ROOT), c_out.relative_to(ROOT)))

    # 2. Atualiza fx_slots.c a partir de banks.json
    _txt, changed = project.generate(write=True)
    if changed:
        print("firmware/fx_slots.c atualizado a partir de firmware/banks.json.")

    # 3. Lint pré-build
    files, findings = lint.lint_all()
    errs = [f for f in findings if f.level == "E"]
    for f in findings:
        print(f)
    if errs:
        raise project.TgfxError("build cancelado: %d erro(s) no lint (%d arquivos)" % (len(errs), len(files)))

    # 4. Compila em Python puro (clang / pi32v2-ld / nm / objdump / objcopy)
    rc, out, _info = runner.build_py(no_sync=args.no_sync)
    print(out)
    if rc != 0:
        return rc

    # 5. Opcional: fsim2 offline
    if args.fsim:
        frc, fout = runner.fsim()
        print(fout)
        return frc
    return 0


def cmd_fsim(_args):
    rc, out = runner.fsim()
    print(out)
    return rc


def cmd_report(args):
    if args.file:
        path = Path(args.file)
    else:
        path = report.latest_status_file()
        if path is None:
            raise project.TgfxError("nenhum status_*/firmware_status.bin encontrado em installer/")
    print("Lendo relatório: %s" % path)
    lines, warns = report.decode(path.read_bytes())
    for l in lines:
        print("  " + l)
    for w in warns:
        print("  AVISO: " + w)
    return 0


def cmd_ui(args):
    return webui.serve(port=args.port, open_browser=not args.no_browser)


def cmd_shortcut(_args):
    ico = ROOT / "tools" / "tankgfx" / "web" / "tankg_fx.ico"
    if not ico.exists():
        from tankgfx import icon_gen
        icon_gen.generate_ico(ico)
    py_dir = Path(sys.executable).resolve().parent
    pyw = py_dir / "pythonw.exe"
    target = str(pyw if pyw.exists() else Path(sys.executable).resolve())
    script = str(ROOT / "tgfx.py")
    workdir = str(ROOT)
    ico_str = str(ico)

    ps_script = (
        "$ws = New-Object -ComObject WScript.Shell; "
        "$desk = [Environment]::GetFolderPath('Desktop'); "
        "$lnk = $ws.CreateShortcut((Join-Path $desk 'Tank-G FX Studio.lnk')); "
        "$lnk.TargetPath = '%s'; "
        "$lnk.Arguments = '\"%s\" ui'; "
        "$lnk.WorkingDirectory = '%s'; "
        "$lnk.IconLocation = '%s,0'; "
        "$lnk.Description = 'Tank-G FX Studio (M-VAVE Tank-G v2)'; "
        "$lnk.Save(); "
        "Write-Output (Join-Path $desk 'Tank-G FX Studio.lnk')"
        % (
            target.replace("'", "''"),
            script.replace("'", "''"),
            workdir.replace("'", "''"),
            ico_str.replace("'", "''"),
        )
    )
    out = subprocess.check_output(
        ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", ps_script],
        text=True,
    ).strip()
    print("Atalho criado na Área de Trabalho: %s" % out)
    print("Executável: %s" % target)
    print("Ícone: %s" % ico_str)
    return 0


def build_parser():
    p = argparse.ArgumentParser(prog="tgfx.py", description="CLI em Python para efeitos customizados da M-VAVE Tank-G v2")
    sub = p.add_subparsers(dest="cmd", required=True)

    sp = sub.add_parser("status", aliases=["banks"], help="mostra bancos configurados e uso da flash")
    sp.set_defaults(fn=cmd_status)

    sp = sub.add_parser("gen", help="regenera firmware/fx_slots.c a partir de firmware/banks.json")
    sp.set_defaults(fn=cmd_gen)

    sp = sub.add_parser("transpile", aliases=["compile-py"], help="converte slots_py/*.py para firmware/slots/*.{h,c}")
    sp.add_argument("file", nargs="?", help="arquivo .py específico (ou omita para todos em slots_py/)")
    sp.set_defaults(fn=cmd_transpile)

    sp = sub.add_parser("new", help="cria um novo efeito (Python em slots_py/ por padrão, ou C com --c)")
    sp.add_argument("name", help="nome do efeito (minúsculas, números e _)")
    sp.add_argument("--template", choices=sorted(templates.TEMPLATES), default="blank", help="modelo inicial")
    sp.add_argument("--c", action="store_true", help="gera em C (firmware/slots/) + protótipo (proto/)")
    sp.add_argument("--bank", type=int, help="atribui imediatamente ao banco N")
    sp.add_argument("--seg", help="caractere do display de 7 segmentos (ex.: E, o, 3, A.)")
    sp.add_argument("--rgb", help="cor do anel A (ex.: 40,10,60)")
    sp.set_defaults(fn=cmd_new)

    sp = sub.add_parser("assign", help="atribui um efeito a um banco em banks.json")
    sp.add_argument("bank", type=int, help="número do banco (1..N)")
    sp.add_argument("effect", help="nome do efeito ou 'none' para deixar vazio")
    sp.add_argument("--seg", help="caractere do display de 7 segmentos")
    sp.add_argument("--rgb", help="cor RGB do anel A (R,G,B)")
    sp.add_argument("--no-master", action="store_true", help="desativa controle MASTER do motor")
    sp.add_argument("--master", action="store_true", help="ativa controle MASTER do motor")
    sp.add_argument("--effect2", help="segundo efeito em cadeia (FX1 -> FX2) ou 'none' para remover")
    sp.set_defaults(fn=cmd_assign)

    sp = sub.add_parser("set-banks", help="altera FX_NUM_BANKS em fx_api.h e banks.json")
    sp.add_argument("count", type=int, help="nova quantidade de bancos (1..16)")
    sp.set_defaults(fn=cmd_set_banks)

    sp = sub.add_parser("proto", help="simula um efeito Python (.py) ou C (.c) em áudio WAV ou tom sintético")
    sp.add_argument("file", help="arquivo .py ou .c do efeito (ex.: slots_py/overdrive_exemplo.py ou firmware/slots/posthaze.c)")
    sp.add_argument("--in", dest="input", help="arquivo WAV de entrada (PCM)")
    sp.add_argument("--tone", type=float, default=220.0, help="frequência do tom sintético (Hz)")
    sp.add_argument("--seconds", type=float, default=4.0, help="duração do tom sintético (s)")
    sp.add_argument("--tail", type=float, default=1.0, help="cauda extra após o fim da entrada (s)")
    sp.add_argument("--out", help="WAV estéreo de saída")
    sp.add_argument("--knob", action="append", help="define knob (ex.: --knob GAIN=800)")
    sp.add_argument("--sweep", action="append", help="varre knob (ex.: --sweep TREBLE=100:900)")
    sp.add_argument("--event", action="append", help="evento de footswitch (ex.: --event tap:B@1.5)")
    sp.set_defaults(fn=cmd_proto)

    sp = sub.add_parser("lint", help="verifica regras bare-metal em firmware/slots/*.{c,h}")
    sp.set_defaults(fn=cmd_lint)

    sp = sub.add_parser("build", help="transpila slots_py, gera fx_slots.c, roda lint e compila firmware")
    sp.add_argument("--fsim", action="store_true", help="roda fsim2 offline após compilar")
    sp.add_argument("--no-sync", action="store_true", help="não copia o binário para installer/")
    sp.set_defaults(fn=cmd_build)

    sp = sub.add_parser("fsim", help="executa simulador offline de gravação (fsim2)")
    sp.set_defaults(fn=cmd_fsim)

    for mode, hlp in (("backup", "faz backup completo da flash da pedaleira"),
                      ("install", "grava o firmware compilado na pedaleira"),
                      ("restore", "restaura o firmware de fábrica do backup")):
        sp = sub.add_parser(mode, help=hlp)
        sp.set_defaults(fn=lambda _a, m=mode: runner.flash(m))

    sp = sub.add_parser("report", help="decodifica o último firmware_status.bin em português")
    sp.add_argument("file", nargs="?", help="caminho opcional para firmware_status.bin")
    sp.set_defaults(fn=cmd_report)

    sp = sub.add_parser("ui", aliases=["web", "gui"], help="abre a interface HTML local para gerenciar bancos e testar efeitos offline")
    sp.add_argument("--port", type=int, default=8765, help="porta local (padrão 8765)")
    sp.add_argument("--no-browser", action="store_true", help="não abre o navegador automaticamente")
    sp.set_defaults(fn=cmd_ui)

    sp = sub.add_parser("shortcut", help="cria o ícone/atalho Tank-G FX Studio na Área de Trabalho")
    sp.set_defaults(fn=cmd_shortcut)

    sp = sub.add_parser("hostcc", help="baixa/verifica o compilador TinyCC local para preview de efeitos C")
    sp.set_defaults(fn=cmd_hostcc)

    return p


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        rc = args.fn(args)
    except (project.TgfxError, sim.SimError, csim.CSimError, ValueError) as exc:
        print("ERRO: %s" % exc, file=sys.stderr)
        return 1
    return 0 if rc is None else int(rc)


if __name__ == "__main__":
    raise SystemExit(main())
