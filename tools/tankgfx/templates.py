# SPDX-License-Identifier: GPL-3.0-only
"""Modelos de efeitos para `tgfx.py new`: cada modelo gera o par C (firmware) + Python (protótipo)
com a MESMA lógica, para você ouvir no computador antes de gravar na pedaleira.

Os textos usam string.Template: ${name} (minúsculo), ${NAME} (maiúsculo), ${knobs_expr}, ${knob_list}.
"""
from string import Template

# ------------------------------------------------------------------ cabeçalho C comum

H_TEMPLATE = Template(r"""/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 tankg-fx-base contributors
 *
 * ${name}.h — ${title}
 * Criado por: python tgfx.py new ${name} --template ${template}
 *
 * Knobs usados (${NAME}_KNOBS): ${knob_list}
 * Footswitches: A = bypass/ativo (toque). B, C e D estão livres para o seu efeito (on_tap / on_hold).
 */
#ifndef ${NAME}_H
#define ${NAME}_H

#include "../fx_api.h"

#define ${NAME}_KNOBS ( ${knobs_expr} )

void ${name}_init(struct fx_ctx *ctx);
void ${name}_control(struct fx_ctx *ctx);
void ${name}_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames);
void ${name}_on_tap(struct fx_ctx *ctx, u32 button);
void ${name}_on_hold(struct fx_ctx *ctx, u32 button);

#endif /* ${NAME}_H */
""")

C_TAIL = r"""
void ${name}_on_tap(struct fx_ctx *ctx, u32 button)
{
    if (button == FX_BTN_A) ctx->bypassed ^= 1u;      /* B, C e D estão livres: use-os aqui */
}

void ${name}_on_hold(struct fx_ctx *ctx, u32 button)
{
    (void)ctx;
    (void)button;
}
"""

PY_HEAD = '''# SPDX-License-Identifier: GPL-3.0-only
"""${title}  (protótipo Python de ${name}.c)

Rode com:  python tgfx.py proto proto/${name}.py --tone 220 --out saida.wav
Depois de gostar do som, a versão em C (firmware/slots/${name}.c) faz exatamente a mesma conta.
"""
from tankgfx.fixed import *

'''

# ------------------------------------------------------------------ blank

BLANK_C = Template(r"""/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 tankg-fx-base contributors
 *
 * ${name}.c — efeito em branco: o áudio passa sem alteração.
 *
 * Callbacks (todos chamados pelo motor, ver fx_api.h):
 *   init     1x ao entrar no banco: zere só a parte usada de ram_a/ram_b (fx_zero) e ponha valores padrão.
 *   control  1x por bloco de 64 frames (689 Hz): leia ctx->knob[...] e calcule os parâmetros-alvo.
 *   process  1x por bloco: altere left_buf/right_buf no lugar (Q15, 44,1 kHz). A entrada é mono (L == R).
 *   on_tap   toque curto no footswitch 'button' (0=A .. 3=D).
 *   on_hold  toque longo (~0,6 s).
 */
#include "${name}.h"
#include "../fx_dsp.h"

/* Estado do efeito: vive em ctx->state (até 2 KiB, zerado antes de init). */
struct ${name}_state {
    s32 exemplo;
};
typedef char ${name}_state_fits[(sizeof(struct ${name}_state) <= FX_STATE_SIZE) ? 1 : -1];

void ${name}_init(struct fx_ctx *ctx)
{
    struct ${name}_state *st = (struct ${name}_state *)ctx->state;
    st->exemplo = 0;
}

void ${name}_control(struct fx_ctx *ctx)
{
    (void)ctx;      /* ex.: st->alvo = (s32)fx_knob_q12(ctx, KNOB_GAIN); */
}

void ${name}_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames)
{
    (void)ctx;
    (void)left_buf;
    (void)right_buf;
    (void)num_frames;   /* nada a fazer: o áudio passa como entrou */
}
""" + C_TAIL.replace("${name}", "${name}"))

BLANK_PY = Template(PY_HEAD + '''USE_MASTER = True
KNOBS = [${py_knobs}]
DEFAULT_KNOBS = {}


def init(ctx):
    pass


def control(ctx):
    pass


def process(ctx, L, R, n):
    pass            # L e R são listas de n ints Q15; altere no lugar
''')

# ------------------------------------------------------------------ gain

GAIN_C = Template(r"""/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 tankg-fx-base contributors
 *
 * ${name}.c — ganho (volume) com suavização. Knob VOLUME: 0 .. 2x (meio = 1x).
 * Conceitos: Q12, multiplicação em ponto fixo (mq12), suavização de parâmetro, soft_clip.
 */
#include "${name}.h"
#include "../fx_dsp.h"

struct ${name}_state {
    s32 target_q12;      /* ganho desejado (Q12: 4096 = 1,0x), vem do knob */
    s32 gain_x256;       /* ganho atual suavizado, guardado vezes 256 (ver fx_glide8) */
};
typedef char ${name}_state_fits[(sizeof(struct ${name}_state) <= FX_STATE_SIZE) ? 1 : -1];

void ${name}_init(struct fx_ctx *ctx)
{
    struct ${name}_state *st = (struct ${name}_state *)ctx->state;
    st->target_q12 = 4096;
    st->gain_x256 = 4096 << 8;
}

void ${name}_control(struct fx_ctx *ctx)
{
    struct ${name}_state *st = (struct ${name}_state *)ctx->state;
    st->target_q12 = (s32)(fx_knob_q12(ctx, KNOB_VOLUME) << 1);     /* 0 .. ~2x */
}

void ${name}_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames)
{
    struct ${name}_state *st = (struct ${name}_state *)ctx->state;
    u32 i;
    for (i = 0u; i < num_frames; i++) {
        s32 gain_q12;
        st->gain_x256 = fx_glide8(st->gain_x256, st->target_q12, 7);   /* sem estalo ao girar o knob */
        gain_q12 = st->gain_x256 >> 8;
        left_buf[i]  = soft_clip(mq12(left_buf[i],  gain_q12));
        right_buf[i] = soft_clip(mq12(right_buf[i], gain_q12));
    }
}
""" + C_TAIL)

GAIN_PY = Template(PY_HEAD + '''USE_MASTER = True
KNOBS = ["VOLUME"]
KNOB_LABELS = {"VOLUME": "Ganho (0..2x)"}
DEFAULT_KNOBS = {"VOLUME": 512}


def init(ctx):
    st = ctx.state
    st.target_q12 = 4096
    st.gain_x256 = 4096 << 8


def control(ctx):
    ctx.state.target_q12 = knob_q12(ctx, KNOB_VOLUME) << 1       # 0 .. ~2x


def process(ctx, L, R, n):
    st = ctx.state
    for i in range(n):
        st.gain_x256 = glide8(st.gain_x256, st.target_q12, 7)    # suaviza o knob
        g = st.gain_x256 >> 8
        L[i] = soft_clip(mq12(L[i], g))
        R[i] = soft_clip(mq12(R[i], g))
''')

# ------------------------------------------------------------------ lowpass

LOWPASS_C = Template(r"""/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 tankg-fx-base contributors
 *
 * ${name}.c — filtro passa-baixa de 1 polo (escurece o som). Knob TREBLE: ~130 Hz .. aberto.
 * Conceitos: filtro IIR  y += (x - y) * a  (a = coeficiente Q15), estado por canal.
 */
#include "${name}.h"
#include "../fx_dsp.h"

struct ${name}_state {
    s32 lp_left;            /* memória do filtro (= última saída) do canal esquerdo */
    s32 lp_right;
    s32 coeff_target_q15;   /* coeficiente desejado */
    s32 coeff_x256;         /* coeficiente atual suavizado, vezes 256 */
};
typedef char ${name}_state_fits[(sizeof(struct ${name}_state) <= FX_STATE_SIZE) ? 1 : -1];

void ${name}_init(struct fx_ctx *ctx)
{
    struct ${name}_state *st = (struct ${name}_state *)ctx->state;
    st->coeff_target_q15 = 32000;
    st->coeff_x256 = 32000 << 8;
}

void ${name}_control(struct fx_ctx *ctx)
{
    struct ${name}_state *st = (struct ${name}_state *)ctx->state;
    u32 knob = ctx->knob[KNOB_TREBLE];                  /* 0..1023 */
    u32 curved = (knob * knob) >> 10;                   /* curva quadrática: mais resolução nos graves */
    st->coeff_target_q15 = 600 + (s32)((curved * 31000u) >> 10);   /* ~130 Hz .. totalmente aberto */
}

void ${name}_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames)
{
    struct ${name}_state *st = (struct ${name}_state *)ctx->state;
    u32 i;
    for (i = 0u; i < num_frames; i++) {
        s32 coeff;
        st->coeff_x256 = fx_glide8(st->coeff_x256, st->coeff_target_q15, 7);
        coeff = st->coeff_x256 >> 8;
        left_buf[i]  = fx_lp1(&st->lp_left,  left_buf[i],  coeff);
        right_buf[i] = fx_lp1(&st->lp_right, right_buf[i], coeff);
    }
}
""" + C_TAIL)

LOWPASS_PY = Template(PY_HEAD + '''USE_MASTER = True
KNOBS = ["TREBLE"]
KNOB_LABELS = {"TREBLE": "Corte Agudos"}
DEFAULT_KNOBS = {"TREBLE": 512}


def init(ctx):
    st = ctx.state
    st.lp_left = 0
    st.lp_right = 0
    st.coeff_target_q15 = 32000
    st.coeff_x256 = 32000 << 8


def control(ctx):
    knob = ctx.knob[KNOB_TREBLE]
    curved = (knob * knob) >> 10
    ctx.state.coeff_target_q15 = 600 + ((curved * 31000) >> 10)     # ~130 Hz .. aberto


def process(ctx, L, R, n):
    st = ctx.state
    for i in range(n):
        st.coeff_x256 = glide8(st.coeff_x256, st.coeff_target_q15, 7)
        c = st.coeff_x256 >> 8
        st.lp_left = lp_next(st.lp_left, L[i], c)
        st.lp_right = lp_next(st.lp_right, R[i], c)
        L[i] = st.lp_left
        R[i] = st.lp_right
''')

# ------------------------------------------------------------------ tremolo

TREMOLO_C = Template(r"""/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 tankg-fx-base contributors
 *
 * ${name}.c — trêmolo (volume oscilando). MOD_SPEED = velocidade (0,5 .. 10 Hz), MOD_FX = profundidade.
 * Conceitos: LFO por acumulador de fase de 32 bits, senoide em ponto fixo, ganho variável por amostra.
 */
#include "${name}.h"
#include "../fx_dsp.h"

struct ${name}_state {
    u32 lfo_phase;          /* fase do LFO: 0 .. 2^32 = um ciclo */
    u32 lfo_step;           /* quanto a fase avança por amostra (define a frequência) */
    s32 depth_target_q12;   /* profundidade desejada (0..4096) */
    s32 depth_x256;         /* profundidade atual suavizada, vezes 256 */
};
typedef char ${name}_state_fits[(sizeof(struct ${name}_state) <= FX_STATE_SIZE) ? 1 : -1];

void ${name}_init(struct fx_ctx *ctx)
{
    struct ${name}_state *st = (struct ${name}_state *)ctx->state;
    st->lfo_phase = 0x80000000u;        /* começa no ponto de volume máximo */
    st->lfo_step = 200000u;
}

void ${name}_control(struct fx_ctx *ctx)
{
    struct ${name}_state *st = (struct ${name}_state *)ctx->state;
    u32 speed = ctx->knob[KNOB_MOD_SPEED];                       /* 0..1023 */
    /* passo = f * 2^32 / 44100 ~= f * 97391: 48000 ~ 0,5 Hz ... 973000 ~ 10 Hz */
    st->lfo_step = 48000u + ((speed * 925000u) >> 10);
    st->depth_target_q12 = (s32)fx_knob_q12(ctx, KNOB_MOD_FX);
}

void ${name}_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames)
{
    struct ${name}_state *st = (struct ${name}_state *)ctx->state;
    u32 i;
    for (i = 0u; i < num_frames; i++) {
        s32 unipolar_q12, gain_q12;
        st->lfo_phase += st->lfo_step;                           /* estoura = volta ao início do ciclo */
        st->depth_x256 = fx_glide8(st->depth_x256, st->depth_target_q12, 7);
        unipolar_q12 = (fx_sin_q12(st->lfo_phase) + 4096) >> 1;  /* 0 .. 4096 */
        gain_q12 = 4096 - mq12(st->depth_x256 >> 8, 4096 - unipolar_q12);
        left_buf[i]  = mq12(left_buf[i],  gain_q12);
        right_buf[i] = mq12(right_buf[i], gain_q12);
    }
}
""" + C_TAIL)

TREMOLO_PY = Template(PY_HEAD + '''USE_MASTER = True
KNOBS = ["MOD_SPEED", "MOD_FX"]
KNOB_LABELS = {"MOD_SPEED": "Velocidade", "MOD_FX": "Profundidade"}
DEFAULT_KNOBS = {"MOD_SPEED": 300, "MOD_FX": 800}


def init(ctx):
    st = ctx.state
    st.lfo_phase = 0x80000000
    st.lfo_step = 200000
    st.depth_target_q12 = 0
    st.depth_x256 = 0


def control(ctx):
    st = ctx.state
    st.lfo_step = 48000 + ((ctx.knob[KNOB_MOD_SPEED] * 925000) >> 10)    # ~0,5 .. 10 Hz
    st.depth_target_q12 = knob_q12(ctx, KNOB_MOD_FX)


def process(ctx, L, R, n):
    st = ctx.state
    for i in range(n):
        st.lfo_phase = (st.lfo_phase + st.lfo_step) & 0xFFFFFFFF          # u32: estoura e volta
        st.depth_x256 = glide8(st.depth_x256, st.depth_target_q12, 7)
        unipolar = (sin_q12(st.lfo_phase) + 4096) >> 1                    # 0 .. 4096
        gain = 4096 - mq12(st.depth_x256 >> 8, 4096 - unipolar)
        L[i] = mq12(L[i], gain)
        R[i] = mq12(R[i], gain)
''')

# ------------------------------------------------------------------ echo

ECHO_C = Template(r"""/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 tankg-fx-base contributors
 *
 * ${name}.c — eco (delay) com feedback filtrado e imagem estéreo.
 *   DLY_TIME = tempo (50 ms .. ~0,66 s) | DLY_MIX = nível do eco | MIDDLE = repetições (feedback)
 * Conceitos: buffer circular em ram_a, índice de escrita, leitura com interpolação fracionária,
 * feedback com filtro passa-baixa (cada repetição fica mais escura), memória = tempo * 44100 * 2 bytes.
 */
#include "${name}.h"
#include "../fx_dsp.h"

#define ECHO_BUF_LEN        32768u                 /* 32768 amostras s16 = 64 KiB = ~0,74 s */
#define ECHO_BUF_MASK       (ECHO_BUF_LEN - 1u)    /* tamanho potência de 2: "& mask" faz o índice dar a volta */
#define ECHO_MIN_SAMPLES    2205u                  /* 50 ms */
#define ECHO_SPAN_SAMPLES   26800u                 /* o knob soma de 0 a 26800 amostras (~0,6 s) */
#define ECHO_DAMP_COEFF_Q15 18000                  /* passa-baixa no feedback (~5,6 kHz) */

struct ${name}_state {
    u32 write_idx;
    s32 delay_target_q4;    /* atraso desejado em 1/16 de amostra */
    s32 delay_cur_q4;       /* atraso atual: segue o alvo devagar (vira "pitch bend" de fita ao girar o knob) */
    s32 mix_target_q12;
    s32 mix_x256;
    s32 fb_target_q12;
    s32 fb_x256;
    s32 damp_lp;
};
typedef char ${name}_state_fits[(sizeof(struct ${name}_state) <= FX_STATE_SIZE) ? 1 : -1];

void ${name}_init(struct fx_ctx *ctx)
{
    struct ${name}_state *st = (struct ${name}_state *)ctx->state;
    fx_zero(ctx->ram_a, ECHO_BUF_LEN * sizeof(s16));          /* limpa só o que o efeito usa */
    st->delay_target_q4 = (s32)((ECHO_MIN_SAMPLES + 8000u) << 4);
    st->delay_cur_q4 = st->delay_target_q4;
}

void ${name}_control(struct fx_ctx *ctx)
{
    struct ${name}_state *st = (struct ${name}_state *)ctx->state;
    u32 samples = ECHO_MIN_SAMPLES + ((ctx->knob[KNOB_DLY_TIME] * ECHO_SPAN_SAMPLES) >> 10);
    st->delay_target_q4 = (s32)(samples << 4);
    st->mix_target_q12 = (s32)fx_knob_q12(ctx, KNOB_DLY_MIX);
    st->fb_target_q12 = (s32)((fx_knob_q12(ctx, KNOB_MIDDLE) * 3400u) >> 12);   /* até ~83%: sempre decai */
}

void ${name}_process(struct fx_ctx *ctx, s32 *left_buf, s32 *right_buf, u32 num_frames)
{
    struct ${name}_state *st = (struct ${name}_state *)ctx->state;
    s16 *buf = (s16 *)ctx->ram_a;
    u32 i;
    for (i = 0u; i < num_frames; i++) {
        s32 input = left_buf[i];
        s32 tap_main, tap_side, feedback_in;

        st->delay_cur_q4 += (st->delay_target_q4 - st->delay_cur_q4) >> 10;
        st->mix_x256 = fx_glide8(st->mix_x256, st->mix_target_q12, 7);
        st->fb_x256  = fx_glide8(st->fb_x256,  st->fb_target_q12,  7);

        tap_main = fx_read_delay_s16_q4(buf, ECHO_BUF_MASK, st->write_idx, (u32)st->delay_cur_q4);
        tap_side = fx_read_delay_s16_q4(buf, ECHO_BUF_MASK, st->write_idx, ((u32)st->delay_cur_q4 * 3u) >> 2);

        feedback_in = input + mq12(tap_main, st->fb_x256 >> 8);
        buf[st->write_idx] = (s16)soft_clip(fx_lp1(&st->damp_lp, feedback_in, ECHO_DAMP_COEFF_Q15));
        st->write_idx = (st->write_idx + 1u) & ECHO_BUF_MASK;

        left_buf[i]  = input + mq12(tap_main, st->mix_x256 >> 8);
        right_buf[i] = input + mq12(tap_side, st->mix_x256 >> 8);   /* tap em 3/4 do tempo: abre o estéreo */
    }
}
""" + C_TAIL)

ECHO_PY = Template(PY_HEAD + '''ECHO_BUF_LEN = 32768
ECHO_MASK = ECHO_BUF_LEN - 1
ECHO_MIN_SAMPLES = 2205
ECHO_SPAN_SAMPLES = 26800
ECHO_DAMP_COEFF_Q15 = 18000

USE_MASTER = True
KNOBS = ["DLY_TIME", "DLY_MIX", "MIDDLE"]
KNOB_LABELS = {"DLY_TIME": "Tempo do Eco", "DLY_MIX": "Mix do Eco", "MIDDLE": "Feedback"}
DEFAULT_KNOBS = {"DLY_TIME": 300, "DLY_MIX": 500, "MIDDLE": 500}


def init(ctx):
    st = ctx.state
    st.buf = zeros(ECHO_BUF_LEN)
    st.write_idx = 0
    st.delay_target_q4 = (ECHO_MIN_SAMPLES + 8000) << 4
    st.delay_cur_q4 = st.delay_target_q4
    st.mix_target_q12 = 0
    st.mix_x256 = 0
    st.fb_target_q12 = 0
    st.fb_x256 = 0
    st.damp_lp = 0


def control(ctx):
    st = ctx.state
    samples = ECHO_MIN_SAMPLES + ((ctx.knob[KNOB_DLY_TIME] * ECHO_SPAN_SAMPLES) >> 10)
    st.delay_target_q4 = samples << 4
    st.mix_target_q12 = knob_q12(ctx, KNOB_DLY_MIX)
    st.fb_target_q12 = (knob_q12(ctx, KNOB_MIDDLE) * 3400) >> 12


def process(ctx, L, R, n):
    st = ctx.state
    buf = st.buf
    for i in range(n):
        x = L[i]
        st.delay_cur_q4 += (st.delay_target_q4 - st.delay_cur_q4) >> 10
        st.mix_x256 = glide8(st.mix_x256, st.mix_target_q12, 7)
        st.fb_x256 = glide8(st.fb_x256, st.fb_target_q12, 7)

        tap_main = read_delay_q4(buf, ECHO_MASK, st.write_idx, st.delay_cur_q4)
        tap_side = read_delay_q4(buf, ECHO_MASK, st.write_idx, (st.delay_cur_q4 * 3) >> 2)

        st.damp_lp = lp_next(st.damp_lp, x + mq12(tap_main, st.fb_x256 >> 8), ECHO_DAMP_COEFF_Q15)
        buf[st.write_idx] = soft_clip(st.damp_lp)
        st.write_idx = (st.write_idx + 1) & ECHO_MASK

        L[i] = x + mq12(tap_main, st.mix_x256 >> 8)
        R[i] = x + mq12(tap_side, st.mix_x256 >> 8)
''')


class EffectTemplate(object):
    def __init__(self, title, knobs, c_src, py_src):
        self.title = title
        self.knobs = knobs
        self.c_src = c_src
        self.py_src = py_src


TEMPLATES = {
    "blank":   EffectTemplate("efeito em branco (passa o áudio sem alterar)", ["KNOB_GAIN"], BLANK_C, BLANK_PY),
    "gain":    EffectTemplate("ganho (volume) com suavização", ["KNOB_VOLUME"], GAIN_C, GAIN_PY),
    "lowpass": EffectTemplate("filtro passa-baixa de 1 polo", ["KNOB_TREBLE"], LOWPASS_C, LOWPASS_PY),
    "tremolo": EffectTemplate("trêmolo (LFO no volume)", ["KNOB_MOD_SPEED", "KNOB_MOD_FX"], TREMOLO_C, TREMOLO_PY),
    "echo":    EffectTemplate("eco (delay) com feedback filtrado", ["KNOB_DLY_TIME", "KNOB_DLY_MIX", "KNOB_MIDDLE"], ECHO_C, ECHO_PY),
}


def render(template_name, name, knobs):
    """Devolve (h_text, c_text, py_text)."""
    tpl = TEMPLATES[template_name]
    knobs_expr = " | ".join("KNOB_BIT(%s)" % k for k in knobs) if knobs else "0u"
    mapping = {
        "name": name, "NAME": name.upper(), "title": tpl.title, "template": template_name,
        "knobs_expr": knobs_expr, "knob_list": ", ".join(k[5:] for k in knobs) or "(nenhum)",
        "py_knobs": ", ".join('"%s"' % k[5:] for k in knobs),
    }
    return (H_TEMPLATE.substitute(mapping), tpl.c_src.substitute(mapping), tpl.py_src.substitute(mapping))
