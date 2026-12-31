# SPDX-License-Identifier: GPL-3.0-only
"""Build bare-metal em Python puro + wrappers do simulador offline e instalador."""
import hashlib
import re
import shutil
import subprocess
from pathlib import Path

from . import project

MAX_APP_BYTES = 0x768D8          # tamanho do slot de app.bin da TANK-Gv2_098
WARN_097_BYTES = 0x75400         # limite da unidade TANK-Gv2_097 (referência)
MAX_BSS_BYTES = 0x4000           # 0x01C40000..0x01C43FFF (antes de FX_MEM_AUX)

TOOLCHAIN_BIN = Path(r"C:\JL\pi32\bin")
INCLUDE_DIR = Path(r"C:\JL\pi32\pi32v2-include")
POWERSHELL = ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File"]


def _run_captured(cmd, cwd):
    proc = subprocess.run(cmd, cwd=str(cwd), stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return proc.returncode, proc.stdout.decode("utf-8", errors="replace")


def _run_ps(script, args, cwd):
    return _run_captured(POWERSHELL + [str(script)] + list(args), cwd)


def build_py(no_sync=False):
    """Compila o firmware diretamente em Python usando C:\\JL\\pi32\\bin (sem depender do build.ps1)."""
    fw = project.FIRMWARE
    build_dir = fw / "build"
    build_dir.mkdir(parents=True, exist_ok=True)

    clang = TOOLCHAIN_BIN / "clang.exe"
    ld = TOOLCHAIN_BIN / "pi32v2-ld.exe"
    nm = TOOLCHAIN_BIN / "pi32v2-nm.exe"
    objdump = TOOLCHAIN_BIN / "llvm-objdump.exe"
    objcopy = TOOLCHAIN_BIN / "llvm-objcopy.exe"

    for tool in (clang, ld, nm, objdump, objcopy):
        if not tool.exists():
            return 1, "Ferramenta da toolchain não encontrada: %s\n" % tool, {}

    cflags = ["-target", "pi32v2", "-O2", "-ffreestanding", "-fno-builtin", "-nostdlib", "-Wall", "-Wextra"]
    logs = []
    objs = []

    # 1. Monta crt0.S
    crt0_o = build_dir / "crt0.o"
    rc, out = _run_captured([str(clang)] + cflags + ["-c", str(fw / "crt0.S"), "-o", str(crt0_o)], fw)
    if out:
        logs.append(out.rstrip())
    if rc != 0:
        return rc, "\n".join(logs) + "\nFalha ao montar crt0.S", {}
    objs.append(crt0_o)

    # 2. Compila main.c, fx_slots.c e firmware/slots/*.c
    c_files = [fw / "main.c", fw / "fx_slots.c"]
    if project.SLOTS.is_dir():
        c_files.extend(sorted(project.SLOTS.glob("*.c")))

    warnings = 0
    for src in c_files:
        obj = build_dir / (src.stem + ".o")
        cmd = [str(clang)] + cflags + ["-isystem", str(INCLUDE_DIR), "-c", str(src), "-o", str(obj)]
        rc, out = _run_captured(cmd, fw)
        if out.strip():
            logs.append(out.rstrip())
            warnings += out.count("warning:")
        if rc != 0:
            return rc, "\n".join(logs) + "\nFalha ao compilar %s" % src.name, {}
        objs.append(obj)

    # 3. Linka fw.elf
    elf = build_dir / "fw.elf"
    rc, out = _run_captured([str(ld), "-T", str(fw / "app.ld")] + [str(o) for o in objs] + ["-o", str(elf)], fw)
    if out.strip():
        logs.append(out.rstrip())
    if rc != 0:
        return rc, "\n".join(logs) + "\nFalha no link (fw.elf)", {}

    # 4. Verifica símbolos indefinidos (-nostdlib)
    rc, out = _run_captured([str(nm), "-u", str(elf)], fw)
    undef = [l.strip() for l in out.splitlines() if l.strip()]
    if undef:
        logs.append("Símbolos indefinidos detectados:\n  " + "\n  ".join(undef))
        return 1, "\n".join(logs), {}

    # 5. Verifica seções .data == 00000000 e (.ramtext + .bss) <= 0x4000
    rc, sec_out = _run_captured([str(objdump), "-h", str(elf)], fw)
    if rc != 0:
        return rc, sec_out, {}
    data_size = None
    text_size = 0
    ramtext_size = 0
    bss_size = 0
    for line in sec_out.splitlines():
        m = re.match(r"^\s*\d+\s+(\.\w+)\s+([0-9a-fA-F]+)", line)
        if not m:
            continue
        if m.group(1) == ".data":
            data_size = m.group(2).lower()
        elif m.group(1) == ".text":
            text_size = int(m.group(2), 16)
        elif m.group(1) == ".ramtext":
            ramtext_size = int(m.group(2), 16)
        elif m.group(1) == ".bss":
            bss_size = int(m.group(2), 16)
    if data_size is None:
        return 1, sec_out + "\nSeção .data não encontrada em fw.elf", {}
    if data_size != "00000000":
        return 1, sec_out + "\nErro: seção .data não está vazia (0x%s) — o bootloader só mapeia .text" % data_size, {}
    if ramtext_size + bss_size > MAX_BSS_BYTES:
        return 1, sec_out + "\nErro: .ramtext + .bss muito grande (0x%X + 0x%X > 0x%X; colide com FX_MEM_AUX)" % (ramtext_size, bss_size, MAX_BSS_BYTES), {}

    # 6. Extrai binário .text + .ramtext (contíguos pelo LMA em XIP)
    bin_path = build_dir / "tankg_fx_app.bin"
    text_bin = build_dir / "_text.bin"
    ram_bin = build_dir / "_ramtext.bin"
    rc, out = _run_captured([str(objcopy), "-O", "binary", "-j", ".text", str(elf), str(text_bin)], fw)
    if rc != 0:
        return rc, out + "\nFalha no objcopy (.text)", {}
    raw = text_bin.read_bytes()
    text_bin.unlink(missing_ok=True)
    if ramtext_size > 0:
        rc, out = _run_captured([str(objcopy), "-O", "binary", "-j", ".ramtext", str(elf), str(ram_bin)], fw)
        if rc != 0:
            return rc, out + "\nFalha no objcopy (.ramtext)", {}
        raw_ram = ram_bin.read_bytes()
        ram_bin.unlink(missing_ok=True)
        # app.ld alinha _ramtext_start/_ramtext_load em 4 bytes após .text
        while len(raw) % 4 != 0:
            raw += b"\x00"
        raw += raw_ram
    expected_size = text_size + ramtext_size
    if len(raw) < expected_size or (len(raw) - expected_size) > 16:
        return 1, "Tamanho inesperado do binário: %d bytes (esperado ~%d = .text 0x%X + .ramtext 0x%X)" % (len(raw), expected_size, text_size, ramtext_size), {}
    bin_path.write_bytes(raw)

    if len(raw) < 4 or raw[:4] != bytes([0x04, 0x81, 0x80, 0x00]):
        hdr = " ".join("%02X" % b for b in raw[:4])
        return 1, "Cabeçalho inválido: %s (esperado 04 81 80 00)" % hdr, {}
    if len(raw) > MAX_APP_BYTES:
        return 1, "Binário excede o slot da TANK-Gv2_098: %d bytes (máx %d)" % (len(raw), MAX_APP_BYTES), {}
    if len(raw) > WARN_097_BYTES:
        logs.append("aviso: binário excede o slot da TANK-Gv2_097 (0x%X): %d bytes" % (WARN_097_BYTES, len(raw)))

    sha = hashlib.sha256(raw).hexdigest()
    info = {"size": len(raw), "sha": sha, "ramtext": ramtext_size, "bss": bss_size, "warnings": warnings, "bin": bin_path}
    logs.append("Built %s: %d bytes (0x%X), .data=00000000, .ramtext=0x%X, .bss=0x%X, undef=0, warnings=%d"
                % (bin_path, len(raw), len(raw), ramtext_size, bss_size, warnings))
    logs.append("SHA-256: %s" % sha)

    if not no_sync:
        dst = project.INSTALLER / "tankg_fx_app.bin"
        shutil.copy2(bin_path, dst)
        cs_path = project.INSTALLER / "tankg_flash.cs"
        cs_text = cs_path.read_text(encoding="utf-8")
        updated, count = re.subn(
            r'public static readonly string OURS_SHA = "[0-9a-fA-F]{64}";',
            'public static readonly string OURS_SHA = "%s";' % sha,
            cs_text,
            count=1,
        )
        if count != 1:
            return 1, "Não consegui atualizar OURS_SHA em %s" % cs_path, info
        cs_path.write_text(updated, encoding="utf-8")
        logs.append("Synced installer: %s + OURS_SHA in tankg_flash.cs" % dst)

    return 0, "\n".join(logs), info


def build(no_sync=False):
    """Compatibilidade: compila em Python puro (mesmas flags e checagens do build.ps1)."""
    return build_py(no_sync=no_sync)


def fsim():
    """Roda o simulador offline do instalador contra o dump de fábrica."""
    return _run_ps(project.TOOLS / "run_fsim2.ps1", [], project.TOOLS)


def flash(mode):
    """backup | install | restore | status: interativo (herda o teclado e a tela)."""
    return subprocess.call(POWERSHELL + [str(project.INSTALLER / "tankg_flash.ps1"), mode],
                           cwd=str(project.INSTALLER))


def sha256_of(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()
