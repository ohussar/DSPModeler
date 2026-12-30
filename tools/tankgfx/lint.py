# SPDX-License-Identifier: GPL-3.0-only
"""Verificação rápida do código dos efeitos (firmware/slots/*.c e *.h).

O build.ps1 já barra símbolos indefinidos e .data não vazio, mas só no final e com mensagens
crípticas. Este lint avisa antes, com arquivo:linha e o motivo, das regras do ambiente bare-metal.
"""
import re

from . import project

LIBC_HEADERS = r"stdio|stdlib|string|math|time|ctype|stdarg|errno|assert|setjmp|signal|locale|wchar"
LIBC_CALLS = (r"memcpy|memset|memmove|memcmp|strlen|strcpy|strcmp|malloc|calloc|realloc|free|printf|"
              r"sprintf|puts|abs|labs|sin|cos|tan|atan|atan2|sqrt|pow|exp|log|log2|log10|floor|ceil|fabs|fmod")
GLOBAL_TYPES = r"(?:u8|u16|u32|s8|s16|s32|int|long|short|char|unsigned|signed|struct\s+\w+)"


class Finding(object):
    def __init__(self, path, line, level, msg):
        self.path, self.line, self.level, self.msg = path, line, level, msg

    def __str__(self):
        try:
            rel = self.path.relative_to(project.ROOT)
        except ValueError:
            rel = self.path
        return "%s:%d: %s: %s" % (rel, self.line, "ERRO" if self.level == "E" else "aviso", self.msg)


def _blank_comments_and_strings(text):
    """Troca comentários e strings por espaços (mantém as quebras de linha para numerar certo)."""
    def blank(m):
        return re.sub(r"[^\n]", " ", m.group(0))
    text = re.sub(r"/\*.*?\*/", blank, text, flags=re.S)
    text = re.sub(r"//[^\n]*", blank, text)
    text = re.sub(r'"(?:\\.|[^"\\\n])*"', blank, text)
    return text


def lint_file(path):
    findings = []
    raw = path.read_text(encoding="utf-8")
    lines = _blank_comments_and_strings(raw).split("\n")
    raw_lines = raw.split("\n")

    for n, line in enumerate(lines, 1):
        if re.search(r"\b(float|double)\b", line) or re.search(r"(?<![\w.])\d+\.\d+(?:[eE][+-]?\d+)?[fF]?\b", line):
            findings.append(Finding(path, n, "E", "float/double não existe no firmware (sem FPU nem libgcc): use ponto fixo (Qn)"))
        m = re.search(r"#\s*include\s*<(" + LIBC_HEADERS + r")\.h>", line)
        if m or re.search(r"#\s*include\s*<(" + LIBC_HEADERS + r")\.h>", raw_lines[n - 1]):
            findings.append(Finding(path, n, "E", "não há libc: <%s.h> não pode ser usado" % (m.group(1) if m else "?")))
        m = re.search(r"\b(" + LIBC_CALLS + r")\s*\(", line)
        if m:
            findings.append(Finding(path, n, "E", "%s() é da libc (não linkada). Para zerar memória use fx_zero(); para seno use fx_sin_q12()" % m.group(1)))
        if "long long" in line and re.search(r"(?<![/*])/(?![/*=])|%", line):
            findings.append(Finding(path, n, "W", "divisão/resto com 64 bits não existe no chip (vira chamada de biblioteca): divida em 32 bits ou use multiplicação e shift"))
        if re.search(r"\bwhile\s*\(\s*1\s*\)|\bfor\s*\(\s*;\s*;\s*\)", line):
            findings.append(Finding(path, n, "W", "loop infinito: o watchdog (~4 s) reinicia a pedaleira dentro de callbacks"))
        # variável global gravável com valor inicial diferente de zero cai em .data (o bootloader só mapeia .text)
        if path.suffix == ".c" and re.match(r"(?:static\s+)?(?:volatile\s+)?" + GLOBAL_TYPES + r"\b[^;(){}]*=", line) \
                and not re.match(r"\s*(?:static\s+)?const\b", line) and "const" not in line.split("=")[0]:
            init = line.split("=", 1)[1].split(";")[0].strip() if ";" in line else ""
            if not re.fullmatch(r"(?:0[uUlL]*|\{\s*0\s*\})?", init):
                findings.append(Finding(path, n, "E", "global gravável com valor inicial vai para .data (o bootloader não mapeia). Use 'static const' para tabelas ou guarde o estado em ctx->state"))
    return findings


def lint_all():
    files = []
    if project.SLOTS.is_dir():
        files += sorted(project.SLOTS.glob("*.c")) + sorted(project.SLOTS.glob("*.h"))
    findings = []
    for f in files:
        findings += lint_file(f)
    return files, findings
