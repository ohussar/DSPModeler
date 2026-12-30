# SPDX-License-Identifier: GPL-3.0-only
# Copyright (C) 2026 tankg-fx-base contributors
"""Gera o ícone multi-resolução (tankg_fx.ico) do Tank-G FX Studio usando apenas stdlib."""
import math
import struct
import zlib
from pathlib import Path

OUT_PATH = Path(__file__).resolve().parent / "web" / "tankg_fx.ico"


def _png_chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


def _encode_png(width, height, rgba_bytes):
    raw = bytearray()
    stride = width * 4
    for y in range(height):
        raw.append(0)  # filtro None
        raw.extend(rgba_bytes[y * stride:(y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n"
            + _png_chunk(b"IHDR", ihdr)
            + _png_chunk(b"IDAT", zlib.compress(bytes(raw), 9))
            + _png_chunk(b"IEND", b""))


def _blend(dst, r, g, b, a):
    if a <= 0.0:
        return dst
    a = min(1.0, a)
    dr, dg, db, da = dst
    out_a = a + da * (1.0 - a)
    if out_a <= 1e-6:
        return (0.0, 0.0, 0.0, 0.0)
    return (
        (r * a + dr * da * (1.0 - a)) / out_a,
        (g * a + dg * da * (1.0 - a)) / out_a,
        (b * a + db * da * (1.0 - a)) / out_a,
        out_a,
    )


def _rounded_rect_sdf(x, y, cx, cy, hw, hh, rad):
    qx = abs(x - cx) - (hw - rad)
    qy = abs(y - cy) - (hh - rad)
    dx = max(qx, 0.0)
    dy = max(qy, 0.0)
    return math.hypot(dx, dy) + min(max(qx, qy), 0.0) - rad


def _render_frame(size):
    """Desenha um pedal metálico escuro com anel RGB ciano/esmeralda e LED vermelho 7-seg."""
    buf = bytearray(size * size * 4)
    aa = 1.6 / size
    for py in range(size):
        y = (py + 0.5) / size
        for px in range(size):
            x = (px + 0.5) / size
            col = (0.0, 0.0, 0.0, 0.0)

            # Sombra externa sutil
            sh = _rounded_rect_sdf(x, y, 0.50, 0.52, 0.42, 0.44, 0.13)
            if sh < 0.05:
                col = _blend(col, 0.0, 0.0, 0.0, max(0.0, 0.45 * (1.0 - max(0.0, sh) / 0.05)))

            # Corpo metálico do pedal
            body = _rounded_rect_sdf(x, y, 0.50, 0.50, 0.41, 0.43, 0.13)
            if body < aa:
                cov = max(0.0, min(1.0, (aa - body) / (2.0 * aa)))
                # Gradiente vertical metálico escuro
                t = y
                br = 22 + 16 * (1.0 - t)
                bg = 28 + 20 * (1.0 - t)
                bb = 40 + 24 * (1.0 - t)
                # Borda brilhante fina
                if -0.025 < body < 0.005:
                    br += 38; bg += 48; bb += 68
                col = _blend(col, br, bg, bb, cov)

            # Displayzinho de 7 segmentos no topo (barra + ponto vermelho)
            disp = _rounded_rect_sdf(x, y, 0.50, 0.24, 0.19, 0.085, 0.025)
            if disp < aa:
                cov = max(0.0, min(1.0, (aa - disp) / (2.0 * aa)))
                col = _blend(col, 10, 12, 16, cov)
                # Dois mini knobs acima/lados
            for kx in (0.24, 0.76):
                dk = math.hypot(x - kx, y - 0.24)
                if dk < 0.075 + aa:
                    cov = max(0.0, min(1.0, (0.075 + aa - dk) / (2.0 * aa)))
                    col = _blend(col, 58, 68, 86, cov)
                if dk < 0.048:
                    col = _blend(col, 24, 30, 42, 0.9)
                # Marcador claro no knob
                mk = math.hypot(x - kx, y - 0.205)
                if mk < 0.015:
                    col = _blend(col, 95, 220, 255, 1.0)

            # Traços luminosos do display (estilo "G" / onda vermelha)
            d_glow = math.hypot((x - 0.45) * 0.75, y - 0.24)
            if d_glow < 0.095:
                col = _blend(col, 255, 65, 70, 0.28 * (1.0 - d_glow / 0.095))
            if abs(y - 0.24) < 0.020 and 0.37 < x < 0.53:
                col = _blend(col, 255, 92, 92, 1.0)
            dot_d = math.hypot(x - 0.59, y - 0.255)
            if dot_d < 0.024:
                col = _blend(col, 255, 92, 92, 1.0)

            # Anel RGB brilhante do footswitch (gradiente ciano -> esmeralda)
            d_sw = math.hypot(x - 0.50, y - 0.63)
            ring_dist = abs(d_sw - 0.215)
            ang = (math.atan2(y - 0.63, x - 0.50) + math.pi) / (2.0 * math.pi)
            lr = 35 + 35 * math.sin(ang * 2.0 * math.pi)
            lg = 225 - 35 * ang
            lb = 245 - 110 * ang
            if ring_dist < 0.095:
                glow = max(0.0, 1.0 - ring_dist / 0.095)
                col = _blend(col, lr, lg, lb, 0.42 * glow * glow)
            if ring_dist < 0.036 + aa:
                cov = max(0.0, min(1.0, (0.036 + aa - ring_dist) / (2.0 * aa)))
                col = _blend(col, min(255, lr + 20), min(255, lg + 20), min(255, lb + 10), cov)

            # Base escura dentro do anel
            if d_sw < 0.165 + aa:
                cov = max(0.0, min(1.0, (0.165 + aa - d_sw) / (2.0 * aa)))
                col = _blend(col, 16, 20, 28, cov)

            # Botão metálico prateado do footswitch
            if d_sw < 0.125 + aa:
                cov = max(0.0, min(1.0, (0.125 + aa - d_sw) / (2.0 * aa)))
                shade = 1.0 - 0.45 * math.hypot(x - 0.46, y - 0.59) / 0.16
                shade = max(0.55, min(1.15, shade))
                col = _blend(col, 180 * shade, 192 * shade, 210 * shade, cov)
            if d_sw < 0.075 + aa:
                cov = max(0.0, min(1.0, (0.075 + aa - d_sw) / (2.0 * aa)))
                shade = 1.0 - 0.35 * ((y - 0.55) / 0.16)
                col = _blend(col, 222 * shade, 232 * shade, 245 * shade, cov)

            idx = (py * size + px) * 4
            buf[idx] = max(0, min(255, int(round(col[0]))))
            buf[idx + 1] = max(0, min(255, int(round(col[1]))))
            buf[idx + 2] = max(0, min(255, int(round(col[2]))))
            buf[idx + 3] = max(0, min(255, int(round(col[3]))))
    return bytes(buf)


def generate_ico(out_path=OUT_PATH):
    sizes = [256, 64, 48, 32, 16]
    frames = []
    for sz in sizes:
        rgba = _render_frame(sz)
        frames.append((sz, _encode_png(sz, sz, rgba)))

    out_path = Path(out_path)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    header = struct.pack("<HHH", 0, 1, len(frames))
    offset = 6 + 16 * len(frames)
    entries = bytearray()
    blobs = bytearray()
    for sz, png in frames:
        dim = 0 if sz == 256 else sz
        entries.extend(struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(png), offset))
        blobs.extend(png)
        offset += len(png)
    out_path.write_bytes(header + bytes(entries) + bytes(blobs))
    return out_path


if __name__ == "__main__":
    p = generate_ico()
    print("Generated icon:", p, "(%d bytes)" % p.stat().st_size)
