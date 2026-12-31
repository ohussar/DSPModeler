# SPDX-License-Identifier: GPL-3.0-only
"""Decodifica o bloco de telemetria (firmware_status.bin) que o 4_READ_REPORT.bat salva."""
import struct

from . import project
from .fixed import KNOB_NAMES, dbfs

WHY = {0: "?", 1: "footswitch A segurado ao ligar", 2: "watchdog (a pedaleira travou)",
       3: "o clock de áudio parou", 4: "A + D segurados", 5: "teste de travamento B + C",
       6: "mensagem USB 'ir para o loader'", 9: "o firmware principal retornou"}
NOTE = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]
SCALES = ["Maior", "Menor natural", "Menor harmônica", "Menor melódica", "Dórico", "Mixolídio",
          "Frígio", "Lídio", "Frígio dominante", "Pentatônica maior", "Pentatônica menor",
          "Blues menor", "Cromático"]
INTERVALS = ["Off", "-8ª", "-6ª", "-5ª", "-4ª", "-3ª", "Detune", "+3ª", "+4ª", "+5ª", "+6ª", "+8ª"]


def latest_status_file():
    folders = sorted(project.INSTALLER.glob("status_*/firmware_status.bin"))
    return folders[-1] if folders else None


def _midi_name(m):
    return "%s%d" % (NOTE[m % 12], m // 12 - 1)


# Decodificadores dos 4 words de telemetria do efeito (ctx->dbg[0..3]), por nome de efeito.
def _dbg_posthaze(d):
    return ["Drone %s (fade %d/4096)" % ("congelado" if d[0] & 0xFF else "gravando", d[0] >> 8),
            "amostras gravadas para o Drone: %d" % d[1],
            "ganho do Crescendo: %d/4096" % d[2],
            "ganho do compressor: %d/4096" % d[3]]


def _dbg_harmonist(d):
    key, scale, v1, v2 = d[1] & 0xFF, (d[1] >> 8) & 0xFF, (d[1] >> 16) & 0xFF, (d[1] >> 24) & 0xFF
    return ["nota detectada: %s (MIDI %d), S-Bend %s" % (_midi_name(d[0] & 0xFF), d[0] & 0xFF, "ligado" if (d[0] >> 8) & 1 else "desligado"),
            "tom %s, escala %s, Voz 1 %s, Voz 2 %s" % (NOTE[key % 12], SCALES[min(scale, 12)], INTERVALS[min(v1, 11)], INTERVALS[min(v2, 11)]),
            "razão da Voz 1: %.3fx" % (d[2] / 65536.0),
            "razão da Voz 2: %.3fx" % (d[3] / 65536.0)]


DBG_DECODERS = {"posthaze": _dbg_posthaze, "harmonist": _dbg_harmonist}


def decode(data):
    """Devolve (linhas de texto, lista de avisos)."""
    if len(data) < 1024:
        raise project.TgfxError("firmware_status.bin deve ter 1024 bytes (tem %d)" % len(data))
    w = struct.unpack("<256I", data[:1024])
    if w[0] != 0x7A6B0001:
        raise project.TgfxError("bloco sem a assinatura do firmware (0x7A6B0001): a pedaleira estava rodando outro firmware?")

    lines, warns = [], []
    bank, bypassed = w[46] & 0xF, (w[46] >> 4) & 1
    run_s = w[6] * 64.0 / 44100.0
    i0, avg, worst = w[15], w[18], w[16]
    busy = 100.0 * (1 - avg / float(i0)) if i0 else -1
    busy_peak = 100.0 * (1 - worst / float(i0)) if i0 else -1

    lines.append("Versão do firmware: 0x%08X | saiu para o loader porque: %s | origem do reset: 0x%02X"
                 % (w[2], WHY.get(w[1], str(w[1])), w[3]))
    lines.append("Rodou %.0f s | CPU média %.0f%%, pico %.0f%% | overruns de áudio: %d | I2S: rxhalves=%d rxdead=%d"
                 % (run_s, busy, busy_peak, w[17], w[34], w[35]))
    lines.append("Knobs: ADC ok=%d timeouts=%d | anéis RGB: enviados=%d concluídos=%d esperas=%d"
                 % (w[19], w[20], w[25], w[26], w[27]))
    spk_alt = (w[38] >> 16) & 0xFF
    mic_alt = (w[38] >> 24) & 0xFF
    lines.append("USB: %s, configurado=%d | setups=%d, id=%d | Áudio SPK=%s (rx=%d pkts) MIC=%s (tx=%d pkts)"
                 % ("ativo" if w[38] & 1 else "INATIVO", (w[38] >> 8) & 0xFF, w[39], w[40],
                    "ativo" if spk_alt else "off", w[52], "ativo" if mic_alt else "off", w[53]))
    lines.append("Níveis: entrada %.1f dBFS | saída %.1f dBFS | clips do limitador: %d"
                 % (dbfs(w[29]), dbfs(w[30]), w[31]))
    lines.append("Banco ativo: %d (%s) | trocas de banco: %d | toques A/B/C/D: %d/%d/%d/%d"
                 % (bank + 1, "bypass" if bypassed else "efeito ligado", w[47], w[21], w[22], w[23], w[24]))

    knob_txt = "  ".join("%s=%d" % (KNOB_NAMES[i], w[64 + i]) for i in range(15))
    lines.append("Knobs (0..1023): " + knob_txt)

    effect = None
    try:
        banks = project.load_manifest().get("banks", [])
        effect = banks[bank].get("effect") if bank < len(banks) else None
    except project.TgfxError:
        pass
    dbg = [w[48], w[49], w[50], w[51]]
    if effect in DBG_DECODERS:
        lines.append("Telemetria do efeito '%s':" % effect)
        lines += ["    " + t for t in DBG_DECODERS[effect](dbg)]
    else:
        lines.append("ctx->dbg[0..3] = 0x%08X 0x%08X 0x%08X 0x%08X" % tuple(dbg))

    if w[86] != 0:
        st_cnt = w[86] & 0xFF
        st_act = (w[86] >> 8) & 0xFF
        st_cat = (w[86] >> 24) & 0xFF
        lines.append("Cadeias em RAM: count=%d, ativa=%d, catálogo=%d efeitos, CRC32=0x%08X"
                     % (st_cnt, st_act + 1, st_cat, w[87]))
        lines.append("Flash/SFC (diag): SFC_CON=0x%08X SFCENC_CON=0x%08X KEY=0x%04X SPI0_CON=0x%08X IOMAP0=0x%08X IOMAP1=0x%08X"
                     % (w[80], w[81], w[82] & 0xFFFF, w[83], w[84], w[85]))
        boot_str = {0: "carregado da Flash", 1: "Flash vazia (usou padrão)"}.get(w[89], "erro=%d" % w[89])
        lines.append("Flash NOR (0xBC000): JEDEC=0x%06X | boot=%s | saves=%d (last_rc=%d)"
                     % (w[88] & 0xFFFFFF, boot_str, w[91], w[90]))

    if w[17] > 0:
        warns.append("overruns de áudio > 0: o efeito não terminou a tempo em algum bloco (otimize o process())")
    if busy_peak > 85:
        warns.append("pico de CPU acima de 85%%: pouca folga (%.0f%%)" % busy_peak)
    if w[31] > 100:
        warns.append("o limitador atuou %d vezes: reduza ganhos internos ou o MASTER" % w[31])
    if w[20] > 0:
        warns.append("houve timeouts de ADC (%d): leitura de knobs falhou algumas vezes" % w[20])
    return lines, warns
