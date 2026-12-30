# SPDX-License-Identifier: GPL-3.0-only
"""Fonte de 7 segmentos: converte um caractere na máscara de bits do display da Tank-G.

Bits 0..6 = segmentos a..g, bit 7 = ponto decimal (o mesmo formato de SEG_* em fx_api.h).
"""

_BIT = {"a": 0x01, "b": 0x02, "c": 0x04, "d": 0x08, "e": 0x10, "f": 0x20, "g": 0x40}

_GLYPHS = {
    "0": "abcdef", "1": "bc", "2": "abdeg", "3": "abcdg", "4": "bcfg", "5": "acdfg",
    "6": "acdefg", "7": "abc", "8": "abcdefg", "9": "abcdfg",
    "A": "abcefg", "b": "cdefg", "C": "adef", "c": "deg", "d": "bcdeg", "E": "adefg",
    "F": "aefg", "G": "acdef", "H": "bcefg", "h": "cefg", "I": "ef", "J": "bcde",
    "L": "def", "n": "ceg", "o": "cdeg", "P": "abefg", "q": "abcfg", "r": "eg",
    "S": "acdfg", "t": "defg", "U": "bcdef", "u": "cde", "y": "bcdfg",
    "-": "g", "_": "d", " ": "",
}

# Constantes simbólicas que já existem em fx_api.h
KNOWN_SYMBOLS = {0x77: "SEG_A", 0x7C: "SEG_B", 0x39: "SEG_C", 0x5E: "SEG_D", 0x76: "SEG_H",
                 0x73: "SEG_P", 0x40: "SEG_DASH"}


def glyph_mask(char):
    if char not in _GLYPHS:
        raise ValueError("caractere %r não existe na fonte de 7 segmentos (use: %s)"
                         % (char, "".join(sorted(_GLYPHS))))
    return sum(_BIT[s] for s in _GLYPHS[char])


def parse_seg(text):
    """Aceita 'P', 'P.' (com ponto), ou um número ('0x73'). Devolve a máscara 0..255."""
    text = str(text)
    if text.lower().startswith("0x"):
        value = int(text, 16)
    elif len(text) == 2 and text[1] == ".":
        value = glyph_mask(text[0]) | 0x80
    elif len(text) == 1:
        value = glyph_mask(text)
    else:
        raise ValueError("seg inválido %r: use um caractere ('P'), 'P.' ou hexadecimal ('0x73')" % text)
    if not 0 <= value <= 255:
        raise ValueError("máscara fora de 0..255: %r" % text)
    return value


def c_expr(mask):
    """Expressão C para a máscara (usa SEG_* quando houver)."""
    return KNOWN_SYMBOLS.get(mask, "0x%02Xu" % mask)


def available_chars():
    return "".join(sorted(_GLYPHS))
